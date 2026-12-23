#!/usr/bin/env python3
"""
EXO Domotique v2 — EchoService (WebSocket) — Port 8789

Connecteur pour enceintes Amazon Echo (Alexa).
v2: capabilities, metadata.
Pilotage réel via Home Assistant (intégration Alexa Media) : volume, muet et TTS.
"""

from __future__ import annotations

import asyncio
import json
import logging
import math
import os
import re
import sys
import time
from pathlib import Path

import websockets

from shared.singleton_guard import ensure_single_instance
from shared.base_service import init_v9

log = logging.getLogger("echo_service")
logging.basicConfig(level=logging.INFO,
                    format="%(asctime)s [%(name)s] %(levelname)s  %(message)s")

PORT = 8789
PROJECT_ROOT = Path(__file__).resolve().parent.parent.parent

# Echo discovery config
ECHO_DEVICES_FILE = os.getenv(
    "EXO_ECHO_DEVICES",
    str(PROJECT_ROOT / "config" / "echo_devices.json"),
)

TTS_SERVICE = "notify/alexa_media"


class EchoService:
    """Connecteur enceintes Amazon Echo / Alexa via Home Assistant (Alexa Media)."""

    def __init__(self) -> None:
        self._devices: dict[str, dict] = {}
        self._entity_ids: dict[str, str] = {}
        self._ha_url = (
            os.getenv("EXO_HA_URL") or os.getenv("HA_URL") or ""
        ).rstrip("/")
        self._ha_token = os.getenv("EXO_HA_TOKEN") or os.getenv("HA_TOKEN") or ""
        self._load_config()

    @property
    def has_ha(self) -> bool:
        return bool(self._ha_url and self._ha_token)

    @property
    def configured(self) -> bool:
        return self.has_ha

    @property
    def backend(self) -> str:
        return "home_assistant" if self.has_ha else "stub"

    def _load_config(self) -> None:
        """Load discovered Echo devices from config file."""
        cfg = Path(ECHO_DEVICES_FILE)
        if not cfg.exists():
            return
        try:
            data = json.loads(cfg.read_text(encoding="utf-8"))
            for item in data if isinstance(data, list) else data.get("devices", []):
                did = item.get("id", item.get("serial", ""))
                if not did:
                    continue
                entity_id = str(item.get("entity_id", "")).strip()
                if entity_id:
                    self._entity_ids[did] = entity_id
                self._devices[did] = {
                    "id_origin": f"echo:{did}",
                    "source": "echo",
                    "type": "speaker",
                    "name": item.get("name", "Echo"),
                    "capabilities": ["volume", "mute", "tts"],
                    "state": {
                        "on": True,
                        "volume": item.get("volume", 50),
                        "mute": False,
                    },
                    "ip": item.get("ip", ""),
                    "online": True,
                }
            log.info("Loaded %d Echo devices from config", len(self._devices))
        except Exception as e:
            log.warning("Failed to load echo config: %s", e)

    async def _ha_request(self, method: str, endpoint: str,
                          data: dict | None = None):
        if not self.has_ha:
            return None
        try:
            import aiohttp
            url = f"{self._ha_url}/api/{endpoint}"
            headers = {
                "Authorization": f"Bearer {self._ha_token}",
                "Content-Type": "application/json",
            }
            async with aiohttp.ClientSession() as session:
                async with session.request(
                    method, url, headers=headers, json=data,
                    timeout=aiohttp.ClientTimeout(total=10),
                ) as resp:
                    if resp.status == 200:
                        return await resp.json()
                    log.warning("HA %s %s -> HTTP %d", method, endpoint, resp.status)
                    return None
        except Exception as e:
            log.error("Home Assistant error: %s", e)
            return None

    async def _ha_states(self) -> dict | None:
        data = await self._ha_request("GET", "states")
        if not isinstance(data, list):
            return None
        return {
            item.get("entity_id"): item
            for item in data
            if isinstance(item, dict) and item.get("entity_id")
        }

    @staticmethod
    def _slug(name: str) -> str:
        return re.sub(r"[^a-z0-9]+", "_", name.lower()).strip("_")

    def _entity_id_for(self, did: str, states: dict) -> str | None:
        dev = self._devices.get(did)
        if not dev:
            return None
        known = self._entity_ids.get(did, "")
        if known and known in states:
            return known
        name = str(dev.get("name", "")).strip().casefold()
        for eid, raw in states.items():
            if not eid.startswith("media_player."):
                continue
            attrs = raw.get("attributes") or {}
            if str(attrs.get("friendly_name") or "").strip().casefold() == name and name:
                return eid
        guessed = "media_player." + self._slug(str(dev.get("name", "")))
        return guessed if guessed in states else None

    @staticmethod
    def _ha_state_to_exo(raw_state: dict) -> tuple[dict, bool]:
        state_name = str(raw_state.get("state") or "unavailable")
        attrs = raw_state.get("attributes") or {}
        state: dict = {
            "on": state_name not in ("off", "unavailable", "unknown", "standby")
        }
        raw_volume = attrs.get("volume_level")
        if raw_volume is not None:
            try:
                volume = float(raw_volume)
            except (TypeError, ValueError):
                volume = None
            if volume is not None and math.isfinite(volume):
                state["volume"] = round(max(0.0, min(1.0, volume)) * 100)
        if attrs.get("is_volume_muted") is not None:
            state["mute"] = bool(attrs["is_volume_muted"])
        online = state_name not in ("unavailable", "unknown")
        return state, online

    async def _ha_resolve(self, did: str) -> tuple[str | None, str | None]:
        """Retourne (entity_id, erreur) pour un appareil."""
        if not self.has_ha:
            return None, "Home Assistant non configuré"
        states = await self._ha_states()
        if states is None:
            return None, "Home Assistant injoignable"
        entity_id = self._entity_id_for(did, states)
        if not entity_id:
            return None, "Appareil introuvable dans Home Assistant"
        state_name = str(states[entity_id].get("state") or "unavailable")
        if state_name in ("unavailable", "unknown"):
            return None, "Appareil injoignable"
        self._entity_ids[did] = entity_id
        return entity_id, None

    def _current_devices(self) -> list[dict]:
        return list(self._devices.values())

    async def list_devices(self) -> list[dict]:
        """List Echo devices, with live state from Home Assistant."""
        if not self.has_ha:
            return self._current_devices()
        states = await self._ha_states()
        if states is None:
            return self._current_devices()
        for did, dev in self._devices.items():
            entity_id = self._entity_id_for(did, states)
            raw = states.get(entity_id) if entity_id else None
            if raw is None:
                dev["online"] = False
                continue
            state, online = self._ha_state_to_exo(raw)
            dev["state"] = state
            dev["online"] = online
            self._entity_ids[did] = entity_id
        return self._current_devices()

    async def get_state(self, device_id: str) -> dict | None:
        """Get Echo device state."""
        did = device_id.replace("echo:", "")
        dev = self._devices.get(did)
        if not dev:
            return None
        if self.has_ha:
            states = await self._ha_states()
            if states is not None:
                entity_id = self._entity_id_for(did, states)
                raw = states.get(entity_id) if entity_id else None
                if raw is not None:
                    state, online = self._ha_state_to_exo(raw)
                    dev["state"] = state
                    dev["online"] = online
                    self._entity_ids[did] = entity_id
                    return {"id_origin": f"echo:{did}", "state": state}
        return {"id_origin": f"echo:{did}", "state": dev.get("state", {})}

    async def send_tts(self, device_id: str, text: str,
                       lang: str = "fr-FR") -> dict:
        """Send TTS announcement to an Echo device via Alexa Media."""
        did = device_id.replace("echo:", "")
        dev = self._devices.get(did)
        if not dev:
            return {"ok": False, "error": "Appareil introuvable"}
        if not str(text or "").strip():
            return {"ok": False, "error": "Texte vide"}
        entity_id, error = await self._ha_resolve(did)
        if error:
            return {"ok": False, "error": error}
        payload = {
            "message": text,
            "target": [entity_id],
            "data": {"type": "tts"},
        }
        if await self._ha_request("POST", TTS_SERVICE, payload) is None:
            return {"ok": False, "error": "Commande échouée"}
        return {"ok": True, "spoken": text}

    async def set_volume(self, device_id: str, volume) -> dict:
        """Set volume on Echo device."""
        return await self.set_state(device_id, {"volume": volume})

    async def set_state(self, device_id: str, payload: dict) -> dict:
        """Generic state update."""
        did = device_id.replace("echo:", "")
        dev = self._devices.get(did)
        if not dev:
            return {"ok": False, "error": "Appareil introuvable"}
        volume = None
        if "volume" in payload:
            raw_volume = payload["volume"]
            try:
                volume = float(raw_volume)
            except (TypeError, ValueError):
                return {"ok": False, "error": "Volume invalide"}
            if isinstance(raw_volume, bool) or not math.isfinite(volume):
                return {"ok": False, "error": "Volume invalide"}
        if "volume" not in payload and "mute" not in payload:
            return {"ok": False, "error": "Aucune commande valide"}
        entity_id, error = await self._ha_resolve(did)
        if error:
            return {"ok": False, "error": error}

        calls: list[tuple[str, dict]] = []
        if volume is not None:
            calls.append((
                "media_player/volume_set",
                {
                    "entity_id": entity_id,
                    "volume_level": max(0.0, min(100.0, volume)) / 100.0,
                },
            ))
        if "mute" in payload:
            calls.append((
                "media_player/volume_mute",
                {"entity_id": entity_id, "is_volume_muted": bool(payload["mute"])},
            ))
        for service, data in calls:
            if await self._ha_request("POST", f"services/{service}", data) is None:
                return {"ok": False, "error": "Commande échouée"}

        if volume is not None:
            dev["state"]["volume"] = round(max(0.0, min(100.0, volume)))
        if "mute" in payload:
            dev["state"]["mute"] = bool(payload["mute"])
        dev["online"] = True
        return {"ok": True, "state": dev["state"]}

    async def apply_command(self, device_id: str, command: str,
                             **params) -> dict:
        if command == "tts":
            return await self.send_tts(device_id, params.get("text", ""),
                                       params.get("lang", "fr-FR"))
        elif command == "set_volume":
            return await self.set_volume(device_id, params.get("value", 50))
        elif command == "mute":
            return await self.set_state(device_id, {"mute": True})
        elif command == "unmute":
            return await self.set_state(device_id, {"mute": False})
        return {"ok": False, "error": f"Unknown command: {command}"}

    def capabilities(self) -> list[str]:
        return ["list_devices", "get_state", "set_state", "send_tts",
                "set_volume", "apply_command", "capabilities", "metadata"]

    def metadata(self) -> dict:
        return {
            "name": "echo",
            "version": "v2",
            "backend": self.backend,
            "configured": self.configured,
            "devices_count": len(self._devices),
        }


