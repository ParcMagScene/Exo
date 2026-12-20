#!/usr/bin/env python3
"""
EXO Vidéo-surveillance — CameraService (EZVIZ cloud) (WebSocket) — Port 8786

Compte EZVIZ (application mobile) via pyezvizapi :
  EXO_EZVIZ_USERNAME, EXO_EZVIZ_PASSWORD, EXO_EZVIZ_REGION (eu, us, sg ou hote)
La session est gardee dans config/ezviz_session.json (ignore git).
Sans compte : liste les cameras vues sur le reseau par HomeGraph (lecture seule).

Actions WS : ping, capabilities, metadata, list_cameras, state, get_snapshot,
get_stream_url, ptz, set_switch, set_defence, set_surveillance, record_start,
record_stop, list_recordings, delete_recording, get_events, apply_command.
"""

from __future__ import annotations

import argparse
import asyncio
import base64
import io
import json
import logging
import os
import re
import threading
import time
from datetime import datetime
from pathlib import Path

import websockets

from shared.singleton_guard import ensure_single_instance
from shared.base_service import init_v9

log = logging.getLogger("camera_service")
logging.basicConfig(level=logging.INFO,
                    format="%(asctime)s [%(name)s] %(levelname)s  %(message)s")

PORT = 8786
PROJECT_DIR = Path(__file__).resolve().parents[2]

DEFAULT_SESSION_PATH = PROJECT_DIR / "config" / "ezviz_session.json"
DEFAULT_SURVEILLANCE_PATH = PROJECT_DIR / "config" / "ezviz_surveillance.json"
DEFAULT_RECORDINGS_DIR = PROJECT_DIR / "data" / "cameras" / "recordings"

REGION_HOSTS = {
    "eu": "apiieu.ezvizlife.com",
    "us": "apiius.ezvizlife.com",
    "sg": "apiisgp.ezvizlife.com",
}

# Reglages camera EZVIZ (DeviceSwitchType) : nom -> (id, canal).
CAMERA_SWITCHES = {
    "audio": (22, 0),                # SOUND : son de la camera
    "detection": (200, 1),           # HUMAN_INTELLIGENT_DETECTION
    "tracking": (25, 0),             # MOBILE_TRACKING
    "light": (3, 0),                 # LIGHT (projecteur)
    "infrared": (10, 0),             # INFRARED_LIGHT (vision nocturne)
    "privacy": (7, 0),               # PRIVACY (masque)
    "continuous_record": (29, 1),    # ALL_DAY_VIDEO
}
PTZ_COMMANDS = ("UP", "DOWN", "LEFT", "RIGHT", "ZOOMIN", "ZOOMOUT")
PTZ_ACTIONS = ("START", "STOP")
RECORDING_EXTS = (".mkv", ".mp4", ".ts", ".ps")
EVENTS_TTL_S = 60.0
EVENTS_LIMIT = 8


class ServiceError(Exception):
    """Erreur lisible renvoyee a la GUI."""


def normalize_serial(value: object) -> str:
    """Retire le prefixe ezviz: d'un identifiant de camera."""
    text = str(value or "").strip()
    if text.lower().startswith("ezviz:"):
        text = text[6:]
    return text.strip()


def normalize_mac(value: object) -> str:
    """MAC en majuscules avec deux-points (XX:XX:XX:XX:XX:XX)."""
    hexa = re.sub(r"[^0-9a-fA-F]", "", str(value or "")).upper()
    if len(hexa) != 12:
        return str(value or "").strip().upper()
    return ":".join(hexa[i:i + 2] for i in range(0, 12, 2))


def _serial_param(params: dict) -> str:
    for key in ("serial", "camera_id", "device_id", "id"):
        value = normalize_serial(params.get(key))
        if value:
            return value
    return ""


def _to_epoch(value: object) -> float:
    """Convertit un horodatage EZVIZ (ms, s ou texte) en secondes epoch."""
    try:
        num = float(value)  # type: ignore[arg-type]
    except (TypeError, ValueError):
        return 0.0
    if num > 1e12:
        num /= 1000.0
    return num


def _fmt_time(ts: float) -> str:
    if ts <= 0:
        return ""
    return datetime.fromtimestamp(ts).strftime("%d/%m %H:%M")


