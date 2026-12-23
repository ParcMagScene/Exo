#!/usr/bin/env python3
"""
EXO Domotique v2 — SamsungService (WebSocket) — Port 8787

Connecteur pour appareils Samsung (TV, soundbar).
Utilise l'API locale Samsung SmartThings ou Wake-on-LAN.
v2: capabilities, metadata, events.
"""

from __future__ import annotations

import asyncio
import json
import logging
import math
import os
from pathlib import Path

import websockets

from shared.singleton_guard import ensure_single_instance
from shared.base_service import init_v9

log = logging.getLogger("samsung_service")
logging.basicConfig(level=logging.INFO,
                    format="%(asctime)s [%(name)s] %(levelname)s  %(message)s")

PORT = 8787

# Samsung SmartThings / Home Assistant config
ST_API = "https://api.smartthings.com/v1"
PROJECT_ROOT = Path(__file__).resolve().parent.parent.parent
SAMSUNG_DEVICES_FILE = Path(os.getenv(
    "EXO_SAMSUNG_DEVICES",
    str(PROJECT_ROOT / "config" / "samsung_devices.json"),
))


class SamsungService:
    """Connecteur appareils Samsung (TV, soundbar, etc.)."""

    def __init__(self) -> None:
        self._token = os.getenv("EXO_SMARTTHINGS_TOKEN", "")
        self._ha_url = (
            os.getenv("EXO_HA_URL") or os.getenv("HA_URL") or ""
        ).rstrip("/")
        self._ha_token = os.getenv("EXO_HA_TOKEN") or os.getenv("HA_TOKEN") or ""
        self._devices: dict[str, dict] = {}
        self._entity_map: dict[str, dict] = {}
        self._load_ha_devices_config()

    def _load_ha_devices_config(self) -> None:
        if not SAMSUNG_DEVICES_FILE.exists():
            return
        try:
            data = json.loads(SAMSUNG_DEVICES_FILE.read_text(encoding="utf-8"))
            items = data.get("devices", []) if isinstance(data, dict) else []
            for item in items:
                entity_id = str(item.get("entity_id", "")).strip()
                if not entity_id.startswith("media_player."):
                    continue
                did = entity_id.split(".", 1)[1].strip()
                if not did:
                    continue
                self._entity_map[did] = {
                    "entity_id": entity_id,
                    "name": str(item.get("name") or "Samsung"),
                    "type": str(item.get("type") or "tv"),
                }
        except Exception as e:
            log.warning("Failed to load Samsung devices config: %s", e)

    @property
    def configured(self) -> bool:
        return bool(self._token or self.has_ha)

    @property
    def has_ha(self) -> bool:
        return bool(self._ha_url and self._ha_token)

    @property
    def backend(self) -> str:
        if self._token:
            return "smartthings"
        if self.has_ha:
            return "home_assistant"
        return "stub"

    async def _st_get(self, endpoint: str) -> dict | None:
        if not self._token:
            return None
        try:
            import aiohttp
            url = f"{ST_API}/{endpoint}"
            headers = {"Authorization": f"Bearer {self._token}"}
            async with aiohttp.ClientSession() as session:
                async with session.get(url, headers=headers,
                                       timeout=aiohttp.ClientTimeout(total=10)) as resp:
                    if resp.status == 200:
                        return await resp.json()
                    return None
        except Exception as e:
            log.error("SmartThings error: %s", e)
            return None

    async def _st_post(self, endpoint: str, data: dict) -> dict | None:
        if not self._token:
            return None
        try:
            import aiohttp
            url = f"{ST_API}/{endpoint}"
            headers = {
                "Authorization": f"Bearer {self._token}",
                "Content-Type": "application/json",
            }
            async with aiohttp.ClientSession() as session:
                async with session.post(url, headers=headers, json=data,
                                        timeout=aiohttp.ClientTimeout(total=10)) as resp:
                    if resp.status in (200, 201):
                        return await resp.json()
                    return None
        except Exception as e:
            log.error("SmartThings POST error: %s", e)
            return None

    async def _ha_request(self, method: str, endpoint: str, data: dict | None = None):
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

    async def _ha_get_entity(self, entity_id: str) -> dict | None:
        data = await self._ha_request("GET", f"states/{entity_id}")
        return data if isinstance(data, dict) else None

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
        if attrs.get("source"):
            state["source"] = attrs["source"]
        return state, state_name not in ("unavailable", "unknown")

    async def _ha_list_devices(self) -> list[dict]:
        states = await self._ha_request("GET", "states")
        if not isinstance(states, list):
            return list(self._devices.values())
        states_by_id = {
            item.get("entity_id"): item
            for item in states
            if isinstance(item, dict) and item.get("entity_id")
        }
        devices: dict[str, dict] = {}
        for did, cfg in self._entity_map.items():
            raw = states_by_id.get(cfg["entity_id"])
            if raw is None:
                continue
            state, online = self._ha_state_to_exo(raw)
            devices[did] = {
                "id_origin": f"samsung:{did}",
                "source": "samsung",
                "type": cfg["type"],
                "name": cfg["name"],
                "capabilities": ["on_off", "volume", "source", "mute"],
                "state": state,
                "online": online,
            }
        self._devices = devices
        return list(devices.values())

    async def _ha_set_state(self, did: str, payload: dict) -> dict:
        entity_id = self._entity_map[did]["entity_id"]
        volume = None
        if "volume" in payload:
            raw_volume = payload["volume"]
            try:
                volume = float(raw_volume)
            except (TypeError, ValueError):
                return {"ok": False, "error": "Volume invalide"}
            if isinstance(raw_volume, bool) or not math.isfinite(volume):
                return {"ok": False, "error": "Volume invalide"}
        if not any(key in payload for key in ("on", "volume", "mute", "source")):
            return {"ok": False, "error": "Aucune commande valide"}

        raw = await self._ha_get_entity(entity_id)
        if raw is None:
            return {"ok": False, "error": "Appareil injoignable"}
        state_name = str(raw.get("state") or "unavailable")
        if state_name in ("unavailable", "unknown"):
            return {"ok": False, "error": "Appareil injoignable"}
        try:
            features = int((raw.get("attributes") or {}).get("supported_features") or 0)
        except (TypeError, ValueError):
            features = 0

        calls: list[tuple[str, dict]] = []
        if "on" in payload:
            if payload["on"] and not features & 128:
                return {"ok": False, "error": "Allumage non supporté par l'appareil"}
            calls.append((
                f"media_player/turn_{'on' if payload['on'] else 'off'}",
                {"entity_id": entity_id},
            ))
        if state_name == "off" and any(key in payload for key in ("volume", "mute", "source")):
            return {"ok": False, "error": "Appareil éteint"}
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
        if "source" in payload:
            calls.append((
                "media_player/select_source",
                {"entity_id": entity_id, "source": payload["source"]},
            ))
        for service, data in calls:
            if await self._ha_request("POST", f"services/{service}", data) is None:
                return {"ok": False, "error": "Commande échouée"}
        return {"ok": True, "state": payload}

    async def list_devices(self) -> list[dict]:
        """List Samsung devices via SmartThings, else Home Assistant."""
        if self._token:
            data = await self._st_get("devices")
            if not data:
                return list(self._devices.values())
            return self._parse_st_devices(data)
        if self.has_ha:
            return await self._ha_list_devices()
        return list(self._devices.values())

    def _parse_st_devices(self, data: dict) -> list[dict]:
        devices = []
        for item in data.get("items", []):
            did = item.get("deviceId", "")
            label = item.get("label", item.get("name", "Samsung"))
            # Detect type
            categories = [c.get("name", "") for c in item.get("categories", [])]
            dtype = "unknown"
            caps = ["on_off"]
            if "Television" in categories or "TV" in categories:
                dtype = "tv"
                caps.extend(["volume", "source", "mute"])
            elif "Speaker" in categories or "Soundbar" in categories:
                dtype = "soundbar"
                caps.extend(["volume", "source", "mute"])

            dev = {
                "id_origin": f"samsung:{did}",
                "source": "samsung",
                "type": dtype,
                "name": label,
                "capabilities": caps,
                "state": {"on": True},
                "online": item.get("status", "") == "ONLINE",
            }
            devices.append(dev)
            self._devices[did] = dev
        return devices

    async def get_state(self, device_id: str) -> dict | None:
        """Get device status."""
        did = device_id.replace("samsung:", "")
        if self._token:
            data = await self._st_get(f"devices/{did}/status")
            return self._parse_st_state(did, data) if data else None
        if self.has_ha and did in self._entity_map:
            raw = await self._ha_get_entity(self._entity_map[did]["entity_id"])
            if raw is not None:
                state, _ = self._ha_state_to_exo(raw)
                return {"id_origin": f"samsung:{did}", "state": state}
        return None

    @staticmethod
    def _parse_st_state(did: str, data: dict) -> dict:
        # Parse components
        main_comp = data.get("components", {}).get("main", {})
        state = {"on": True}
        # Switch
        switch = main_comp.get("switch", {}).get("switch", {})
        if switch.get("value"):
            state["on"] = switch["value"] == "on"
        # Volume
        vol = main_comp.get("audioVolume", {}).get("volume", {})
        if vol.get("value") is not None:
            state["volume"] = vol["value"]
        # Mute
        mute = main_comp.get("audioMute", {}).get("mute", {})
        if mute.get("value"):
            state["mute"] = mute["value"] == "muted"
        # Input source
        src = main_comp.get("mediaInputSource", {}).get("inputSource", {})
        if src.get("value"):
            state["source"] = src["value"]

        return {"id_origin": f"samsung:{did}", "state": state}

    async def set_state(self, device_id: str, payload: dict) -> dict:
        """Send command to Samsung device."""
        did = device_id.replace("samsung:", "")
        if not self._token and self.has_ha:
            if did not in self._entity_map:
                return {"ok": False, "error": "Appareil introuvable"}
            return await self._ha_set_state(did, payload)

        commands = []
        if "on" in payload:
            commands.append({
                "component": "main",
                "capability": "switch",
                "command": "on" if payload["on"] else "off",
            })
        if "volume" in payload:
            commands.append({
                "component": "main",
                "capability": "audioVolume",
                "command": "setVolume",
                "arguments": [payload["volume"]],
            })
        if "mute" in payload:
            commands.append({
                "component": "main",
                "capability": "audioMute",
                "command": "mute" if payload["mute"] else "unmute",
            })
        if "source" in payload:
            commands.append({
                "component": "main",
                "capability": "mediaInputSource",
                "command": "setInputSource",
                "arguments": [payload["source"]],
            })

        if not commands:
            return {"ok": False, "error": "Aucune commande valide"}

        result = await self._st_post(f"devices/{did}/commands", {"commands": commands})
        if result is not None:
            return {"ok": True, "state": payload}
        return {"ok": False, "error": "Commande échouée"}

    async def apply_command(self, device_id: str, command: str,
                             **params) -> dict:
        cmd_map = {
            "turn_on": {"on": True},
            "turn_off": {"on": False},
            "set_volume": {"volume": params.get("value", 30)},
            "set_source": {"source": params.get("value", "HDMI1")},
            "mute": {"mute": True},
            "unmute": {"mute": False},
        }
        payload = cmd_map.get(command, params)
        return await self.set_state(device_id, payload)

    def capabilities(self) -> list[str]:
        return ["list_devices", "get_state", "set_state", "apply_command",
                "capabilities", "metadata"]

    def metadata(self) -> dict:
        return {
            "name": "samsung",
            "version": "v2",
            "backend": self.backend,
            "configured": self.configured,
            "devices_count": len(self._devices),
        }


