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
import queue
import re
import shutil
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
DEFAULT_MEDIA_KEYS_PATH = PROJECT_DIR / "config" / "ezviz_keys.json"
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


def _channel_value(value: object, default: int = 1) -> int:
    """Canal/objectif demande : 1 = wide, 2 = focus PTZ."""
    try:
        channel = int(value or default)
    except (TypeError, ValueError):
        return default
    return channel if channel >= 1 else default


def _camera_key(serial: str, channel: int = 1) -> str:
    """Cle interne d'une camera pour un objectif : serie, ou serie:canal."""
    return serial if channel == 1 else f"{serial}:{channel}"


def _unique_serials(cameras: list[dict]) -> list[str]:
    """Series uniques : les objectifs d'une meme camera comptent une fois."""
    return list(dict.fromkeys(
        str(cam.get("serial")) for cam in cameras if cam.get("serial")
    ))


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


class _LiveStreamSession:
    """Flux MPEG-TS partage : prechauffe avant l'ouverture Qt et bufferise."""

    MAX_BUFFER = 2 * 1024 * 1024
    # Delai avant fermeture apres le depart du dernier client.
    IDLE_NO_CLIENT = 5.0
    # Delai pour qu'un client vienne consommer la prechauffe.
    IDLE_PREWARM = 12.0

    def __init__(self, serial: str, channel: int = 1):
        self.serial = serial
        self.channel = channel
        self.condition = threading.Condition()
        self.buffer = bytearray()
        self.subscribers: list[queue.Queue] = []
        self.closed = False
        self.error = ""
        self.ready = False
        self.had_subscriber = False
        self.last_subscriber = time.monotonic()
        self._idle_timer: threading.Timer | None = None

    def _wake_subscribers_locked(self) -> None:
        for q in self.subscribers:
            q.put(None)
        self.subscribers.clear()
        self.condition.notify_all()

    def _close_locked(self, error: str = "") -> None:
        if self.closed:
            return
        self.closed = True
        if error:
            self.error = error
        self._cancel_idle_timer_locked()
        self._wake_subscribers_locked()

    def write(self, data: bytes) -> int:
        if not data:
            return 0
        with self.condition:
            if self.closed:
                raise ConnectionAbortedError(self.error or "flux ferme")
            now = time.monotonic()
            if self.ready and not self.subscribers:
                limit = (self.IDLE_NO_CLIENT if self.had_subscriber
                         else self.IDLE_PREWARM)
                if now - self.last_subscriber > limit:
                    raise ConnectionAbortedError("aucun client")
            if self.subscribers:
                for q in self.subscribers:
                    q.put(bytes(data))
            else:
                self.buffer.extend(data)
                overflow = len(self.buffer) - self.MAX_BUFFER
                if overflow > 0:
                    del self.buffer[:overflow - (overflow % 188)]
                if not self.ready:
                    self.ready = True
                    self.last_subscriber = now
            self.condition.notify_all()
        return len(data)

    def flush(self) -> None:
        return None

    def wait_ready(self, timeout: float) -> bool:
        deadline = time.monotonic() + timeout
        with self.condition:
            while not self.buffer and not self.closed:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    return False
                self.condition.wait(min(remaining, 0.5))
            return bool(self.buffer)

    def has_data(self) -> bool:
        with self.condition:
            return bool(self.buffer)

    def _cancel_idle_timer_locked(self) -> None:
        if self._idle_timer is not None:
            self._idle_timer.cancel()
            self._idle_timer = None

    def _on_idle_timeout(self) -> None:
        with self.condition:
            if self.closed or self.subscribers:
                return
            elapsed = time.monotonic() - self.last_subscriber
            if elapsed < self.IDLE_NO_CLIENT:
                return
            self._close_locked("aucun client")

    def _arm_idle_timer_locked(self) -> None:
        self._cancel_idle_timer_locked()
        if self.closed or self.subscribers:
            return
        timer = threading.Timer(self.IDLE_NO_CLIENT, self._on_idle_timeout)
        timer.daemon = True
        self._idle_timer = timer
        timer.start()

    def subscribe(self):
        q: queue.Queue = queue.Queue()
        with self.condition:
            # Direct courant seulement : le tampon de prechauffe est jete.
            # Si le flux est deja ferme, on livre les derniers octets.
            initial = bytes(self.buffer) if self.closed else b""
            self.buffer.clear()
            self.subscribers.append(q)
            self.had_subscriber = True
            self._cancel_idle_timer_locked()
            self.last_subscriber = time.monotonic()
            if self.closed:
                q.put(None)
        return initial, q

    def unsubscribe(self, q: queue.Queue) -> None:
        with self.condition:
            if q not in self.subscribers:
                return
            self.subscribers.remove(q)
            self.last_subscriber = time.monotonic()
            self._arm_idle_timer_locked()

    def close(self, error: str = "") -> None:
        with self.condition:
            self._close_locked(error)