class CameraService:
    """Service video-surveillance EZVIZ."""

    def __init__(
        self,
        username: str | None = None,
        password: str | None = None,
        region: str | None = None,
        session_path: Path | None = None,
        surveillance_path: Path | None = None,
        recordings_dir: Path | None = None,
        client_factory=None,
    ) -> None:
        self._username = (username if username is not None
                          else os.getenv("EXO_EZVIZ_USERNAME", "")).strip()
        self._password = (password if password is not None
                          else os.getenv("EXO_EZVIZ_PASSWORD", ""))
        self._region = (region if region is not None
                        else os.getenv("EXO_EZVIZ_REGION", "")).strip()
        self._host = self._region_host(self._region)
        self._session_path = Path(session_path or DEFAULT_SESSION_PATH)
        self._surveillance_path = Path(surveillance_path or DEFAULT_SURVEILLANCE_PATH)
        self._recordings_dir = Path(recordings_dir or DEFAULT_RECORDINGS_DIR)
        self._client_factory = client_factory

        self._client = None
        self._client_lock = threading.Lock()
        self._last_cameras: list[dict] = []
        self._last_error = ""
        self._events_cache: tuple[float, list[dict]] | None = None
        self._recorders: dict[str, dict] = {}

        surv = self._load_surveillance()
        self._armed = bool(surv.get("armed", False))
        self._surv_updated = str(surv.get("updated_at", ""))

    # ── Configuration ───────────────────────────────

    @staticmethod
    def _region_host(region: str) -> str:
        value = (region or "eu").strip().lower()
        if "." in value:
            return value
        return REGION_HOSTS.get(value, REGION_HOSTS["eu"])

    @property
    def configured(self) -> bool:
        return bool(self._username and self._password)

    # ── Session EZVIZ (jamais loguee) ───────────────

    def _load_session(self) -> dict | None:
        try:
            data = json.loads(self._session_path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return None
        if isinstance(data, dict) and data.get("session_id"):
            return data
        return None

    def _save_token(self, token: dict) -> None:
        try:
            self._session_path.parent.mkdir(parents=True, exist_ok=True)
            self._session_path.write_text(json.dumps(token), encoding="utf-8")
        except OSError as exc:
            log.warning("Session EZVIZ non sauvegardee : %s", exc)

    def _build_client(self):
        if self._client_factory is not None:
            return self._client_factory(self._load_session())
        try:
            from pyezvizapi import EzvizClient
        except ImportError as exc:
            raise ServiceError(
                "Bibliotheque pyezvizapi absente (utiliser .venv_camera)") from exc
        return EzvizClient(
            account=self._username,
            password=self._password,
            url=self._host,
            token=self._load_session(),
            on_token_updated=self._save_token,
        )

    def _get_client(self):
        """Client EZVIZ connecte (login paresseux, thread-safe)."""
        with self._client_lock:
            if self._client is not None:
                return self._client
            if not self.configured:
                raise ServiceError(
                    "Compte EZVIZ non configure (EXO_EZVIZ_USERNAME / EXO_EZVIZ_PASSWORD dans .env)")
            try:
                client = self._build_client()
                client.login()
            except ServiceError:
                raise
            except Exception as exc:
                raise ServiceError(f"Connexion EZVIZ impossible : {exc}") from exc
            self._client = client
            log.info("Compte EZVIZ connecte")
            return client

    # ── Surveillance (persistee) ────────────────────

    def _load_surveillance(self) -> dict:
        try:
            data = json.loads(self._surveillance_path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return {}
        return data if isinstance(data, dict) else {}

    def _save_surveillance(self) -> None:
        self._surv_updated = datetime.now().isoformat(timespec="seconds")
        try:
            self._surveillance_path.parent.mkdir(parents=True, exist_ok=True)
            self._surveillance_path.write_text(
                json.dumps({"armed": self._armed, "updated_at": self._surv_updated}),
                encoding="utf-8",
            )
        except OSError as exc:
            log.warning("Etat surveillance non sauvegarde : %s", exc)

    # ── Cameras ─────────────────────────────────────

    async def _network_cameras(self) -> list[dict]:
        """Cameras de type camera vues par HomeGraph (scan reseau)."""
        url = os.getenv("EXO_HOMEGRAPH_URL", "ws://127.0.0.1:8784")
        try:
            async with websockets.connect(url, open_timeout=3, close_timeout=1) as ws:
                await asyncio.wait_for(ws.recv(), 3)  # message ready
                await ws.send(json.dumps({"action": "gui_state"}))
                raw = await asyncio.wait_for(ws.recv(), 5)
        except Exception:
            return []
        try:
            devices = (json.loads(raw).get("data") or {}).get("devices", [])
        except (ValueError, AttributeError):
            return []
        return [d for d in devices
                if isinstance(d, dict) and d.get("type") == "camera"]

    def _cloud_cameras_sync(self) -> list[dict]:
        client = self._get_client()
        raw = client.load_cameras(refresh=False) or {}
        cameras = []
        for serial, st in raw.items():
            if isinstance(st, dict):
                cameras.append(self._normalize_cloud_camera(str(serial), st))
        return cameras

    @staticmethod
    def _normalize_cloud_camera(serial: str, st: dict) -> dict:
        raw_sw = st.get("switches") if isinstance(st.get("switches"), dict) else {}

        def sw(switch_id: int) -> bool:
            value = raw_sw.get(switch_id, raw_sw.get(str(switch_id)))
            return bool(value) if value is not None else False

        return {
            "id": f"ezviz:{serial}",
            "serial": serial,
            "name": str(st.get("name") or serial),
            "model": str(st.get("version") or ""),
            "online": st.get("status") == 1,
            "battery": st.get("battery_level"),
            "ip": str(st.get("local_ip") or st.get("wan_ip") or ""),
            "mac": normalize_mac(st.get("mac_address")),
            "room_id": "",
            "vendor": "EZVIZ",
            "cloud": True,
            "switches": {
                "audio": sw(22),
                "detection": sw(200),
                "tracking": sw(25),
                "light": sw(3),
                "infrared": sw(10),
                "privacy": sw(7),
            },
            "last_alarm": {
                "time": str(st.get("last_alarm_time") or ""),
                "type": str(st.get("last_alarm_type_name") or ""),
            },
        }

    @staticmethod
    def _merge_network(cloud: list[dict], network: list[dict]) -> list[dict]:
        """Complete les cameras cloud avec IP/MAC/piece du scan reseau."""
        used: set[str] = set()
        for cam in cloud:
            ip = str(cam.get("ip") or "")
            mac = normalize_mac(cam.get("mac"))
            name = str(cam.get("name") or "").strip().lower()
            match = None
            for dev in network:
                if ip and str(dev.get("ip") or "") == ip:
                    match = dev
                    break
            if match is None and mac:
                for dev in network:
                    if normalize_mac(dev.get("mac")) == mac:
                        match = dev
                        break
            if match is None and name:
                for dev in network:
                    if str(dev.get("name") or "").strip().lower() == name:
                        match = dev
                        break
            if match is None:
                continue
            key = str(match.get("id_exo") or match.get("id_origin") or match.get("name"))
            used.add(key)
            if not cam.get("ip") and match.get("ip"):
                cam["ip"] = str(match["ip"])
            if not cam.get("mac") and match.get("mac"):
                cam["mac"] = normalize_mac(match["mac"])
            cam["room_id"] = str(match.get("room_id") or "")
            if match.get("vendor"):
                cam["vendor"] = str(match["vendor"])
        for dev in network:
            key = str(dev.get("id_exo") or dev.get("id_origin") or dev.get("name"))
            if key in used:
                continue
            mac = normalize_mac(dev.get("mac"))
            cloud.append({
                "id": f"net:{mac or key}",
                "serial": "",
                "name": str(dev.get("name") or "Camera"),
                "model": "Reseau",
                "online": bool(dev.get("online", True)),
                "battery": None,
                "ip": str(dev.get("ip") or ""),
                "mac": mac,
                "room_id": str(dev.get("room_id") or ""),
                "vendor": str(dev.get("vendor") or "EZVIZ"),
                "cloud": False,
                "last_alarm": {"time": "", "type": ""},
            })
        return cloud

    async def list_cameras(self) -> tuple[list[dict], str]:
        network = await self._network_cameras()
        cloud: list[dict] = []
        error = ""
        if self.configured:
            try:
                cloud = await asyncio.to_thread(self._cloud_cameras_sync)
            except ServiceError as exc:
                error = str(exc)
            except Exception as exc:
                error = f"Compte EZVIZ indisponible : {exc}"
                log.warning("Inventaire EZVIZ : %s", exc)
        cameras = self._merge_network(cloud, network)
        for cam in cameras:
            cam["recording"] = bool(cam.get("serial") in self._recorders)
        self._last_cameras = cameras
        self._last_error = error
        return cameras, error

    # ── Flux direct / instantane ────────────────────

    def _live_url_sync(self, serial: str, quality: int = 2) -> str:
        """URL HLS via la session EZVIZ (API application)."""
        client = self._get_client()
        token = getattr(client, "_token", {}) or {}
        api = str(token.get("api_url") or self._host)
        url = f"https://{api}/api/lapp/v2/live/address/get"
        payload = {
            "deviceSerial": serial,
            "channelNo": 1,
            "protocol": 2,          # HLS
            "quality": int(quality),
            "expireTime": 600,
        }
        try:
            resp = client._session.post(url, data=payload, timeout=15)
            body = resp.json()
        except Exception as exc:
            raise ServiceError(f"Flux direct indisponible : {exc}") from exc
        data = body.get("data") if isinstance(body, dict) else None
        if isinstance(data, list) and data:
            data = data[0]
        stream_url = data.get("url") if isinstance(data, dict) else ""
        if not stream_url:
            meta = body.get("meta") if isinstance(body, dict) else {}
            code = (meta or {}).get("code") or (body or {}).get("code") or ""
            raise ServiceError(
                f"Flux direct indisponible (code {code}). Chiffrement video actif ?")
        return str(stream_url)

    async def get_stream_url(self, serial: str, quality: int = 2) -> dict:
        serial = normalize_serial(serial)
        if not serial:
            raise ServiceError("Camera sans numero de serie EZVIZ")
        url = await asyncio.to_thread(self._live_url_sync, serial, int(quality))
        return {"serial": serial, "url": url, "protocol": "hls"}

    async def get_snapshot(self, serial: str) -> dict:
        serial = normalize_serial(serial)
        if not serial:
            raise ServiceError("Camera sans numero de serie EZVIZ")

        def work() -> bytes:
            client = self._get_client()
            buf = io.BytesIO()
            client.save_image(serial, buf, channel=1)
            return buf.getvalue()

        data = await asyncio.to_thread(work)
        if not data:
            raise ServiceError("Instantane vide")
        mime = "image/jpeg" if data[:3] == b"\xff\xd8\xff" else "image/png"
        return {
            "serial": serial,
            "image": f"data:{mime};base64," + base64.b64encode(data).decode("ascii"),
            "at": time.time(),
        }

    # ── Commandes ───────────────────────────────────

    async def ptz(self, serial: str, command: str, action: str) -> dict:
        serial = normalize_serial(serial)
        cmd = str(command or "").upper().strip()
        act = str(action or "START").upper().strip()
        if not serial:
            raise ServiceError("Camera sans numero de serie EZVIZ")
        if cmd not in PTZ_COMMANDS:
            raise ServiceError(f"Commande PTZ inconnue : {command}")
        if act not in PTZ_ACTIONS:
            raise ServiceError(f"Action PTZ inconnue : {action}")

        def work():
            self._get_client().ptz_control(cmd, serial, act)

        await asyncio.to_thread(work)
        return {"serial": serial, "command": cmd, "action": act}

    async def set_defence(self, serial: str, enabled: bool) -> dict:
        serial = normalize_serial(serial)
        if not serial:
            raise ServiceError("Camera sans numero de serie EZVIZ")

        def work():
            self._get_client().set_camera_defence(serial, 1 if enabled else 0)

        await asyncio.to_thread(work)
        return {"serial": serial, "enabled": bool(enabled)}

    async def set_switch(self, serial: str, name: str, enabled: bool) -> dict:
        serial = normalize_serial(serial)
        key = str(name or "").strip().lower()
        if not serial:
            raise ServiceError("Camera sans numero de serie EZVIZ")
        if key != "siren" and key != "motion" and key not in CAMERA_SWITCHES:
            raise ServiceError(f"Reglage inconnu : {name}")

        def work():
            client = self._get_client()
            if key == "siren":
                client.sound_alarm(serial, 1 if enabled else 0)
            elif key == "motion":
                client.set_camera_defence(serial, 1 if enabled else 0)
            else:
                switch_id, channel = CAMERA_SWITCHES[key]
                client.set_camera_switch(serial, switch_id, bool(enabled), channel_no=channel)

        await asyncio.to_thread(work)
        return {"serial": serial, "switch": key, "enabled": bool(enabled)}

    async def set_surveillance(self, armed: bool) -> dict:
        """Arme/desarme la detection sur toutes les cameras du compte."""
        if not self.configured:
            raise ServiceError(
                "Compte EZVIZ non configure (EXO_EZVIZ_USERNAME / EXO_EZVIZ_PASSWORD dans .env)")
        cameras, error = await self.list_cameras()
        serials = [c["serial"] for c in cameras if c.get("serial")]
        if error or not serials:
            raise ServiceError(error or "Aucune camera EZVIZ dans le compte")

        def work() -> tuple[int, list[str]]:
            client = self._get_client()
            done, failures = 0, []
            for serial in serials:
                try:
                    client.set_camera_defence(serial, 1 if armed else 0)
                    done += 1
                except Exception as exc:
                    failures.append(f"{serial} : {exc}")
            return done, failures

        done, failures = await asyncio.to_thread(work)
        if done == 0:
            raise ServiceError("Aucune camera modifiee" + (f" ({failures[0]})" if failures else ""))
        self._armed = bool(armed)
        self._save_surveillance()
        log.info("Surveillance %s sur %d camera(s)", "armee" if armed else "desarmee", done)
        state = await self.get_state()
        state["failures"] = failures
        return state

    # ── Enregistrement local ────────────────────────

    async def record_start(self, serial: str, duration_s: object = 60) -> dict:
        serial = normalize_serial(serial)
        if not serial:
            raise ServiceError("Camera sans numero de serie EZVIZ")
        if serial in self._recorders:
            raise ServiceError("Enregistrement deja en cours pour cette camera")
        try:
            duration = float(duration_s)  # type: ignore[arg-type]
        except (TypeError, ValueError):
            duration = 60.0
        duration = max(5.0, min(duration, 3600.0))
        url = await asyncio.to_thread(self._live_url_sync, serial, 2)
        name = f"{serial}_{time.strftime('%Y%m%d_%H%M%S')}.mkv"
        path = self._recordings_dir / name
        path.parent.mkdir(parents=True, exist_ok=True)
        stop = threading.Event()
        self._recorders[serial] = {"stop": stop, "path": path, "started": time.time()}
        threading.Thread(
            target=self._record_loop,
            args=(serial, url, path, stop, duration),
            name=f"ezviz-rec-{serial}",
            daemon=True,
        ).start()
        log.info("Enregistrement %s -> %s (%.0f s max)", serial, name, duration)
        return {"serial": serial, "recording": True, "name": name, "duration": duration}

    async def record_stop(self, serial: str) -> dict:
        serial = normalize_serial(serial)
        rec = self._recorders.get(serial)
        if rec is None:
            raise ServiceError("Aucun enregistrement en cours pour cette camera")
        rec["stop"].set()
        return {"serial": serial, "recording": False, "stopping": True}

    def _record_loop(self, serial: str, url: str, path: Path,
                     stop: threading.Event, duration: float) -> None:
        try:
            try:
                import av
            except ImportError:
                log.error("PyAV absent : enregistrement impossible")
                return
            deadline = time.monotonic() + duration
            try:
                with av.open(url, timeout=(10, 20)) as inc:
                    out = av.open(str(path), "w", format="matroska")
                    mapping = {}
                    for st in inc.streams:
                        if st.type in ("video", "audio"):
                            try:
                                mapping[st.index] = out.add_stream(template=st)
                            except Exception as exc:
                                log.warning("Flux %s ignore (%s) : %s", serial, st.type, exc)
                    try:
                        for packet in inc.demux():
                            if stop.is_set() or time.monotonic() >= deadline:
                                break
                            if packet.dts is None:
                                continue
                            target = mapping.get(packet.stream.index)
                            if target is None:
                                continue
                            packet.stream = target
                            out.mux(packet)
                    finally:
                        out.close()
                log.info("Clip enregistre : %s", path.name)
            except Exception as exc:
                log.warning("Enregistrement %s echoue : %s", serial, exc)
                try:
                    if path.exists() and path.stat().st_size == 0:
                        path.unlink()
                except OSError:
                    pass
        finally:
            self._recorders.pop(serial, None)

    def list_recordings(self) -> list[dict]:
        folder = self._recordings_dir
        if not folder.is_dir():
            return []
        active = {Path(rec["path"]).name for rec in self._recorders.values()}
        items = []
        for p in folder.iterdir():
            if not p.is_file() or p.suffix.lower() not in RECORDING_EXTS:
                continue
            if p.name in active:
                continue
            try:
                st = p.stat()
            except OSError:
                continue
            if st.st_size <= 0:
                continue
            items.append({
                "id": p.name,
                "name": p.name,
                "serial": p.stem.split("_", 1)[0],
                "size": st.st_size,
                "mtime": st.st_mtime,
                "started_at": _fmt_time(st.st_mtime),
                "url": p.as_uri(),
            })
        items.sort(key=lambda r: r["mtime"], reverse=True)
        return items

    def delete_recording(self, name: str) -> dict:
        safe = Path(str(name or "")).name
        if not safe or safe != str(name) or Path(safe).suffix.lower() not in RECORDING_EXTS:
            raise ServiceError("Nom d'enregistrement invalide")
        path = self._recordings_dir / safe
        if path.name in {Path(rec["path"]).name for rec in self._recorders.values()}:
            raise ServiceError("Enregistrement en cours")
        try:
            path.unlink()
        except FileNotFoundError as exc:
            raise ServiceError("Enregistrement introuvable") from exc
        except OSError as exc:
            raise ServiceError(f"Suppression impossible : {exc}") from exc
        return {"deleted": safe}

    # ── Detection intelligente / evenements ─────────

    @staticmethod
    def _parse_alarms(cam: dict, resp: object) -> list[dict]:
        data = resp.get("data") if isinstance(resp, dict) else None
        if isinstance(data, dict):
            items = data.get("alarmList") or data.get("list") or []
        elif isinstance(data, list):
            items = data
        else:
            items = []
        events = []
        for it in items:
            if not isinstance(it, dict):
                continue
            ts = _to_epoch(it.get("alarmTime") or it.get("time"))
            text = str(it.get("alarmName") or it.get("alarmType") or "Alerte")
            events.append({
                "serial": str(cam.get("serial") or ""),
                "camera": str(cam.get("name") or ""),
                "type": text,
                "time": str(it.get("timeStr") or it.get("alarmTimeStr") or _fmt_time(ts)),
                "ts": ts,
                "image": str(it.get("picUrl") or ""),
            })
        return events

    def _events_sync(self) -> list[dict]:
        client = self._get_client()
        events: list[dict] = []
        for cam in self._last_cameras:
            serial = cam.get("serial")
            if not serial:
                continue
            try:
                resp = client.get_alarminfo(serial, limit=EVENTS_LIMIT)
            except Exception as exc:
                log.debug("Alarmes %s indisponibles : %s", serial, exc)
                continue
            events.extend(self._parse_alarms(cam, resp))
        events.sort(key=lambda e: e.get("ts") or 0, reverse=True)
        return events[:20]

    async def get_events(self, force: bool = False) -> list[dict]:
        if not self.configured:
            return []
        if not self._last_cameras:
            await self.list_cameras()
        now = time.monotonic()
        if not force and self._events_cache and now - self._events_cache[0] < EVENTS_TTL_S:
            return self._events_cache[1]
        try:
            events = await asyncio.to_thread(self._events_sync)
        except ServiceError:
            return []
        except Exception as exc:
            log.warning("Evenements EZVIZ : %s", exc)
            return []
        self._events_cache = (now, events)
        return events

    # ── Etat complet pour la GUI ────────────────────

    async def get_state(self) -> dict:
        cameras, error = await self.list_cameras()
        events = await self.get_events() if (self.configured and not error) else []
        return {
            "configured": self.configured,
            "error": error,
            "surveillance": {
                "armed": self._armed,
                "updated_at": self._surv_updated,
                "cameras": sum(1 for c in cameras if c.get("serial")),
            },
            "cameras": cameras,
            "recordings": self.list_recordings(),
            "events": events,
            "region": self._region or "eu",
        }

    # ── API du service ──────────────────────────────

    def capabilities(self) -> list[str]:
        return ["list_cameras", "state", "get_snapshot", "get_stream_url", "ptz",
                "set_switch", "set_defence", "set_surveillance", "record_start",
                "record_stop", "list_recordings", "delete_recording", "get_events",
                "apply_command", "capabilities", "metadata"]

    def metadata(self) -> dict:
        return {
            "name": "camera",
            "version": "v3",
            "backend": "ezviz-cloud",
            "configured": self.configured,
            "cameras_count": len(self._last_cameras),
            "surveillance_armed": self._armed,
        }

    async def dispatch(self, action: str, params: dict | None = None) -> dict:
        """Traite une action WS et renvoie {ok, data|error}."""
        params = params if isinstance(params, dict) else {}
        try:
            if action == "ping":
                data: object = {"pong": True}
            elif action == "capabilities":
                data = self.capabilities()
            elif action == "metadata":
                data = self.metadata()
            elif action in ("list_cameras", "list_devices"):
                cameras, error = await self.list_cameras()
                data = {"devices": [dict(c) for c in cameras], "error": error}
            elif action == "state":
                data = await self.get_state()
            elif action == "get_snapshot":
                data = await self.get_snapshot(_serial_param(params))
            elif action == "get_stream_url":
                data = await self.get_stream_url(_serial_param(params), params.get("quality", 2))
            elif action == "ptz":
                data = await self.ptz(_serial_param(params), params.get("command", ""),
                                      params.get("action", "START"))
            elif action == "set_switch":
                data = await self.set_switch(_serial_param(params), params.get("switch", ""),
                                             bool(params.get("enabled", False)))
            elif action == "set_defence":
                data = await self.set_defence(_serial_param(params),
                                              bool(params.get("enabled", False)))
            elif action == "set_surveillance":
                data = await self.set_surveillance(bool(params.get("armed", False)))
            elif action == "record_start":
                data = await self.record_start(_serial_param(params),
                                               params.get("duration", 60))
            elif action == "record_stop":
                data = await self.record_stop(_serial_param(params))
            elif action == "list_recordings":
                data = {"recordings": self.list_recordings()}
            elif action == "delete_recording":
                data = self.delete_recording(str(params.get("name", "")))
            elif action == "get_events":
                data = {"events": await self.get_events(force=True)}
            elif action == "apply_command":
                command = str(params.get("command") or "")
                if command == "snapshot":
                    data = await self.get_snapshot(_serial_param(params))
                elif command == "stream":
                    data = await self.get_stream_url(_serial_param(params))
                else:
                    raise ServiceError(f"Commande inconnue : {command}")
            else:
                raise ServiceError(f"Action inconnue : {action}")
            return {"ok": True, "data": data}
        except ServiceError as exc:
            return {"ok": False, "error": str(exc)}
        except Exception as exc:
            log.exception("CameraService %s : %s", action, exc)
            return {"ok": False, "error": f"Erreur camera : {exc}"}


async def handle_client(ws, svc: CameraService) -> None:
    await ws.send(json.dumps({
        "type": "ready", "service": "camera", "version": "v3"
    }))
    try:
        async for raw in ws:
            if not isinstance(raw, str):
                continue
            try:
                msg = json.loads(raw)
            except (ValueError, TypeError) as e:
                log.warning("camera: invalid JSON dropped (%s): %.80s", e, raw)
                continue
            action = str(msg.get("action") or msg.get("type") or "")
            params = msg.get("params") if isinstance(msg.get("params"), dict) else {}
            if action == "ping":
                await ws.send(json.dumps({"type": "pong", "ok": True, "data": {"pong": True}}))
                continue
            reply = await svc.dispatch(action, params)
            await ws.send(json.dumps(reply))

    except websockets.exceptions.ConnectionClosed:
        pass
    except Exception as e:
        log.error("Handler error: %s", e)


async def main() -> None:
    parser = argparse.ArgumentParser(description="EXO Camera Service (EZVIZ)")
    parser.add_argument("--host", default="localhost")
    parser.add_argument("--port", type=int, default=PORT)
    args = parser.parse_args()

    ensure_single_instance(args.port, "camera_service")
    _v9 = init_v9("camera_service", args.port)

    svc = CameraService()
    log.info("EZVIZ configured: %s (region %s)", svc.configured, svc._region or "eu")

    server = await websockets.serve(
        lambda ws: handle_client(ws, svc),
        args.host, args.port,
        ping_interval=None, ping_timeout=None,
    )
    log.info("CameraService on ws://%s:%d", args.host, args.port)
    await asyncio.Future()


if __name__ == "__main__":
    asyncio.run(main())