async def handle_client(ws, svc: EchoService) -> None:
    await ws.send(json.dumps({
        "type": "ready", "service": "echo", "version": "v2"
    }))
    try:
        async for raw in ws:
            if not isinstance(raw, str):
                continue
            msg = json.loads(raw)
            action = msg.get("action", msg.get("type", ""))
            params = msg.get("params", {})

            if action == "ping":
                await ws.send(json.dumps({"type": "pong"}))
                continue

            if action == "list_devices":
                devices = await svc.list_devices()
                await ws.send(json.dumps({"ok": True, "data": {"devices": devices}}))

            elif action == "get_state":
                state = await svc.get_state(params.get("device_id", ""))
                if state:
                    await ws.send(json.dumps({"ok": True, "data": state}))
                else:
                    await ws.send(json.dumps({"ok": False, "error": "Introuvable"}))

            elif action == "set_state":
                result = await svc.set_state(
                    params.get("device_id", ""),
                    params.get("payload", {}),
                )
                await ws.send(json.dumps(result))

            elif action == "send_tts":
                result = await svc.send_tts(
                    params.get("device_id", ""),
                    params.get("text", ""),
                    params.get("lang", "fr-FR"),
                )
                await ws.send(json.dumps(result))

            elif action == "apply_command":
                result = await svc.apply_command(
                    params.get("device_id", ""),
                    params.get("command", ""),
                    **params.get("params", {}),
                )
                await ws.send(json.dumps(result))

            elif action == "capabilities":
                await ws.send(json.dumps({"ok": True, "data": svc.capabilities()}))

            elif action == "metadata":
                await ws.send(json.dumps({"ok": True, "data": svc.metadata()}))

            else:
                await ws.send(json.dumps({"ok": False, "error": f"Unknown: {action}"}))

    except websockets.exceptions.ConnectionClosed:
        pass
    except Exception as e:
        log.error("Handler error: %s", e)