async def handle_client(ws, svc: SamsungService) -> None:
    await ws.send(json.dumps({
        "type": "ready", "service": "samsung", "version": "v2"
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
    """Load missing HA / SmartThings variables from project .env."""
    env_path = PROJECT_ROOT / ".env"
    if not env_path.exists():
        return
    allowed = {
        "HA_URL", "HA_TOKEN", "EXO_HA_URL", "EXO_HA_TOKEN",
        "EXO_SMARTTHINGS_TOKEN",
    }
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


async def _preload_devices(svc: SamsungService) -> None:
    """Load devices in the background; never block server startup."""
    try:
        devices = await asyncio.wait_for(svc.list_devices(), timeout=15)
    except asyncio.TimeoutError:
        log.warning("Samsung devices preload timed out")
        return
    except asyncio.CancelledError:
        raise
    except Exception as e:
        log.warning("Samsung devices preload failed: %s", e)
        return
    log.info("Samsung backend: %s, devices loaded: %d", svc.backend, len(devices))


async def main() -> None:
    import argparse
    _load_local_env()
    parser = argparse.ArgumentParser(description="EXO Samsung Service")
    parser.add_argument("--host", default="localhost")
    parser.add_argument("--port", type=int, default=PORT)
    args = parser.parse_args()

    ensure_single_instance(args.port, "samsung_service")
    _v9 = init_v9("samsung_service", args.port)

    svc = SamsungService()
    log.info("SmartThings configured: %s", bool(svc._token))
    log.info("Home Assistant configured: %s", svc.has_ha)

    server = await websockets.serve(
        lambda ws: handle_client(ws, svc),
        args.host, args.port,
        ping_interval=None, ping_timeout=None,
    )
    log.info("SamsungService on ws://%s:%d", args.host, args.port)

    preload_task = asyncio.create_task(_preload_devices(svc))
    try:
        await asyncio.Future()
    finally:
        preload_task.cancel()
        try:
            await preload_task
        except asyncio.CancelledError:
            pass
        server.close()
        await server.wait_closed()


if __name__ == "__main__":
    asyncio.run(main())
