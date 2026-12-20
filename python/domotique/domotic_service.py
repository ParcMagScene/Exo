#!/usr/bin/env python3
"""
EXO Domotique v2 — DomoticService (WebSocket) — Port 8785

Connecteur générique pour équipements domotiques.
Se connecte à Home Assistant REST API si configuré, sinon expose une
interface stub pour les connecteurs directs (HUE, Tapo, IKEA, TP-Link).

v2: capabilities(), metadata(), timeouts, retry, métriques, traces.
"""

from __future__ import annotations

import asyncio
import json
import logging
import os
import sys
import time
from pathlib import Path

import aiohttp
import websockets

from domotique.ha_state import ha_state_from_entity
from domotique.models import find_mac, normalize_mac
from shared.singleton_guard import ensure_single_instance
from shared.base_service import init_v9

log = logging.getLogger("domotic_service")
logging.basicConfig(level=logging.INFO,
                    format="%(asctime)s [%(name)s] %(levelname)s  %(message)s")

PORT = 8785

# Home Assistant config (EXO_HA_* prioritaire, sinon HA_URL / HA_TOKEN)
HA_URL = os.getenv("EXO_HA_URL") or os.getenv("HA_URL", "")         # e.g. http://localhost:8123
HA_TOKEN = os.getenv("EXO_HA_TOKEN") or os.getenv("HA_TOKEN", "")      # Long-lived access token

# Duree de cache des registres HA (secondes).
REGISTRY_TTL = 60.0

# Confirmation d'une commande : relecture de l'etat reel dans HA.
# Duree max : COMMAND_CONFIRM_POLL * COMMAND_CONFIRM_ATTEMPTS (~6 s).
COMMAND_CONFIRM_POLL = 0.15
COMMAND_CONFIRM_DELAY = 1.0
COMMAND_CONFIRM_ATTEMPTS = 40