def _load_local_env() -> None:
    """Load missing HA variables from project .env."""
    env_path = PROJECT_ROOT / ".env"
    if not env_path.exists():
        return
    allowed = {"HA_URL", "HA_TOKEN", "EXO_HA_URL", "EXO_HA_TOKEN"}
    try:
        for line in env_path.read_text(encoding="utf-8", errors="replace").splitlines():
            item = line.strip()
            if not item or item.startswith("#") or "=" not in item:
                continue
            key, value = item.split("=", 1)
            key = key.strip()
            if key not in allowed or key in os.environ:
                continue
            value = value.strip().strip('"').strip("'")
            if value:
                os.environ[key] = value
    except Exception as e:
        log.warning("Failed to read .env: %s", e)


async def main() -> None:
    import argparse
    _load_local_env()
    parser = argparse.ArgumentParser(description="EXO Echo Service")
    parser.add_argument("--host", default="localhost")
    parser.add_argument("--port", type=int, default=PORT)
    args = parser.parse_args()

    ensure_single_instance(args.port, "echo_service")
    _v9 = init_v9("echo_service", args.port)

    svc = EchoService()
    log.info("Echo devices loaded: %d", len(svc._devices))
    log.info("Home Assistant configured: %s", svc.has_ha)

    server = await websockets.serve(
        lambda ws: handle_client(ws, svc),
        args.host, args.port,
        ping_interval=None, ping_timeout=None,
    )
    log.info("EchoService on ws://%s:%d", args.host, args.port)
    await asyncio.Future()


if __name__ == "__main__":
    asyncio.run(main())