class CameraService:
    """Service video-surveillance EZVIZ."""

    # Duree de validite des metadonnees VTM en cache (secondes).
    VTM_CACHE_TTL = 600.0

    def __init__(
        self,
        username: str | None = None,
        password: str | None = None,
        region: str | None = None,
        session_path: Path | None = None,
        surveillance_path: Path | None = None,
        media_keys_path: Path | None = None,
        recordings_dir: Path | None = None,
        client_factory=None,
        stream_port: int | None = None,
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
        self._media_keys_path = Path(media_keys_path or DEFAULT_MEDIA_KEYS_PATH)
        self._recordings_dir = Path(recordings_dir or DEFAULT_RECORDINGS_DIR)
        self._client_factory = client_factory

        self._client = None
        self._client_lock = threading.Lock()
        self._last_cameras: list[dict] = []
        self._last_error = ""
        self._events_cache: tuple[float, list[dict]] | None = None
        self._events_task: asyncio.Task | None = None
        self._recorders: dict[str, dict] = {}
        # Proxy local MPEG-TS pour la lecture directe (WebSocket/Video QML).
        raw_port = (stream_port if stream_port is not None
                    else os.getenv("EXO_EZVIZ_STREAM_PORT", "8791"))
        try:
            self._stream_port = int(raw_port)
        except (TypeError, ValueError):
            self._stream_port = 8791
        self._proxy_port = 0
        self._proxy_server = None
        self._proxy_lock = threading.Lock()
        self._stream_sessions: dict[str, _LiveStreamSession] = {}
        self._stream_sessions_lock = threading.Lock()
        # Metadonnees VTM par objectif : (instant, ressource, serveur VTM).
        self._vtm_cache: dict[str, tuple[float, dict, dict]] = {}
        self._vtm_lock = threading.Lock()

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
        # Seules les cameras du scan reseau : les entites HA et les cartes
        # EZVIZ deja publiees ne doivent pas etre renvoyees en doublon.
        return [d for d in devices
                if isinstance(d, dict) and d.get("type") == "camera"
                and d.get("source") == "network"]

    def _cloud_cameras_sync(self) -> list[dict]:
        client = self._get_client()
        raw = client.load_cameras(refresh=False) or {}
        cameras: list[dict] = []
        for serial, st in raw.items():
            if isinstance(st, dict):
                cameras.extend(self._normalize_cloud_camera(str(serial), st))
        return cameras

    @staticmethod
    def _lens_entries(st: dict) -> list[tuple[int, str]]:
        """Objectifs video exposes par la camera (canal + libelle)."""
        resources = st.get("resourceInfos")
        if not isinstance(resources, list):
            return []
        found: list[tuple[int, dict]] = []
        for item in resources:
            if not isinstance(item, dict):
                continue
            index = str(item.get("localIndex") or "")
            if not index.isdigit() or int(index) < 1:
                continue
            category = str(item.get("resourceCategory") or "")
            identifier = str(item.get("resourceIdentifier") or "")
            if category != "Video" and not identifier.startswith("Video"):
                continue
            found.append((int(index), item))
        if len(found) <= 1:
            return []
        found.sort(key=lambda pair: pair[0])
        entries: list[tuple[int, str]] = []
        for pos, (channel, item) in enumerate(found):
            name = str(item.get("resourceName") or "")
            suffix = name.rsplit("-", 1)[-1].strip().upper() if "-" in name else ""
            if suffix in ("WL", "WIDE"):
                lens = "Wide"
            elif suffix in ("PT", "PTZ", "FOCUS"):
                lens = "Focus PTZ"
            elif pos == 0:
                lens = "Wide"
            elif pos == 1:
                lens = "Focus PTZ"
            else:
                lens = f"Objectif {channel}"
            entries.append((channel, lens))
        return entries

    @staticmethod
    def _normalize_cloud_camera(serial: str, st: dict) -> list[dict]:
        raw_sw = st.get("switches") if isinstance(st.get("switches"), dict) else {}

        def sw(switch_id: int) -> bool:
            value = raw_sw.get(switch_id, raw_sw.get(str(switch_id)))
            return bool(value) if value is not None else False

        base_name = str(st.get("name") or serial)
        lenses = CameraService._lens_entries(st) or [(1, "")]
        dual = len(lenses) > 1
        result: list[dict] = []
        for channel, lens in lenses:
            result.append({
                "id": (f"ezviz:{serial}:{channel}" if dual
                       else f"ezviz:{serial}"),
                "id_origin": f"ezviz:{serial}",
                "source": "ezviz",
                "type": "camera",
                "serial": serial,
                "channel": channel,
                "lens": lens,
                "base_name": base_name,
                "name": base_name,
                "display_name": f"{base_name} · {lens}" if lens else base_name,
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
            })
        return result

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
                "id_origin": mac or key,
                "source": "network",
                "type": "camera",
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
        network_task = asyncio.create_task(self._network_cameras())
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
        network = await network_task
        cameras = self._merge_network(cloud, network)
        for cam in cameras:
            key = _camera_key(str(cam.get("serial") or ""),
                              _channel_value(cam.get("channel")))
            cam["recording"] = bool(cam.get("serial") and key in self._recorders)
        self._last_cameras = cameras
        self._last_error = error
        return cameras, error

    # ── Flux direct / instantane ────────────────────

    def _ffmpeg_path(self) -> str:
        """Chemin ffmpeg : variable d'env, PATH, puis imageio-ffmpeg."""
        env_path = os.getenv("EXO_FFMPEG_PATH", "").strip()
        if env_path:
            return env_path
        found = shutil.which("ffmpeg")
        if found:
            return found
        try:
            import imageio_ffmpeg
            return imageio_ffmpeg.get_ffmpeg_exe()
        except Exception as exc:
            raise ServiceError(
                "ffmpeg absent : installer imageio-ffmpeg dans .venv_camera") from exc

    def _ensure_stream_proxy(self) -> int:
        """Demarre le proxy HTTP local MPEG-TS (une seule instance)."""
        with self._proxy_lock:
            if self._proxy_server is not None:
                return self._proxy_port
            from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

            service = self

            class StreamHandler(BaseHTTPRequestHandler):
                protocol_version = "HTTP/1.0"

                def log_message(self, fmt, *args):
                    log.debug("Stream proxy: " + fmt, *args)

                def do_GET(self):
                    from urllib.parse import parse_qs

                    path, _, raw_query = self.path.partition("?")
                    prefix = "/stream/"
                    if not path.startswith(prefix) or not path.endswith(".ts"):
                        self.send_error(404, "Flux inconnu")
                        return
                    serial = normalize_serial(path[len(prefix):-3])
                    if not re.fullmatch(r"[A-Za-z0-9_-]+", serial or ""):
                        self.send_error(404, "Camera inconnue")
                        return
                    raw_channel = (parse_qs(raw_query).get("channel") or [None])[0]
                    channel = _channel_value(raw_channel)
                    started = False
                    handler = self
                    session = service._get_or_start_stream_session(
                        serial, channel=channel)
                    initial, subscriber = session.subscribe()

                    def start_headers():
                        nonlocal started
                        if not started:
                            handler.send_response(200)
                            handler.send_header("Content-Type", "video/MP2T")
                            handler.send_header("Cache-Control", "no-store")
                            handler.send_header("Connection", "close")
                            handler.end_headers()
                            started = True

                    try:
                        # Envoie les en-tetes tout de suite : le lecteur attend
                        # les premieres donnees cloud sans perdre la connexion.
                        start_headers()
                        if initial:
                            handler.wfile.write(initial)
                            handler.wfile.flush()
                        while True:
                            try:
                                chunk = subscriber.get(timeout=1.0)
                            except queue.Empty:
                                continue
                            if chunk is None:
                                break
                            start_headers()
                            handler.wfile.write(chunk)
                            handler.wfile.flush()
                    except (BrokenPipeError, ConnectionResetError,
                            ConnectionAbortedError):
                        pass
                    except Exception as exc:
                        log.warning("Flux direct %s : %s", serial, exc)
                        if not started:
                            try:
                                handler.send_error(502, "Flux direct indisponible")
                            except Exception:
                                pass
                    finally:
                        session.unsubscribe(subscriber)

            try:
                server = ThreadingHTTPServer(("127.0.0.1", self._stream_port),
                                             StreamHandler)
            except OSError:
                server = ThreadingHTTPServer(("127.0.0.1", 0), StreamHandler)
            server.daemon_threads = True
            self._proxy_port = int(server.server_address[1])
            self._proxy_server = server
            threading.Thread(target=server.serve_forever,
                             name="ezviz-stream-proxy", daemon=True).start()
            log.info("Proxy flux EZVIZ : http://127.0.0.1:%d", self._proxy_port)
            return self._proxy_port

    def _get_or_start_stream_session(
        self, serial: str, *, channel: int = 1, allow_closed: bool = True
    ) -> _LiveStreamSession:
        """Session de flux active, ou session terminee avec donnees a lire."""
        key = _camera_key(serial, channel)
        with self._stream_sessions_lock:
            existing = self._stream_sessions.get(key)
            if existing is not None:
                if not existing.closed or (allow_closed and existing.has_data()):
                    return existing
            session = _LiveStreamSession(serial, channel)
            self._stream_sessions[key] = session
        threading.Thread(
            target=self._run_stream_session, args=(session,),
            name=f"ezviz-stream-{key}", daemon=True).start()
        return session

    def _run_stream_session(self, session: _LiveStreamSession) -> None:
        reason = "fin du flux"
        try:
            self._stream_to(session.serial, session, channel=session.channel)
        except (BrokenPipeError, ConnectionResetError,
                ConnectionAbortedError) as exc:
            reason = str(exc) or "client parti"
            session.close(reason)
        except Exception as exc:
            reason = str(exc)
            log.warning("Flux direct %s : %s",
                        _camera_key(session.serial, session.channel), exc)
            session.close(reason)
        else:
            session.close()
        log.info("Flux direct %s ferme (%s)",
                 _camera_key(session.serial, session.channel), reason)

    def _load_media_keys(self) -> dict[str, str]:
        try:
            raw = json.loads(self._media_keys_path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return {}
        if not isinstance(raw, dict):
            return {}
        return {
            str(k): str(v) for k, v in raw.items()
            if isinstance(k, str) and isinstance(v, str) and v
        }

    def _save_media_key(self, serial: str, key: str) -> None:
        keys = self._load_media_keys()
        keys[serial] = key
        try:
            self._media_keys_path.parent.mkdir(parents=True, exist_ok=True)
            tmp = self._media_keys_path.with_name(
                self._media_keys_path.name + ".tmp")
            tmp.write_text(json.dumps(keys, indent=2), encoding="utf-8")
            tmp.replace(self._media_keys_path)
        except OSError as exc:
            log.warning("Cle video non sauvegardee : %s", exc)

    def _media_key(self, serial: str) -> str:
        """Cle de dechiffrement video EZVIZ (cache local ou cloud)."""
        cached = self._load_media_keys().get(serial, "")
        if cached:
            return cached
        client = self._get_client()
        try:
            key = client.get_cam_key(serial, max_retries=1)
        except Exception as exc:
            if type(exc).__name__ == "EzvizAuthVerificationCode":
                raise ServiceError(
                    "Code de verification EZVIZ requis pour dechiffrer la video. "
                    "Relance la recuperation des cles avec le code recu par e-mail."
                ) from exc
            raise ServiceError(f"Cle video indisponible : {exc}") from exc
        if not key:
            raise ServiceError("Cle video EZVIZ introuvable pour cette camera")
        self._save_media_key(serial, str(key))
        return str(key)

    def _vtm_entry(self, key: str) -> tuple[dict, dict] | None:
        """Metadonnees VTM en cache (ressource, serveur) si encore valides."""
        with self._vtm_lock:
            cached = self._vtm_cache.get(key)
        if cached is None or time.monotonic() - cached[0] > self.VTM_CACHE_TTL:
            return None
        return cached[1], cached[2]

    def _stream_url_for(self, client, serial: str, channel: int,
                        refresh: bool = False) -> tuple[str, bool]:
        """URL ysproto du flux et indicateur d'utilisation du cache VTM."""
        from pyezvizapi.streaming.cloud.bootstrap import (
            build_vtm_url,
            get_cloud_stream_info,
            get_vtdu_token_v2,
        )
        key = _camera_key(serial, channel)
        entry = None if refresh else self._vtm_entry(key)
        if entry is None:
            info = get_cloud_stream_info(client, serial, channel=channel,
                                         refresh_vtm=True)
            resource, vtm = info["resource"], info["vtm"]
            with self._vtm_lock:
                self._vtm_cache[key] = (time.monotonic(), resource, vtm)
            return str(info["stream_url"]), False
        resource, vtm = entry
        token = get_vtdu_token_v2(client)["tokens"][0]
        host = str(vtm.get("externalIp") or vtm.get("domain")
                   or vtm.get("internalIp") or "").strip()
        url = build_vtm_url(
            host, int(vtm["port"]), serial,
            str(resource.get("streamBizUrl") or ""), token,
            channel=channel,
        )
        return url, True

    def _forget_vtm(self, key: str) -> None:
        with self._vtm_lock:
            self._vtm_cache.pop(key, None)

    def _stream_to(self, serial: str, output, channel: int = 1) -> None:
        """Copie le flux VTM dechiffre de la camera en MPEG-TS vers output."""
        try:
            from pyezvizapi.cli import main as cli_main
            from pyezvizapi.cli.commands.cloud_stream import (
                _stream_payload_decryptors_with_key,
            )
            from pyezvizapi.streaming.cloud.bootstrap import (
                copy_cloud_stream_packets_to_mpegts,
                _closing_unconnected_cloud_stream,
                _start_bounded_cloud_stream,
            )
            from pyezvizapi.streaming.cloud.protocol import VtmStreamClient
            from pyezvizapi.streaming.media.mpegps import (
                _mpeg_ps_complete_packet_ranges,
            )
        except ImportError as exc:
            raise ServiceError(
                "Bibliotheque pyezvizapi absente (utiliser .venv_camera)") from exc
        client = self._get_client()
        key = self._media_key(serial)
        wrote_any = False

        class _GuardWriter:
            def write(self, data):
                nonlocal wrote_any
                if data:
                    wrote_any = True
                return output.write(data)

            def flush(self):
                return output.flush()

        class _VideoOnlyPsTransform:
            """Garde pack/systeme + video E0, retire audio et doublon E1."""

            def __init__(self, base):
                self._base = base

            def _filter(self, data: bytes) -> bytes:
                if not data:
                    return data
                ranges = _mpeg_ps_complete_packet_ranges(data)
                keep_ids = (0xBA, 0xBB, 0xBC, 0xBE, 0xBF, 0xE0)
                return b"".join(
                    data[r.start:r.end] for r in ranges
                    if r.stream_id in keep_ids
                )

            def __call__(self, data: bytes) -> bytes:
                return self._filter(self._base(data))

            def flush(self) -> bytes:
                if hasattr(self._base, "flush"):
                    return self._filter(self._base.flush())
                return b""

        def run_stream(video_only: bool) -> None:
            mpegps_transform, rtp_transform, rtp_audio_key = (
                _stream_payload_decryptors_with_key(
                    client, serial, codec="auto", media_key=key,
                    _owner=cli_main,
                )
            )
            if video_only:
                mpegps_transform = _VideoOnlyPsTransform(mpegps_transform)
                rtp_audio_key = None
            cache_key = _camera_key(serial, channel)
            for attempt in (0, 1):
                url, from_cache = self._stream_url_for(
                    client, serial, channel, refresh=attempt > 0)
                stream = VtmStreamClient(url, timeout=10.0)
                try:
                    with _closing_unconnected_cloud_stream(stream):
                        deadline = _start_bounded_cloud_stream(
                            stream, timeout=10.0, duration_seconds=None,
                            monotonic=time.monotonic)
                        copy_cloud_stream_packets_to_mpegts(
                            stream, _GuardWriter(),
                            ffmpeg_path=self._ffmpeg_path(),
                            max_packets=None,
                            first_packet_deadline=deadline,
                            startup_timeout_seconds=15.0,
                            mpegps_transform=mpegps_transform,
                            rtp_transform=rtp_transform,
                            rtp_audio_key=rtp_audio_key,
                        )
                    return
                except Exception:
                    if not from_cache or wrote_any:
                        raise
                    log.warning("Flux direct %s : cache VTM invalide, "
                                "rechargement", cache_key)
                    self._forget_vtm(cache_key)

        try:
            run_stream(False)
        except Exception as exc:
            text = str(exc)
            audio_failure = ("aac @" in text or "Could not write header" in text)
            if wrote_any or not audio_failure:
                raise
            log.warning("Flux direct %s : audio invalide, relance sans audio",
                        serial)
            run_stream(True)

    def _proxy_url_sync(self, serial: str, channel: int = 1) -> str:
        """URL du proxy local MPEG-TS pour une camera et un objectif."""
        if not self.configured:
            raise ServiceError(
                "Compte EZVIZ non configure (EXO_EZVIZ_USERNAME / EXO_EZVIZ_PASSWORD dans .env)")
        serial = normalize_serial(serial)
        if not re.fullmatch(r"[A-Za-z0-9_-]+", serial or ""):
            raise ServiceError("Camera sans numero de serie EZVIZ")
        channel = _channel_value(channel)
        port = self._ensure_stream_proxy()
        # Attend les premieres donnees : FFmpeg/Qt abandonne si l'en-tete
        # HTTP n'arrive pas avec le debut du flux.
        session = self._get_or_start_stream_session(
            serial, channel=channel, allow_closed=False)
        session.wait_ready(20.0)
        suffix = "" if channel == 1 else f"?channel={channel}"
        return f"http://127.0.0.1:{port}/stream/{serial}.ts{suffix}"

    async def get_stream_url(self, serial: str, quality: int = 2,
                             channel: int = 1) -> dict:
        serial = normalize_serial(serial)
        if not serial:
            raise ServiceError("Camera sans numero de serie EZVIZ")
        channel = _channel_value(channel)
        url = await asyncio.to_thread(self._proxy_url_sync, serial, channel)
        return {"serial": serial, "channel": channel, "url": url,
                "protocol": "mpegts"}

    async def get_snapshot(self, serial: str, channel: int = 1) -> dict:
        serial = normalize_serial(serial)
        if not serial:
            raise ServiceError("Camera sans numero de serie EZVIZ")
        channel = _channel_value(channel)

        def work() -> bytes:
            client = self._get_client()
            buf = io.BytesIO()
            client.save_image(serial, buf, channel=channel)
            return buf.getvalue()

        data = await asyncio.to_thread(work)
        if not data:
            raise ServiceError("Instantane vide")
        mime = "image/jpeg" if data[:3] == b"\xff\xd8\xff" else "image/png"
        return {
            "serial": serial,
            "channel": channel,
            "image": f"data:{mime};base64," + base64.b64encode(data).decode("ascii"),
            "at": time.time(),
        }

    # ── Commandes ───────────────────────────────────

    async def ptz(self, serial: str, command: str, action: str,
                  channel: int = 1) -> dict:
        serial = normalize_serial(serial)
        cmd = str(command or "").upper().strip()
        act = str(action or "START").upper().strip()
        channel = _channel_value(channel)
        if not serial:
            raise ServiceError("Camera sans numero de serie EZVIZ")
        if cmd not in PTZ_COMMANDS:
            raise ServiceError(f"Commande PTZ inconnue : {command}")
        if act not in PTZ_ACTIONS:
            raise ServiceError(f"Action PTZ inconnue : {action}")

        def work():
            self._get_client().ptz_control(cmd, serial, act, channel=channel)

        await asyncio.to_thread(work)
        return {"serial": serial, "channel": channel, "command": cmd,
                "action": act}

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
        serials = _unique_serials(cameras)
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

    async def record_start(self, serial: str, duration_s: object = 60,
                           channel: int = 1) -> dict:
        serial = normalize_serial(serial)
        channel = _channel_value(channel)
        if not serial:
            raise ServiceError("Camera sans numero de serie EZVIZ")
        rec_key = _camera_key(serial, channel)
        if rec_key in self._recorders:
            raise ServiceError("Enregistrement deja en cours pour cette camera")
        try:
            duration = float(duration_s)  # type: ignore[arg-type]
        except (TypeError, ValueError):
            duration = 60.0
        duration = max(5.0, min(duration, 3600.0))
        url = await asyncio.to_thread(self._proxy_url_sync, serial, channel)
        suffix = "" if channel == 1 else f"_ch{channel}"
        name = f"{serial}{suffix}_{time.strftime('%Y%m%d_%H%M%S')}.mkv"
        path = self._recordings_dir / name
        path.parent.mkdir(parents=True, exist_ok=True)
        stop = threading.Event()
        self._recorders[rec_key] = {
            "stop": stop, "path": path, "started": time.time(),
            "serial": serial, "channel": channel,
        }
        threading.Thread(
            target=self._record_loop,
            args=(rec_key, serial, url, path, stop, duration),
            name=f"ezviz-rec-{rec_key}",
            daemon=True,
        ).start()
        log.info("Enregistrement %s -> %s (%.0f s max)", rec_key, name,
                 duration)
        return {"serial": serial, "channel": channel, "recording": True,
                "name": name, "duration": duration}

    async def record_stop(self, serial: str, channel: int = 1) -> dict:
        serial = normalize_serial(serial)
        channel = _channel_value(channel)
        rec_key = _camera_key(serial, channel)
        rec = self._recorders.get(rec_key)
        if rec is None:
            raise ServiceError("Aucun enregistrement en cours pour cette camera")
        rec["stop"].set()
        return {"serial": serial, "channel": channel, "recording": False,
                "stopping": True}

    def _record_loop(self, rec_key: str, serial: str, url: str, path: Path,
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
            self._recorders.pop(rec_key, None)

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
        seen: set[str] = set()
        for cam in self._last_cameras:
            serial = str(cam.get("serial") or "")
            if not serial or serial in seen:
                continue
            seen.add(serial)
            event_cam = dict(cam)
            event_cam["name"] = str(cam.get("base_name") or cam.get("name") or "")
            try:
                resp = client.get_alarminfo(serial, limit=EVENTS_LIMIT)
            except Exception as exc:
                log.debug("Alarmes %s indisponibles : %s", serial, exc)
                continue
            events.extend(self._parse_alarms(event_cam, resp))
        events.sort(key=lambda e: e.get("ts") or 0, reverse=True)
        return events[:20]

    async def _fetch_events(self) -> list[dict]:
        if not self._last_cameras:
            await self.list_cameras()
        try:
            events = await asyncio.to_thread(self._events_sync)
        except ServiceError:
            return []
        except Exception as exc:
            log.warning("Evenements EZVIZ : %s", exc)
            return []
        self._events_cache = (time.monotonic(), events)
        return events

    def _refresh_events_background(self) -> None:
        """Relit les evenements sans bloquer l'affichage de l'etat."""
        if self._events_task is not None and not self._events_task.done():
            return
        try:
            loop = asyncio.get_running_loop()
        except RuntimeError:
            return
        self._events_task = loop.create_task(self._fetch_events())

    async def get_events(self, force: bool = False) -> list[dict]:
        if not self.configured:
            return []
        now = time.monotonic()
        if not force and self._events_cache and now - self._events_cache[0] < EVENTS_TTL_S:
            return self._events_cache[1]
        if not force and self._events_cache:
            self._refresh_events_background()
            return self._events_cache[1]
        return await self._fetch_events()

    # ── Etat complet pour la GUI ────────────────────

    async def get_state(self) -> dict:
        cameras, error = await self.list_cameras()
        if self.configured and not error:
            if self._events_cache:
                events = self._events_cache[1]
                if time.monotonic() - self._events_cache[0] >= EVENTS_TTL_S:
                    self._refresh_events_background()
            else:
                events = []
                self._refresh_events_background()
        else:
            events = []
        return {
            "configured": self.configured,
            "error": error,
            "surveillance": {
                "armed": self._armed,
                "updated_at": self._surv_updated,
                "cameras": len(_unique_serials(cameras)),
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
            "cameras_count": len(_unique_serials(self._last_cameras)),
            "surveillance_armed": self._armed,
        }

    @staticmethod
    def _homegraph_cameras(cameras: list[dict]) -> list[dict]:
        """Une entree par camera physique pour HomeGraph (sans doublon)."""
        result: list[dict] = []
        seen: set[str] = set()
        for cam in cameras:
            serial = str(cam.get("serial") or "")
            if serial:
                if serial in seen:
                    continue
                seen.add(serial)
            entry = dict(cam)
            if serial:
                entry["id"] = f"ezviz:{serial}"
                entry["id_origin"] = f"ezviz:{serial}"
                entry["channel"] = 1
                entry["name"] = str(cam.get("base_name")
                                     or cam.get("name") or serial)
                entry["display_name"] = entry["name"]
                entry["lens"] = ""
            result.append(entry)
        return result

    async def dispatch(self, action: str, params: dict | None = None) -> dict:
        """Traite une action WS et renvoie {ok, data|error}."""
        params = params if isinstance(params, dict) else {}
        channel = _channel_value(params.get("channel"))
        try:
            if action == "ping":
                data: object = {"pong": True}
            elif action == "capabilities":
                data = self.capabilities()
            elif action == "metadata":
                data = self.metadata()
            elif action == "list_cameras":
                cameras, error = await self.list_cameras()
                data = {"devices": [dict(c) for c in cameras], "error": error}
            elif action == "list_devices":
                cameras, error = await self.list_cameras()
                data = {"devices": self._homegraph_cameras(cameras),
                        "error": error}
            elif action == "state":
                data = await self.get_state()
            elif action == "get_snapshot":
                data = await self.get_snapshot(_serial_param(params), channel)
            elif action == "get_stream_url":
                data = await self.get_stream_url(_serial_param(params),
                                                 params.get("quality", 2), channel)
            elif action == "ptz":
                data = await self.ptz(_serial_param(params), params.get("command", ""),
                                      params.get("action", "START"), channel)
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
                                               params.get("duration", 60), channel)
            elif action == "record_stop":
                data = await self.record_stop(_serial_param(params), channel)
            elif action == "list_recordings":
                data = {"recordings": self.list_recordings()}
            elif action == "delete_recording":
                data = self.delete_recording(str(params.get("name", "")))
            elif action == "get_events":
                data = {"events": await self.get_events(force=True)}
            elif action == "apply_command":
                command = str(params.get("command") or "")
                if command == "snapshot":
                    data = await self.get_snapshot(_serial_param(params), channel)
                elif command == "stream":
                    data = await self.get_stream_url(_serial_param(params),
                                                     2, channel)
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
    send_lock = asyncio.Lock()
    tasks: set[asyncio.Task] = set()

    async def send(payload: dict) -> None:
        async with send_lock:
            await ws.send(json.dumps(payload))

    async def run(action: str, params: dict, req_id: object) -> None:
        reply = await svc.dispatch(action, params)
        if req_id is not None:
            reply["id"] = req_id
        try:
            await send(reply)
        except websockets.exceptions.ConnectionClosed:
            pass

    await send({"type": "ready", "service": "camera", "version": "v3"})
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
                await send({"type": "pong", "ok": True, "data": {"pong": True}})
                continue
            req_id = msg.get("id")
            if req_id is None:
                # Clients sans identifiant (HomeGraph) : ordre garanti.
                reply = await svc.dispatch(action, params)
                await send(reply)
                continue
            # Client GUI : actions concurrentes (un flux long ne bloque plus
            # les commandes PTZ ou les rafraichissements).
            task = asyncio.create_task(run(action, params, req_id))
            tasks.add(task)
            task.add_done_callback(tasks.discard)
    except websockets.exceptions.ConnectionClosed:
        pass
    except Exception as e:
        log.error("Handler error: %s", e)
    finally:
        for task in list(tasks):
            task.cancel()
        tasks.clear()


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