class DomoticService:
    """Couche d'abstraction domotique (Home Assistant ou direct)."""

    def __init__(self) -> None:
        self._ha_url = HA_URL.rstrip("/") if HA_URL else ""
        self._ha_token = HA_TOKEN
        self._cache: dict[str, dict] = {}  # entity_id → state dict
        self._areas: list[dict] = []
        self._session: aiohttp.ClientSession | None = None
        # Registres HA : entité → device → connexions (MAC/IP).
        self._entity_registry: dict[str, dict] = {}
        self._device_registry: dict[str, dict] = {}
        self._registries_at = 0.0

    async def _get_session(self) -> aiohttp.ClientSession:
        """Return persistent HTTP session, creating it on first use."""
        if self._session is None or self._session.closed:
            self._session = aiohttp.ClientSession()
        return self._session

    async def close(self) -> None:
        """Release HTTP session resources."""
        if self._session and not self._session.closed:
            await self._session.close()
            self._session = None

    @property
    def has_ha(self) -> bool:
        return bool(self._ha_url and self._ha_token)

    # ── Home Assistant REST API ─────────────────────

    async def _ha_get(self, endpoint: str) -> dict | list | None:
        if not self.has_ha:
            return None
        try:
            url = f"{self._ha_url}/api/{endpoint}"
            headers = {
                "Authorization": f"Bearer {self._ha_token}",
                "Content-Type": "application/json",
            }
            session = await self._get_session()
            async with session.get(url, headers=headers, timeout=aiohttp.ClientTimeout(total=10)) as resp:
                if resp.status == 200:
                    return await resp.json()
                log.warning("HA GET %s → %d", endpoint, resp.status)
                return None
        except Exception as e:
            log.error("HA request error: %s", e)
            return None

    async def _ha_post(self, endpoint: str, data: dict) -> dict | None:
        if not self.has_ha:
            return None
        try:
            url = f"{self._ha_url}/api/{endpoint}"
            headers = {
                "Authorization": f"Bearer {self._ha_token}",
                "Content-Type": "application/json",
            }
            session = await self._get_session()
            async with session.post(url, headers=headers, json=data,
                                    timeout=aiohttp.ClientTimeout(total=10)) as resp:
                if resp.status in (200, 201):
                    return await resp.json()
                log.warning("HA POST %s → %d", endpoint, resp.status)
                return None
        except Exception as e:
            log.error("HA POST error: %s", e)
            return None

    # ── Registres HA (MAC/IP des entités) ───────────

    async def _load_registries(self, force: bool = False) -> None:
        """Charge les registres HA (entités, devices) avec un cache."""
        if not self.has_ha:
            return
        now = time.monotonic()
        if not force and self._registries_at and now - self._registries_at < REGISTRY_TTL:
            return
        try:
            await asyncio.wait_for(self._fetch_registries(), timeout=10)
            self._registries_at = time.monotonic()
        except Exception as e:
            log.warning("HA registry load error: %s", e)

    async def _fetch_registries(self) -> None:
        base = self._ha_url.replace("https://", "wss://").replace("http://", "ws://")
        url = f"{base.rstrip('/')}/api/websocket"
        session = await self._get_session()
        async with session.ws_connect(url) as ws:
            await ws.receive_json()  # auth_required
            await ws.send_json({"type": "auth", "access_token": self._ha_token})
            auth = await ws.receive_json()
            if auth.get("type") != "auth_ok":
                log.warning("HA WS auth failed: %s", auth.get("type"))
                return
            entities = await self._ws_request(
                ws, 1, {"type": "config/entity_registry/list"})
            devices = await self._ws_request(
                ws, 2, {"type": "config/device_registry/list"})
            areas = await self._ws_request(
                ws, 3, {"type": "config/area_registry/list"})
        self._entity_registry = {
            e["entity_id"]: e for e in entities
            if isinstance(e, dict) and e.get("entity_id")
        }
        self._device_registry = {
            d["id"]: d for d in devices
            if isinstance(d, dict) and d.get("id")
        }
        self._areas = [
            {"id": a["area_id"], "name": (a.get("name") or "").strip()}
            for a in areas
            if isinstance(a, dict) and a.get("area_id")
        ]

    @staticmethod
    async def _ws_request(ws, req_id: int, payload: dict) -> list:
        """Envoie une commande WS HA et retourne le resultat liste."""
        await ws.send_json({"id": req_id, **payload})
        while True:
            msg = await ws.receive_json()
            if (isinstance(msg, dict) and msg.get("id") == req_id
                    and msg.get("type") == "result"):
                res = msg.get("result")
                return res if isinstance(res, list) else []

    def _ha_entity_network_ids(self, eid: str, entity: dict) -> tuple[str, str]:
        """Retourne (mac, ip) d'une entité HA depuis les registres."""
        attrs = (entity or {}).get("attributes", {}) or {}
        reg = self._entity_registry.get(eid, {})
        dev = self._device_registry.get(reg.get("device_id", ""), {})
        mac = ip = ""
        for conn in dev.get("connections", []) or []:
            if not isinstance(conn, (list, tuple)) or len(conn) < 2:
                continue
            kind, value = str(conn[0]).lower(), str(conn[1])
            if kind == "mac" and not mac:
                mac = normalize_mac(value)
            elif kind == "ip" and not ip:
                ip = value
        if not mac:
            for candidate in (reg.get("unique_id"), dev.get("identifiers"),
                              attrs.get("mac_address"), attrs.get("mac")):
                mac = find_mac(candidate)
                if mac:
                    break
        if not ip:
            ip = str(attrs.get("ip_address") or attrs.get("ip") or "")
        return mac, ip

    # ── Device mapping ──────────────────────────────

    def _ha_entity_area_id(self, eid: str) -> str:
        """Retourne l'area HA d'une entite (entite, sinon son device)."""
        reg = self._entity_registry.get(eid, {})
        dev = self._device_registry.get(reg.get("device_id", ""), {})
        return reg.get("area_id") or dev.get("area_id") or ""

    # Entites Tapo secondaires (reglages de la prise) et capteurs des
    # appareils Tapo : masques de la liste des appareils.
    TAPO_HIDDEN_SUFFIXES = ("_led", "_auto_off_enabled", "_auto_update_enabled")
    # Capteurs systeme Home Assistant (integrations sun, backup) : ils ne
    # correspondent a aucun equipement reel et sont masques de la page Appareils.
    # Entites de reglage ou de diagnostic HA : pas des equipements.
    HIDDEN_ENTITY_CATEGORIES = ("config", "diagnostic")
    # Doublon media connu : entite Cast hors ligne quand une autre integration
    # expose deja un media_player du meme type (TV, barre de son).
    DUPLICATE_MEDIA_PLATFORM = "cast"
    # Ordre de choix quand un appareil HA expose plusieurs entites.
    DOMAIN_PRIORITY = {
        "light": 0, "cover": 1, "climate": 2, "media_player": 3,
        "camera": 4, "switch": 5, "sensor": 6,
    }
    SYSTEM_SENSOR_PLATFORMS = ("sun", "backup")
    # Repli si le registre HA n'est pas charge : identifiants par defaut exacts.
    SYSTEM_SENSOR_IDS = (
        "sensor.backup_backup_manager_state",
        "sensor.backup_last_attempted_automatic_backup",
        "sensor.backup_last_successful_automatic_backup",
        "sensor.backup_next_scheduled_automatic_backup",
        "sensor.sun_next_dawn",
        "sensor.sun_next_dusk",
        "sensor.sun_next_midnight",
        "sensor.sun_next_noon",
        "sensor.sun_next_rising",
        "sensor.sun_next_setting",
    )

    def _ha_entity_vendor(self, eid: str) -> str:
        """Fabricant d'une entite HA depuis le registre des appareils."""
        reg = self._entity_registry.get(eid, {})
        dev = self._device_registry.get(reg.get("device_id", ""), {})
        vendor = str(dev.get("manufacturer") or "").strip()
        # HA renseigne "Unknown manufacturer" pour certains appareils.
        if not vendor or "unknown" in vendor.lower():
            return ""
        return vendor

    def _ha_entity_integration(self, eid: str) -> str:
        """Integration Home Assistant d'une entite (hue, overkiz, ...)."""
        reg = self._entity_registry.get(eid, {})
        return str(reg.get("platform") or "").strip().lower()

    def _ha_entity_is_tapo(self, eid: str) -> bool:
        """Vrai si l'entite HA appartient a un appareil TP-Link/Tapo."""
        reg = self._entity_registry.get(eid, {})
        if reg.get("platform") == "tplink":
            return True
        return "tp-link" in self._ha_entity_vendor(eid).lower()

    def _ha_entity_is_system_sensor(self, eid: str) -> bool:
        """Vrai si l'entite est un capteur systeme HA (Sun, Backup)."""
        if not eid.startswith("sensor."):
            return False
        platform = str(self._entity_registry.get(eid, {}).get("platform") or "")
        if platform.lower() in self.SYSTEM_SENSOR_PLATFORMS:
            return True
        return eid in self.SYSTEM_SENSOR_IDS

    def _ha_entity_category(self, eid: str) -> str:
        """Categorie HA d'une entite (config, diagnostic, vide)."""
        reg = self._entity_registry.get(eid, {})
        return str(reg.get("entity_category") or "").lower()

    def _ha_entity_device_id(self, eid: str) -> str:
        """Identifiant de l'appareil HA qui porte l'entite."""
        reg = self._entity_registry.get(eid, {})
        return str(reg.get("device_id") or "")

    def _ha_media_player_duplicates(self, selected: list[tuple[str, dict, dict]]) -> set[str]:
        """Entites media_player Cast hors ligne en double d'une autre integration."""
        media = []
        for eid, entity, dev in selected:
            if not eid.startswith("media_player."):
                continue
            reg = self._entity_registry.get(eid, {})
            platform = str(reg.get("platform") or "").lower()
            media.append((eid, entity, dev, platform))
        drop: set[str] = set()
        for eid, entity, dev, platform in media:
            if platform != self.DUPLICATE_MEDIA_PLATFORM:
                continue
            if str(entity.get("state") or "").lower() != "unavailable":
                continue
            has_other = any(
                other_eid != eid and other_dev.get("type") == dev.get("type")
                and other_platform and other_platform != platform
                for other_eid, _, other_dev, other_platform in media
            )
            if has_other:
                drop.add(eid)
        return drop

    def _ha_entity_hidden(self, eid: str) -> bool:
        """Masque les capteurs systeme, les reglages et diagnostics HA, les
        entites Tapo secondaires et les capteurs d'appareils Tapo."""
        if self._ha_entity_category(eid) in self.HIDDEN_ENTITY_CATEGORIES:
            return True
        if self._ha_entity_is_system_sensor(eid):
            return True
        if not (eid.startswith("sensor.") or eid.endswith(self.TAPO_HIDDEN_SUFFIXES)):
            return False
        return self._ha_entity_is_tapo(eid)

    def _ha_entity_to_device(self, entity: dict) -> dict:
        """Convert HA entity to EXO device format."""
        eid = entity.get("entity_id", "")
        attrs = entity.get("attributes", {})
        mac, ip = self._ha_entity_network_ids(eid, entity)

        # Determine source from entity domain
        source = "other"
        if "hue" in eid or "hue" in attrs.get("friendly_name", "").lower():
            source = "hue"
        elif "tapo" in eid:
            source = "tapo"
        elif "ikea" in eid or "tradfri" in eid:
            source = "ikea"

        # Determine type
        domain = eid.split(".")[0] if "." in eid else ""
        type_map = {
            "light": "light",
            "switch": "plug",
            "camera": "camera",
            "media_player": "speaker",
            "climate": "heater",
            "sensor": "sensor",
            "cover": "shutter",
        }
        dtype = type_map.get(domain, "unknown")
        if domain == "switch":
            # Interrupteurs Hue (automatisations, capteurs), pas des prises.
            if "automation" in eid:
                dtype = "automation"
            elif eid.endswith("_enabled"):
                dtype = "switch"
        elif domain == "media_player":
            label = f"{eid} {attrs.get('friendly_name', '')}".lower()
            if "soundbar" in label or "barre de son" in label:
                dtype = "soundbar"
            elif any(k in label for k in ("tele", "télé", "tv")):
                dtype = "tv"

        # Capabilities
        caps: list[str] = []
        if domain in ("light", "switch", "cover", "media_player", "climate"):
            caps.append("on_off")
        if domain == "light":
            if attrs.get("supported_color_modes"):
                modes = attrs["supported_color_modes"]
                if "brightness" in modes or "color_temp" in modes or "xy" in modes or "hs" in modes:
                    caps.append("brightness")
                if "xy" in modes or "hs" in modes or "rgb" in modes:
                    caps.append("color")
                if "color_temp" in modes:
                    caps.append("temp")
        elif domain == "cover":
            if ((attrs.get("supported_features", 0) or 0) & 4) or "current_position" in attrs:
                caps.append("position")
        elif domain == "media_player":
            caps.extend(["volume", "source", "mute"])
        elif domain == "climate":
            caps.extend(["temp", "mode"])
        elif domain == "camera":
            caps.extend(["snapshot", "stream"])

        # State dict (conversion partagee avec HomeGraph).
        dev_state, online = ha_state_from_entity(eid, entity)

        return {
            "id_origin": f"ha:{eid}",
            "source": source,
            "type": dtype,
            "name": attrs.get("friendly_name", eid),
            "room_id": self._ha_entity_area_id(eid),
            "capabilities": caps,
            "state": dev_state,
            "online": online,
            "mac": mac,
            "ip": ip,
            "vendor": self._ha_entity_vendor(eid),
            "integration": self._ha_entity_integration(eid),
        }

    # ── Public API ──────────────────────────────────

    async def list_devices(self) -> list[dict]:
        """List all devices from HA or cache."""
        if self.has_ha:
            await self._load_registries()
            states = await self._ha_get("states")
            if states:
                # Une seule carte par appareil HA.
                chosen: dict[str, tuple[tuple[int, str], str, dict, dict]] = {}
                selected: list[tuple[str, dict, dict]] = []
                for entity in states:
                    eid = entity.get("entity_id", "")
                    domain = eid.split(".")[0]
                    if domain not in ("light", "switch", "camera", "media_player",
                                      "climate", "sensor", "cover"):
                        continue
                    if self._ha_entity_hidden(eid):
                        continue
                    dev = self._ha_entity_to_device(entity)
                    did = self._ha_entity_device_id(eid)
                    if not did:
                        selected.append((eid, entity, dev))
                        continue
                    rank = (self.DOMAIN_PRIORITY.get(domain, 9), eid)
                    prev = chosen.get(did)
                    if prev is None or rank < prev[0]:
                        chosen[did] = (rank, eid, entity, dev)
                for _, eid, entity, dev in chosen.values():
                    selected.append((eid, entity, dev))
                # Doublons medias : Cast hors ligne + autre integration du
                # meme type (TV, barre de son).
                dropped = self._ha_media_player_duplicates(selected)
                result = []
                for eid, entity, dev in selected:
                    if eid in dropped:
                        continue
                    self._cache[eid] = entity
                    result.append(dev)
                return result
        return list(self._cache.values())

    async def get_state(self, device_id: str) -> dict | None:
        """Get state of a specific device."""
        if self.has_ha:
            await self._load_registries()
            # device_id is ha:light.xxx → extract entity_id
            eid = device_id.replace("ha:", "") if device_id.startswith("ha:") else device_id
            entity = await self._ha_get(f"states/{eid}")
            if entity:
                return self._ha_entity_to_device(entity)
        return None

    @staticmethod
    def _ha_relevant_state(entity: dict) -> dict:
        """Partie de l'etat HA utile pour comparer avant/apres commande."""
        attrs = entity.get("attributes") or {}
        return {
            "state": str(entity.get("state") or ""),
            "brightness": attrs.get("brightness"),
            "color_temp": attrs.get("color_temp"),
            "rgb_color": attrs.get("rgb_color"),
            "volume_level": attrs.get("volume_level"),
            "temperature": attrs.get("temperature"),
            "source": attrs.get("source"),
            "current_position": attrs.get("current_position"),
        }

    @staticmethod
    def _ha_command_ok(domain: str, payload: dict,
                       before: dict | None, after: dict) -> bool:
        """Verifie que l'etat reel dans HA correspond a la commande envoyee."""
        st = str(after.get("state") or "")
        attrs = after.get("attributes") or {}
        before_attrs = (before or {}).get("attributes") or {}
        if domain == "cover":
            if "position" in payload:
                try:
                    target = int(payload["position"])
                except (TypeError, ValueError):
                    return True
                cur = attrs.get("current_position")
                if cur == target:
                    return True
                # Volet encore en mouvement, apres avoir quitte sa position.
                return (st in ("opening", "closing")
                        and before_attrs.get("current_position") != cur)
            command = str(payload.get("command", ""))
            if command in ("open", "open_cover") or payload.get("on") is True:
                return st in ("open", "opening")
            if command in ("close", "close_cover") or payload.get("on") is False:
                return st in ("closed", "closing")
            return True  # stop / toggle : pas d'etat cible verifiable
        if "on" in payload:
            if st in ("unavailable", "unknown"):
                return False
            return (st == "on") == bool(payload["on"])
        # Attribut seul (luminosite, volume, temperature...) : l'entite doit
        # avoir change par rapport a l'etat d'avant la commande.
        return before is not None and (
            DomoticService._ha_relevant_state(after)
            != DomoticService._ha_relevant_state(before))

    async def set_state(self, device_id: str, payload: dict) -> dict:
        """Set state of a device via HA services."""
        eid = device_id.replace("ha:", "") if device_id.startswith("ha:") else device_id
        domain = eid.split(".")[0] if "." in eid else ""

        if not self.has_ha:
            return {"ok": False, "error": "Home Assistant non configuré"}

        service_data = {"entity_id": eid}

        # Determine HA service call
        if domain == "cover":
            command = str(payload.get("command", ""))
            if "position" in payload:
                service = "cover/set_cover_position"
                service_data["position"] = int(payload["position"])
            elif command in ("open", "open_cover") or payload.get("on") is True:
                service = "cover/open_cover"
            elif command in ("close", "close_cover") or payload.get("on") is False:
                service = "cover/close_cover"
            elif command in ("stop", "stop_cover"):
                service = "cover/stop_cover"
            else:
                service = "cover/toggle"
        elif "on" in payload:
            service = f"{domain}/turn_{'on' if payload['on'] else 'off'}"
        else:
            service = f"{domain}/turn_on"  # most set operations require on state

        if "brightness" in payload:
            service_data["brightness"] = int(payload["brightness"] * 255 / 100)
        if "color" in payload:
            service_data["rgb_color"] = payload["color"]
        if "color_temp" in payload:
            service_data["color_temp"] = payload["color_temp"]
        if "temp" in payload:
            service_data["temperature"] = payload["temp"]
        if "volume" in payload:
            service_data["volume_level"] = payload["volume"] / 100

        before = (await self._ha_get(f"states/{eid}")
                  if domain != "scene" else None)
        result = await self._ha_post(f"services/{service}", service_data)
        if result is None:
            return {"ok": False, "error": "Échec de l'appel au service HA"}
        if domain == "scene":
            # Une scene n'a pas d'etat cible : l'acceptation du service suffit.
            return {"ok": True}

        # Confirmation : HA peut accepter la commande puis echouer ensuite
        # (ex. volet Somfy en ACCESS_DENIED). On relit l'etat reel peu apres.
        after: dict | None = None
        ok = False
        for attempt in range(1, COMMAND_CONFIRM_ATTEMPTS + 1):
            await asyncio.sleep(COMMAND_CONFIRM_POLL)
            current = await self._ha_get(f"states/{eid}")
            if current is None:
                continue
            after = current
            ok = self._ha_command_ok(domain, payload, before, after)
            transient = str(after.get("state") or "") in ("opening", "closing")
            if ok and not transient:
                break
            if (not transient
                    and attempt * COMMAND_CONFIRM_POLL >= COMMAND_CONFIRM_DELAY):
                break  # etat stable mais different de la cible : echec
        if after is None:
            return {"ok": False, "error": "État réel illisible dans Home Assistant"}
        real_state, _ = ha_state_from_entity(eid, after)
        if ok:
            return {"ok": True, "state": real_state}
        return {"ok": False,
                "error": "La commande n'a pas eu d'effet (état inchangé)",
                "state": real_state}

    async def list_scenes(self) -> list[dict]:
        """Liste les scenes Home Assistant (entites scene.*)."""
        if not self.has_ha:
            return []
        states = await self._ha_get("states")
        scenes = []
        for entity in states or []:
            eid = str(entity.get("entity_id") or "")
            if not eid.startswith("scene."):
                continue
            attrs = entity.get("attributes") or {}
            scenes.append({
                "entity_id": eid,
                "name": attrs.get("friendly_name") or eid,
                "group_name": attrs.get("group_name") or "",
            })
        return sorted(scenes, key=lambda s: s["name"].casefold())

    async def list_areas(self) -> list[dict]:
        """List HA areas (rooms)."""
        if not self.has_ha:
            return []
        await self._load_registries()
        return list(self._areas)

    async def apply_command(self, device_id: str, command: str,
                             **params) -> dict:
        """Apply a high-level command to a device."""
        cmd_map = {
            "turn_on":  {"on": True},
            "turn_off": {"on": False},
            "set_brightness": {"on": True, "brightness": params.get("value", 100)},
            "set_color": {"on": True, "color": params.get("value", [255, 255, 255])},
            "set_temp": {"temp": params.get("value", 20)},
            "set_volume": {"volume": params.get("value", 50)},
            "open_cover": {"command": "open"},
            "close_cover": {"command": "close"},
            "stop_cover": {"command": "stop"},
            "set_position": {"position": params.get("value", params.get("position", 0))},
        }
        payload = cmd_map.get(command, params)
        return await self.set_state(device_id, payload)

    # ── v2 additions ──────────────────────────────────

    def capabilities(self) -> list[str]:
        """Capacités du service."""
        return ["list_devices", "list_scenes", "get_state", "set_state",
                "apply_command", "list_areas", "capabilities", "metadata"]

    def metadata(self) -> dict:
        """Métadonnées du service."""
        return {
            "name": "domotic",
            "version": "v2",
            "backend": "home_assistant" if self.has_ha else "stub",
            "ha_url": self._ha_url or None,
            "cached_entities": len(self._cache),
        }


# ═══════════════════════════════════════════════════════
#  WebSocket Handler
# ═══════════════════════════════════════════════════════

async def handle_client(ws, svc: DomoticService) -> None:
    await ws.send(json.dumps({
        "type": "ready", "service": "domotic", "version": "v2"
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
                rooms = await svc.list_areas()
                await ws.send(json.dumps({"ok": True, "data": {"devices": devices, "rooms": rooms}}))

            elif action == "list_scenes":
                scenes = await svc.list_scenes()
                await ws.send(json.dumps({"ok": True, "data": {"scenes": scenes}}))

            elif action == "get_state":
                state = await svc.get_state(params.get("device_id", ""))
                if state:
                    await ws.send(json.dumps({"ok": True, "data": state}))
                else:
                    await ws.send(json.dumps({"ok": False, "error": "Appareil introuvable"}))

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

            elif action == "list_areas":
                areas = await svc.list_areas()
                await ws.send(json.dumps({"ok": True, "data": {"rooms": areas}}))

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


async def main() -> None:
    import argparse
    parser = argparse.ArgumentParser(description="EXO Domotic Service")
    parser.add_argument("--host", default="localhost")
    parser.add_argument("--port", type=int, default=PORT)
    args = parser.parse_args()

    ensure_single_instance(args.port, "domotic_service")
    _v9 = init_v9("domotic_service", args.port)

    svc = DomoticService()
    if svc.has_ha:
        log.info("Home Assistant configured: %s", svc._ha_url)
    else:
        log.info("No Home Assistant — running in stub mode")

    server = await websockets.serve(
        lambda ws: handle_client(ws, svc),
        args.host, args.port,
        ping_interval=None, ping_timeout=None,
    )
    log.info("DomoticService on ws://%s:%d", args.host, args.port)
    try:
        await asyncio.Future()
    finally:
        await svc.close()


if __name__ == "__main__":
    asyncio.run(main())
