#!/usr/bin/env python3
"""
EXO Domotique v2 — HomeGraphManager (WebSocket) — Port 8784

Modèle unifié de la maison : appareils, pièces, liens réseau.
Fusionne les données des services d'intégration (Domotic, Camera, Samsung,
Echo) et du NetworkMap.

v2: DomoticCache, DiscoveryManager, EventManager, ScenarioManager,
    capabilities/metadata, refresh par device, list_by_type, get_vendor.
"""

from __future__ import annotations

import asyncio
import json
import logging
import os
import re
import sys
import time
import unicodedata
import uuid
from pathlib import Path

import websockets

from shared.singleton_guard import ensure_single_instance
from shared.base_service import init_v9

from domotique.models import (
    Capability, Device, DeviceSource, DeviceType,
    Link, LinkType, Room, normalize_mac,
)
from domotique.domotic_cache import DomoticCache
from domotique.event_manager import EventManager
from domotique.scenario_manager import ScenarioManager
from domotique.discovery_manager import DiscoveryManager
from domotique.ha_state import ha_state_from_entity

log = logging.getLogger("homegraph")
logging.basicConfig(level=logging.INFO,
                    format="%(asctime)s [%(name)s] %(levelname)s  %(message)s")

PORT = 8784

# Timeouts pour les connecteurs (secondes)
CONNECTOR_TIMEOUT = 10
# Le scan complet NetworkMap (ARP + mDNS + SSDP + ping) prend ~12 s : timeout dedie.
NETWORK_SCAN_TIMEOUT = 30
# Nombre de scans consecutifs sans voir un appareil avant de le marquer hors ligne.
OFFLINE_AFTER_MISSED_SCANS = 2
# Fichier ou sont sauvegardes les appareils hors ligne (restaures au demarrage).
DEFAULT_STATE_PATH = Path(__file__).resolve().parents[2] / "config" / "homegraph_state.json"
# Fichier optionnel de correspondance MAC/IP -> entite Home Assistant.
DEFAULT_HA_MAP_PATH = Path(__file__).resolve().parents[2] / "config" / "homegraph_ha_links.json"
# Fichier local des pieces choisies dans la GUI EXO (id_origin -> room_id).
DEFAULT_ROOM_OVERRIDES_PATH = Path(__file__).resolve().parents[2] / "config" / "homegraph_room_overrides.json"
# Fichier local des hubs/ponts (integration HA -> MAC ou identifiant reseau).
DEFAULT_HUBS_PATH = Path(__file__).resolve().parents[2] / "config" / "homegraph_hubs.json"

# Connecteur -> source par defaut, quand l'appareil n'annonce pas de source valide.
CONNECTOR_DEFAULT_SOURCE: dict[str, DeviceSource] = {
    "camera": DeviceSource.EZVIZ,
    "samsung": DeviceSource.SAMSUNG,
    "echo": DeviceSource.ECHO,
    "network": DeviceSource.NETWORK,
    "domotic": DeviceSource.OTHER,
}

# Source d'appareil -> connecteur qui le controle.
SOURCE_CONNECTOR: dict[DeviceSource, str] = {
    DeviceSource.HUE: "domotic",
    DeviceSource.TAPO: "domotic",
    DeviceSource.IKEA: "domotic",
    DeviceSource.TPLINK: "domotic",
    DeviceSource.EZVIZ: "camera",
    DeviceSource.SAMSUNG: "samsung",
    DeviceSource.ECHO: "echo",
}

# Correspondances explicites de noms de cameras (cle reseau -> cle HA).
# Pas de repli automatique : deux cameras differentes ne doivent pas etre liees.
CAMERA_NAME_ALIASES: dict[str, str] = {
    "exterieur": "ext ouest",
}

# Delai entre deux tentatives de reconnexion au websocket Home Assistant.
HA_RECONNECT_DELAY = 5.0


class HomeGraphManager:
    """Modèle unifié de la maison connectée — v2."""

    def __init__(self, state_path: str | Path | None = None,
                 ha_map_path: str | Path | None = None,
                 room_overrides_path: str | Path | None = None,
                 hubs_path: str | Path | None = None) -> None:
        self._devices: dict[str, Device] = {}
        self._rooms: dict[str, Room] = {}
        self._links: list[Link] = []
        # Correspondance MAC/IP -> entite Home Assistant ("ha:<entity_id>").
        self._ha_links: dict[str, str] = {}
        # Pieces choisies dans la GUI EXO : id_origin -> room_id.
        self._room_overrides: dict[str, str] = {}
        # Hubs/ponts explicites : integration HA -> MAC ou identifiant reseau.
        self._hubs: dict[str, str] = {}
        if hubs_path is not None:
            self._hubs_path: Path | None = Path(hubs_path)
        else:
            env_hubs = os.getenv("EXO_HOMEGRAPH_HUBS", "")
            self._hubs_path = Path(env_hubs) if env_hubs else DEFAULT_HUBS_PATH
        if room_overrides_path is not None:
            self._room_overrides_path: Path | None = Path(room_overrides_path)
        else:
            env_overrides = os.getenv("EXO_HOMEGRAPH_ROOM_OVERRIDES", "")
            self._room_overrides_path = (
                Path(env_overrides) if env_overrides else DEFAULT_ROOM_OVERRIDES_PATH)
        # Scenes Home Assistant (Hue) : [{"entity_id", "name", "group_name"}].
        self._ha_scenes: list[dict] = []
        if ha_map_path is not None:
            self._ha_map_path: Path | None = Path(ha_map_path)
        else:
            env_map = os.getenv("EXO_HOMEGRAPH_HA_MAP", "")
            self._ha_map_path = Path(env_map) if env_map else DEFAULT_HA_MAP_PATH
        self._connector_urls: dict[str, str] = {
            # 127.0.0.1 direct : avec localhost, Windows essaie ::1 d'abord et
            # perd ~2 s par connexion quand le service n'ecoute qu'en IPv4.
            "domotic":  os.getenv("EXO_DOMOTIC_URL", "ws://127.0.0.1:8785"),
            "camera":   os.getenv("EXO_CAMERA_URL", "ws://127.0.0.1:8786"),
            "samsung":  os.getenv("EXO_SAMSUNG_URL", "ws://127.0.0.1:8787"),
            "echo":     os.getenv("EXO_ECHO_URL", "ws://127.0.0.1:8789"),
            "network":  os.getenv("EXO_NETWORK_URL", "ws://127.0.0.1:8790"),
        }
        # v2 modules
        self._cache = DomoticCache(default_ttl=30.0)
        self._events = EventManager()
        self._scenarios = ScenarioManager()
        self._discovery = DiscoveryManager()

        # Wire scenario executor to apply_command
        self._scenarios.set_executor(self._scenario_executor)

        # Correspondances MAC/IP -> entite HA (fichier optionnel).
        self._load_ha_links()

        # Hubs/ponts explicites (fichier local).
        self._load_hubs()

        # Pieces choisies dans la GUI EXO (fichier local).
        self._load_room_overrides()

        # Persistance des appareils hors ligne
        self._state_path = Path(state_path) if state_path else None
        self._load_offline_devices()

    async def _scenario_executor(self, device_id: str, command: str,
                                  **params: object) -> dict:
        """Executor pour le ScenarioManager."""
        return await self.apply_command(device_id, command, params)

    # ── Public API ──────────────────────────────────

    def list_devices(self) -> list[dict]:
        return [d.to_dict() for d in self._devices.values()]

    def list_gui_devices(self) -> list[dict]:
        """Page Appareils : masque la carte HA quand une carte reseau est
        deja liee a la meme entite HA, et la carte cloud EZVIZ quand une carte
        reseau represente deja la meme camera (meme IP ou meme MAC)."""
        network_cams = [
            d for d in self._devices.values()
            if d.source == DeviceSource.NETWORK and d.type == DeviceType.CAMERA
        ]
        net_cam_ips = {d.ip for d in network_cams if d.ip}
        net_cam_macs = {
            normalize_mac(d.mac) for d in network_cams if normalize_mac(d.mac)
        }
        linked = {
            d.ha_entity for d in self._devices.values()
            if d.source == DeviceSource.NETWORK and d.ha_entity
        }
        hidden_cloud_cams = {
            d.id_exo for d in self._devices.values()
            if d.source == DeviceSource.EZVIZ and d.type == DeviceType.CAMERA
            and ((d.ip and d.ip in net_cam_ips)
                 or (normalize_mac(d.mac) in net_cam_macs))
        }
        return [
            d.to_dict() for d in self._devices.values()
            if not (d.id_origin.startswith("ha:") and d.id_origin in linked)
            and d.id_exo not in hidden_cloud_cams
        ]

    def list_devices_by_room(self, room_id: str) -> list[dict]:
        room = self._rooms.get(room_id)
        if not room:
            return []
        return [
            self._devices[did].to_dict()
            for did in room.device_ids
            if did in self._devices
        ]

    def list_rooms(self) -> list[dict]:
        return [r.to_dict() for r in self._rooms.values()]

    def get_device(self, id_exo: str) -> dict | None:
        dev = self._devices.get(id_exo)
        return dev.to_dict() if dev else None

    def update_device_state(self, id_exo: str, new_state: dict) -> bool:
        dev = self._devices.get(id_exo)
        if not dev:
            return False
        old_state = dict(dev.state)
        dev.state.update(new_state)
        dev.last_seen = time.time()
        # v2: update cache + emit event
        self._cache.set_state(id_exo, dev.state)
        try:
            loop = asyncio.get_running_loop()
            loop.create_task(self._events.on_event(id_exo, dev.state))
        except RuntimeError:
            pass  # no running loop (sync context)
        return True

    def apply_ha_state_event(self, entity_id: str,
                             new_state: dict | None) -> bool:
        """Applique un evenement state_changed de HA au graphe.

        Met a jour l'appareil HA (id_origin "ha:<entity_id>") et les appareils
        qui lui sont lies (ex. appareil reseau lie a une entite volet).
        Retourne True si un etat a change.
        """
        ref = f"ha:{entity_id}"
        ha_dev: Device | None = None
        linked: list[Device] = []
        for dev in self._devices.values():
            if dev.id_origin == ref:
                ha_dev = dev
            elif dev.ha_entity == ref:
                linked.append(dev)
        if ha_dev is None and not linked:
            return False

        state: dict | None = None
        online = False
        if new_state is not None:
            state, online = ha_state_from_entity(entity_id, new_state)

        changed = False
        if ha_dev is not None:
            if state is not None and ha_dev.state != state:
                # Remplace l'etat : retire les cles obsoletes (brightness, color).
                ha_dev.state.clear()
                ha_dev.state.update(state)
                changed = True
            if ha_dev.online != online:
                ha_dev.online = online
                changed = True
            if changed:
                ha_dev.last_seen = time.time()
                self._cache.set_state(ha_dev.id_exo, ha_dev.state)
                self._emit_state_event(ha_dev)
        if state is not None:
            for dev in linked:
                if dev.state != state:
                    dev.state.clear()
                    dev.state.update(state)
                    self._cache.set_state(dev.id_exo, dev.state)
                    self._emit_state_event(dev)
                    changed = True
        if changed:
            self._save_offline_devices()
        return changed

    def _emit_state_event(self, dev: Device) -> None:
        try:
            loop = asyncio.get_running_loop()
            loop.create_task(self._events.on_event(dev.id_exo, dev.state))
        except RuntimeError:
            pass  # no running loop (sync context)

    def _store_state(self, dev: Device, new_state: dict) -> None:
        """Applique un nouvel etat local et met le cache a jour."""
        if not new_state:
            return
        dev.state.update(new_state)
        dev.last_seen = time.time()
        self._cache.set_state(dev.id_exo, dev.state)

    def _load_hubs(self) -> None:
        """Charge integration HA -> MAC ou identifiant du hub/pont."""
        self._hubs = {}
        path = self._hubs_path
        if not path or not path.exists():
            return
        try:
            raw = json.loads(path.read_text(encoding="utf-8"))
        except Exception as e:
            log.warning("HomeGraph hubs config load error: %s", e)
            return
        if not isinstance(raw, dict):
            return
        for integ, ref in raw.items():
            key = str(integ or "").strip().lower()
            if not key or key.startswith("_") or not isinstance(ref, str):
                continue
            value = ref.strip()
            if value:
                self._hubs[key] = value

    def _hub_for_integration(self, integration: str) -> Device | None:
        ref = self._hubs.get(integration)
        if not ref:
            return None
        ref_mac = normalize_mac(ref)
        ref_upper = ref.upper()
        candidates = []
        for dev in self._devices.values():
            if dev.source != DeviceSource.NETWORK:
                continue
            if ref_mac and normalize_mac(dev.mac) == ref_mac:
                candidates.append(dev)
            elif dev.id_exo == ref or dev.id_origin.strip().upper() == ref_upper:
                candidates.append(dev)
        if not candidates:
            return None
        candidates.sort(key=lambda d: (not d.online, d.id_exo))
        return candidates[0]

    def _refresh_parent_links(self) -> int:
        """Calcule le champ explicite parent_id (box ou hub/pont)."""
        router = next((
            d for d in self._devices.values()
            if d.source == DeviceSource.NETWORK and d.type == DeviceType.ROUTER
        ), None)
        hubs: dict[str, Device | None] = {}
        changed = 0
        for dev in self._devices.values():
            old = dev.parent_id
            if router is not None and dev is router:
                parent = ""
            else:
                parent = ""
                integ = (dev.integration or "").strip().lower()
                if integ in self._hubs:
                    if integ not in hubs:
                        hubs[integ] = self._hub_for_integration(integ)
                    hub = hubs[integ]
                    if hub is not None and hub is not dev:
                        parent = hub.id_exo
                if not parent and router is not None and dev is not router:
                    # Capteurs autonomes (ex. debit Livebox) : hors organigramme.
                    # Un capteur d'un hub absent reste visible sous la box.
                    if dev.type != DeviceType.SENSOR or integ in self._hubs:
                        parent = router.id_exo
            dev.parent_id = parent
            if dev.parent_id != old:
                changed += 1
        return changed

    def get_network_links(self) -> list[dict]:
        return [lnk.to_dict() for lnk in self._links]

    def find_device_by_name(self, name: str) -> list[dict]:
        """Recherche fuzzy par nom (case-insensitive substring)."""
        q = name.lower()
        return [
            d.to_dict() for d in self._devices.values()
            if q in d.name.lower()
        ]

    def find_devices_by_type(self, device_type: str) -> list[dict]:
        """Recherche par type d'appareil."""
        try:
            dt = DeviceType(device_type)
        except ValueError:
            return []
        return [d.to_dict() for d in self._devices.values() if d.type == dt]

    # ── v2 API ──────────────────────────────────────

    def list_devices_by_type(self, device_type: str) -> list[dict]:
        """Alias v2 pour find_devices_by_type."""
        return self.find_devices_by_type(device_type)

    def get_capabilities(self, id_exo: str) -> list[str] | None:
        """Retourne les capabilities d'un device."""
        dev = self._devices.get(id_exo)
        if not dev:
            return None
        return [c.value for c in dev.capabilities]

    def get_vendor(self, id_exo: str) -> str | None:
        """Retourne le vendor d'un device."""
        dev = self._devices.get(id_exo)
        if not dev:
            return None
        return dev.vendor

    def get_cache_stats(self) -> dict:
        """Retourne les stats du cache domotique."""
        return self._cache.stats()

    def get_event_stats(self) -> dict:
        """Retourne les stats de l'EventManager."""
        return self._events.stats()

    async def refresh_ha_scenes(self) -> int:
        """Charge les scenes Home Assistant via domotic (nom + entite)."""
        resp = await self._query_connector("domotic", "list_scenes")
        if not resp or not resp.get("ok"):
            return 0
        scenes = (resp.get("data") or {}).get("scenes") or []
        self._ha_scenes = [
            s for s in scenes
            if isinstance(s, dict) and s.get("name") and s.get("entity_id")
        ]
        return len(self._ha_scenes)

    def list_scenarios(self) -> list[dict]:
        """Retourne les scénarios EXO et les scènes Home Assistant."""
        data = self._scenarios.list_scenarios()
        for scene in self._ha_scenes:
            data.append({
                "name": scene["name"],
                "description": scene.get("group_name") or "Scène Home Assistant",
                "builtin": False,
            })
        return data

    def _find_ha_scene(self, name: str) -> dict | None:
        """Retrouve une scene HA par son nom (sans tenir compte de la casse)."""
        key = name.strip().casefold()
        for scene in self._ha_scenes:
            if scene["name"].strip().casefold() == key:
                return scene
        return None

    async def run_scenario(self, name: str, devices: list[str] | None = None) -> dict:
        """Exécute un scénario EXO ou une scène Home Assistant."""
        if self._scenarios.get_scenario(name) is None:
            scene = self._find_ha_scene(name)
            if scene is not None:
                return await self._run_ha_scene(scene)
        return await self._scenarios.run_scenario(name, devices or list(self._devices.keys()))

    async def _run_ha_scene(self, scene: dict) -> dict:
        resp = await self._query_connector("domotic", "apply_command", {
            "device_id": f"ha:{scene['entity_id']}",
            "command": "turn_on",
        })
        if resp and resp.get("ok"):
            return {"ok": True, "scenario": scene["name"]}
        return {"ok": False, "scenario": scene["name"],
                "error": (resp or {}).get("error", "Scène non exécutée")}

    async def run_discovery(self) -> dict:
        """Lance un scan réseau complet via le DiscoveryManager."""
        return await self._discovery.full_scan()

    async def run_network_scan(self) -> dict:
        """Lance un scan réseau complet via NetworkMap v2 (connecteur WS)."""
        resp = await self._query_connector("network", "scan",
                                           timeout=NETWORK_SCAN_TIMEOUT)
        if resp and resp.get("ok"):
            data = resp.get("data", {})
            # Merge topology nodes
            devices = data.get("devices", [])
            if devices:
                self.merge_devices("network", devices)
            self.mark_missing_offline("network", devices)
            # Merge topology links
            topo = data.get("topology", {})
            links = topo.get("links", [])
            if links:
                self.merge_links(links)
            self.sync_ha_links()
            return {"ok": True, "data": data}
        return {"ok": False, "error": "Scan réseau inaccessible"}

    def get_network_topology(self) -> dict:
        """Retourne la topologie réseau depuis la dernière intégration."""
        return {
            "links": [lnk.to_dict() for lnk in self._links],
            "devices_count": len(self._devices),
        }

    async def refresh_device(self, id_exo: str) -> dict:
        """Refresh un device individuel via son connecteur."""
        dev = self._devices.get(id_exo)
        if not dev:
            return {"ok": False, "error": f"Device not found: {id_exo}"}
        connector, target_origin, _ = self._resolve_target(dev)
        resp = await self._query_connector(connector, "get_state", {"device_id": target_origin})
        if resp and resp.get("ok"):
            new_state = resp.get("data", {}).get("state", {})
            self._store_state(dev, new_state)
            return {"ok": True, "data": dev.to_dict()}
        return {"ok": False, "error": "Connecteur inaccessible"}

    def capabilities(self) -> list[str]:
        return [
            "list_devices", "list_rooms", "get_device", "find_device",
            "update_state", "apply_command", "refresh_all", "refresh_device",
            "add_room", "assign_room", "get_network_links",
            "domotic_action", "domotic_query",
            "list_scenarios", "run_scenario", "discovery",
            "network_scan", "network_topology",
            "cache_stats", "event_stats",
            "link_ha_entity", "list_ha_links",
            "capabilities", "metadata",
        ]

    def metadata(self) -> dict:
        return {
            "name": "homegraph",
            "version": "v2",
            "devices_count": len(self._devices),
            "rooms_count": len(self._rooms),
            "links_count": len(self._links),
            "cache": self._cache.stats(),
            "scenarios": len(self._scenarios.list_scenarios()),
            "ha_links_count": len(self._ha_links),
        }

    def add_room(self, room_id: str, name: str) -> dict:
        room = Room(id=room_id, name=name)
        self._rooms[room_id] = room
        return room.to_dict()

    def assign_device_to_room(self, id_exo: str, room_id: str) -> bool:
        dev = self._devices.get(id_exo)
        room = self._rooms.get(room_id)
        if not dev or not room:
            return False
        # Remove from old room
        if dev.room_id and dev.room_id in self._rooms:
            old = self._rooms[dev.room_id]
            if id_exo in old.device_ids:
                old.device_ids.remove(id_exo)
        dev.room_id = room_id
        if id_exo not in room.device_ids:
            room.device_ids.append(id_exo)
        return True

    def set_device_room(self, id_exo: str, room_id: str) -> bool:
        """Changement de piece choisi par l'utilisateur : applique et persiste."""
        if not self.assign_device_to_room(id_exo, room_id):
            return False
        dev = self._devices.get(id_exo)
        if dev is not None and dev.id_origin:
            self._room_overrides[dev.id_origin] = room_id
            self._save_room_overrides()
        return True

    def _load_room_overrides(self) -> None:
        """Charge les pieces choisies dans la GUI (fichier local)."""
        path = self._room_overrides_path
        if not path or not path.exists():
            return
        try:
            raw = json.loads(path.read_text(encoding="utf-8"))
        except Exception as e:
            log.warning("HomeGraph room overrides load error: %s", e)
            return
        rooms = raw.get("rooms") if isinstance(raw, dict) else None
        if not isinstance(rooms, dict):
            return
        for origin, room_id in rooms.items():
            if isinstance(origin, str) and isinstance(room_id, str) and origin and room_id:
                self._room_overrides[origin] = room_id

    def _save_room_overrides(self) -> None:
        if not self._room_overrides_path:
            return
        try:
            self._room_overrides_path.parent.mkdir(parents=True, exist_ok=True)
            tmp = self._room_overrides_path.with_name(
                self._room_overrides_path.name + ".tmp")
            tmp.write_text(
                json.dumps({"rooms": self._room_overrides}, ensure_ascii=False, indent=2),
                encoding="utf-8",
            )
            tmp.replace(self._room_overrides_path)
        except Exception as e:
            log.warning("HomeGraph room overrides save error: %s", e)

    def _apply_room_overrides(self) -> None:
        """Reapplique apres un refresh les pieces choisies dans la GUI."""
        if not self._room_overrides:
            return
        by_origin = {d.id_origin: d for d in self._devices.values() if d.id_origin}
        for origin, room_id in self._room_overrides.items():
            dev = by_origin.get(origin)
            if dev is not None:
                self.assign_device_to_room(dev.id_exo, room_id)

    # ── Correspondance MAC/IP -> entite Home Assistant ──

    @staticmethod
    def _normalize_entity_ref(entity_id: str) -> str:
        """Retourne une reference d'entite HA de la forme 'ha:<entity_id>'."""
        ref = str(entity_id or "").strip()
        if not ref:
            return ""
        if not ref.startswith("ha:"):
            ref = f"ha:{ref}"
        return ref

    def _devices_by_origin(self, id_origin: str) -> Device | None:
        for dev in self._devices.values():
            if dev.id_origin == id_origin:
                return dev
        return None

    def _load_ha_links(self) -> None:
        """Charge les correspondances MAC/IP -> entite HA depuis un JSON.

        Formats acceptes :
          - {"AA:BB:CC:DD:EE:FF": "light.salon", "192.168.1.10": "switch.prise"}
          - {"links": [{"mac": "...", "ip": "...", "entity_id": "light.salon"}]}
        """
        path = self._ha_map_path
        if not path or not path.exists():
            return
        try:
            raw = json.loads(path.read_text(encoding="utf-8"))
        except Exception as e:
            log.warning("HomeGraph HA map load error: %s", e)
            return
        if not isinstance(raw, dict):
            return
        if isinstance(raw.get("links"), list):
            for entry in raw["links"]:
                if isinstance(entry, dict):
                    self.register_ha_link(
                        mac=entry.get("mac", ""),
                        ip=entry.get("ip", ""),
                        entity_id=entry.get("entity_id", ""),
                    )
            return
        # Format plat : {"<MAC ou IP>": "<entity_id>"}
        for key, value in raw.items():
            if not isinstance(value, str):
                continue
            if normalize_mac(key):
                self.register_ha_link(mac=key, entity_id=value)
            else:
                self.register_ha_link(ip=key, entity_id=value)

    def register_ha_link(self, mac: str = "", ip: str = "",
                         entity_id: str = "") -> int:
        """Associe une MAC et/ou une IP a une entite Home Assistant."""
        ref = self._normalize_entity_ref(entity_id)
        if not ref:
            return 0
        added = 0
        nmac = normalize_mac(mac)
        if nmac:
            self._ha_links[f"mac:{nmac}"] = ref
            added += 1
        nip = str(ip or "").strip()
        if nip:
            self._ha_links[f"ip:{nip}"] = ref
            added += 1
        return added

    def get_ha_links(self) -> dict[str, str]:
        """Retourne une copie des correspondances MAC/IP -> entite HA."""
        return dict(self._ha_links)

    def _find_ha_link_for(self, dev: Device) -> str:
        """Retourne l'entite HA liee a un appareil (par MAC puis par IP)."""
        nmac = normalize_mac(dev.mac)
        if nmac:
            ref = self._ha_links.get(f"mac:{nmac}")
            if ref:
                return ref
        if dev.ip:
            return self._ha_links.get(f"ip:{dev.ip}", "")
        return ""

    def _resolve_target(self, dev: Device) -> tuple[str, str, str]:
        """Retourne (connecteur, id_origin cible, entite HA liee)."""
        connector = SOURCE_CONNECTOR.get(dev.source, "domotic")
        ha_ref = dev.ha_entity
        if not ha_ref and dev.source == DeviceSource.NETWORK:
            ha_ref = self._find_ha_link_for(dev)
        if ha_ref:
            # Appareil reseau lie a une entite HA : commande via domotic.
            return "domotic", ha_ref, ha_ref
        return connector, dev.id_origin, ""

    @staticmethod
    def _camera_name_key(name: str) -> str:
        """Nom de camera normalise (sans accent ni prefixe "camera")."""
        text = unicodedata.normalize("NFKD", str(name or ""))
        text = text.encode("ascii", "ignore").decode("ascii").lower()
        tokens = re.findall(r"[a-z0-9]+", text)
        if tokens and tokens[0] in ("camera", "cam", "cameras"):
            tokens = tokens[1:]
        return " ".join(tokens)

    def sync_ha_links(self) -> int:
        """Copie capacites et etat HA sur les appareils reseau lies.

        La correspondance vient des champs mac/ip annonces par les appareils
        HA, de register_ha_link() ou du fichier de correspondance.
        Retourne le nombre d'appareils reseau mis a jour.
        """
        net_by_mac: dict[str, Device] = {}
        net_by_ip: dict[str, Device] = {}
        for dev in self._devices.values():
            if dev.source != DeviceSource.NETWORK:
                continue
            nmac = normalize_mac(dev.mac)
            if nmac:
                net_by_mac[nmac] = dev
            if dev.ip:
                net_by_ip[dev.ip] = dev

        ha_by_origin: dict[str, Device] = {}
        for dev in self._devices.values():
            if not dev.id_origin.startswith("ha:"):
                continue
            ha_by_origin[dev.id_origin] = dev
            # Seules les entites HA controlables (hors capteurs et
            # automatisations) peuvent representer un appareil reseau.
            if "on_off" not in dev.capabilities or dev.type == DeviceType.AUTOMATION:
                continue
            nmac = normalize_mac(dev.mac)
            net = (net_by_mac.get(nmac) if nmac else None) or (
                net_by_ip.get(dev.ip) if dev.ip else None)
            # Un pont ou un routeur (Hue Bridge, Livebox...) n'est pas un
            # appareil domotique commandable : pas de lien automatique.
            if net is not None and net.type in (DeviceType.ROUTER, DeviceType.BRIDGE):
                continue
            if nmac:
                self._ha_links.setdefault(f"mac:{nmac}", dev.id_origin)
            if dev.ip:
                self._ha_links.setdefault(f"ip:{dev.ip}", dev.id_origin)

        linked = 0
        linked_refs = {
            d.ha_entity for d in self._devices.values()
            if d.source == DeviceSource.NETWORK and d.ha_entity
        }

        def apply_ha_link(net: Device, ha: Device | None, ref: str) -> bool:
            before = (set(net.capabilities), net.ha_entity, dict(net.state), net.type)
            if ha is not None:
                net.capabilities |= set(ha.capabilities)
                net.state.update(ha.state)
                if ha.type == DeviceType.LIGHT:
                    # Ampoule vue "plug" par le scan reseau : la carte reseau
                    # suit le type de l'entite HA liee.
                    net.type = DeviceType.LIGHT
                elif net.type == DeviceType.UNKNOWN and ha.type != DeviceType.UNKNOWN:
                    net.type = ha.type
                if not net.room_id and ha.room_id:
                    # La carte reseau prend la piece de l'entite HA liee.
                    self.assign_device_to_room(net.id_exo, ha.room_id)
                if not net.vendor and ha.vendor:
                    # Fabricant depuis HA quand le lookup OUI n'en a pas.
                    net.vendor = ha.vendor
            net.ha_entity = ref
            after = (set(net.capabilities), net.ha_entity, dict(net.state), net.type)
            return after != before

        for key, ref in self._ha_links.items():
            kind, _, value = key.partition(":")
            net = (net_by_mac.get(normalize_mac(value)) if kind == "mac"
                   else net_by_ip.get(value))
            if net is None:
                continue
            if apply_ha_link(net, ha_by_origin.get(ref), ref):
                linked += 1
            linked_refs.add(ref)

        # TV / barre de son vues par le scan reseau mais exposees par HA sans
        # MAC ni IP (integration Cast) : lien par type et fabricant, si unique.
        for net in self._devices.values():
            if net.source != DeviceSource.NETWORK or net.ha_entity:
                continue
            if net.type not in (DeviceType.TV, DeviceType.SOUNDBAR):
                continue
            nkey = str(net.vendor or "").strip().lower().replace(",", " ").split()
            if not nkey:
                continue
            candidates = [
                ha for ha in ha_by_origin.values()
                if ha.id_origin.startswith("ha:media_player.")
                and ha.id_origin not in linked_refs
                and ha.type == net.type
                and str(ha.vendor or "").strip().lower().replace(",", " ").split()[:1]
                == nkey[:1]
            ]
            if len(candidates) != 1:
                continue
            ha = candidates[0]
            if apply_ha_link(net, ha, ha.id_origin):
                linked += 1
            linked_refs.add(ha.id_origin)

        # Cameras : le scan reseau et l'integration HA EZVIZ exposent la
        # meme camera avec des MAC differentes. Lien par nom normalise ou
        # correspondance explicite uniquement (aucun repli par reste).
        net_cams = [
            d for d in self._devices.values()
            if d.source == DeviceSource.NETWORK
            and d.type == DeviceType.CAMERA and not d.ha_entity
        ]
        ha_cams = [
            d for d in self._devices.values()
            if d.id_origin.startswith("ha:camera.")
            and d.id_origin not in linked_refs
        ]

        def link_camera(net: Device, ha: Device) -> None:
            nonlocal linked
            if apply_ha_link(net, ha, ha.id_origin):
                linked += 1
            linked_refs.add(ha.id_origin)

        by_net_key: dict[str, list[Device]] = {}
        for net in net_cams:
            key = self._camera_name_key(net.name)
            if key:
                by_net_key.setdefault(key, []).append(net)
        by_ha_key: dict[str, list[Device]] = {}
        for ha in ha_cams:
            key = self._camera_name_key(ha.name)
            if key:
                by_ha_key.setdefault(key, []).append(ha)
        for key, nets in by_net_key.items():
            target = CAMERA_NAME_ALIASES.get(key, key)
            has = by_ha_key.get(target, [])
            if len(nets) == 1 and len(has) == 1:
                net, ha = nets[0], has[0]
                if not net.ha_entity and ha.id_origin not in linked_refs:
                    link_camera(net, ha)
        if linked:
            self._save_offline_devices()
        return linked

    # ── Integration: merge devices from connectors ──

    @staticmethod
    def _resolve_device_source(connector: str, raw: dict) -> DeviceSource:
        """Source reelle d'un appareil.

        Ordre : source annoncee par l'appareil (raw["source"]), puis source
        du connecteur si c'est deja une valeur DeviceSource ("hue", "network",
        ...), puis source par defaut du connecteur (camera -> ezviz, etc.).
        """
        announced = raw.get("source")
        if announced:
            try:
                return DeviceSource(announced)
            except ValueError:
                pass
        try:
            return DeviceSource(connector)
        except ValueError:
            return CONNECTOR_DEFAULT_SOURCE.get(connector, DeviceSource.OTHER)

    def merge_devices(self, source: str, devices: list[dict]) -> int:
        """Merge a list of device dicts from a connector into the HomeGraph.

        `source` est le nom du connecteur ("domotic", "camera", ...) ou une
        valeur DeviceSource. La source de chaque appareil est celle qu'il
        annonce, sinon celle du connecteur.
        Returns number of devices added or updated."""
        count = 0
        for raw in devices:
            origin_id = (raw.get("id_origin") or raw.get("id")
                         or raw.get("mac") or raw.get("ip") or "")
            if not origin_id:
                continue

            src = self._resolve_device_source(source, raw)

            # Find existing by origin id
            existing = None
            for dev in self._devices.values():
                if dev.id_origin == origin_id and dev.source == src:
                    existing = dev
                    break

            if existing:
                # Update
                existing.state.update(raw.get("state", {}))
                existing.online = raw.get("online", True)
                existing.missed_scans = 0
                existing.last_seen = time.time()
                if raw.get("ip"):
                    existing.ip = raw["ip"]
                if raw.get("mac"):
                    existing.mac = raw["mac"]
                if raw.get("name"):
                    existing.name = raw["name"]
                if raw.get("vendor"):
                    existing.vendor = raw["vendor"]
                if raw.get("integration"):
                    existing.integration = str(raw["integration"]).strip().lower()
                new_room = raw.get("room_id", "")
                if new_room and new_room != existing.room_id:
                    old = self._rooms.get(existing.room_id)
                    if old and existing.id_exo in old.device_ids:
                        old.device_ids.remove(existing.id_exo)
                    existing.room_id = new_room
                try:
                    existing.type = DeviceType(raw.get("type", existing.type.value))
                except ValueError:
                    pass
            else:
                # Create
                id_exo = f"{src.value}_{uuid.uuid4().hex[:8]}"
                try:
                    dtype = DeviceType(raw.get("type", "unknown"))
                except ValueError:
                    dtype = DeviceType.UNKNOWN

                caps = set()
                for c in raw.get("capabilities", []):
                    try:
                        caps.add(Capability(c))
                    except ValueError:
                        pass

                dev = Device(
                    id_exo=id_exo,
                    id_origin=origin_id,
                    source=src,
                    type=dtype,
                    name=raw.get("name") or raw.get("hostname") or origin_id,
                    room_id=raw.get("room_id", ""),
                    capabilities=caps,
                    state=raw.get("state", {}),
                    ip=raw.get("ip", ""),
                    mac=raw.get("mac", ""),
                    vendor=raw.get("vendor", ""),
                    integration=str(raw.get("integration") or "").strip().lower(),
                    online=raw.get("online", True),
                )
                self._devices[id_exo] = dev

            # Auto-assign to room if specified (creation et mise a jour).
            cur = existing or dev
            if cur.room_id and cur.room_id in self._rooms:
                room = self._rooms[cur.room_id]
                if cur.id_exo not in room.device_ids:
                    room.device_ids.append(cur.id_exo)

            count += 1
        if count:
            self._save_offline_devices()
        self._refresh_parent_links()
        return count

    def prune_missing_ha(self, devices: list[dict]) -> int:
        """Retire les appareils HA absents de la liste domotic (entites masquees)."""
        present = set()
        for raw in devices:
            origin = (raw.get("id_origin") or raw.get("id")
                      or raw.get("mac") or raw.get("ip") or "")
            if origin:
                present.add(origin)
        removed = 0
        for id_exo, dev in list(self._devices.items()):
            if not dev.id_origin.startswith("ha:") or dev.id_origin in present:
                continue
            self._devices.pop(id_exo, None)
            room = self._rooms.get(dev.room_id)
            if room is not None and id_exo in room.device_ids:
                room.device_ids.remove(id_exo)
            removed += 1
        if removed:
            self._save_offline_devices()
        return removed

    def mark_missing_offline(self, source: str, devices: list[dict]) -> int:
        """Marque hors ligne les appareils absents de plusieurs scans consecutifs.

        Les appareils restent dans le graphe : la pastille reste affichee
        avec son voyant rouge. Un seul scan incomplet ne suffit pas.
        """
        try:
            src = DeviceSource(source)
        except ValueError:
            src = CONNECTOR_DEFAULT_SOURCE.get(source, DeviceSource.OTHER)
        seen = set()
        for raw in devices:
            origin_id = (raw.get("id_origin") or raw.get("id")
                         or raw.get("mac") or raw.get("ip") or "")
            if origin_id:
                seen.add(origin_id)
        count = 0
        for dev in self._devices.values():
            if dev.source != src or dev.id_origin in seen:
                continue
            dev.missed_scans += 1
            if dev.online and dev.missed_scans >= OFFLINE_AFTER_MISSED_SCANS:
                dev.online = False
                count += 1
        if count:
            self._save_offline_devices()
        return count

    # ── Persistance des appareils hors ligne ──────────

    def _save_offline_devices(self) -> None:
        """Sauvegarde les appareils hors ligne pour les restaurer au demarrage."""
        if not self._state_path:
            return
        offline = []
        for dev in self._devices.values():
            if dev.online:
                continue
            data = dev.to_dict()
            data["missed_scans"] = dev.missed_scans
            offline.append(data)
        try:
            self._state_path.parent.mkdir(parents=True, exist_ok=True)
            tmp = self._state_path.with_name(self._state_path.name + ".tmp")
            tmp.write_text(
                json.dumps({"devices": offline}, ensure_ascii=False, indent=2),
                encoding="utf-8",
            )
            tmp.replace(self._state_path)
        except Exception as e:
            log.warning("HomeGraph save error: %s", e)

    def _load_offline_devices(self) -> None:
        """Restaure au demarrage les appareils sauvegardes hors ligne."""
        if not self._state_path or not self._state_path.exists():
            return
        try:
            raw = json.loads(self._state_path.read_text(encoding="utf-8"))
        except Exception as e:
            log.warning("HomeGraph load error: %s", e)
            return
        restored = 0
        for data in raw.get("devices", []):
            if not isinstance(data, dict):
                continue
            try:
                src = DeviceSource(data.get("source", "other"))
            except ValueError:
                src = DeviceSource.OTHER
            try:
                dtype = DeviceType(data.get("type", "unknown"))
            except ValueError:
                dtype = DeviceType.UNKNOWN
            caps = set()
            for c in data.get("capabilities", []) or []:
                try:
                    caps.add(Capability(c))
                except ValueError:
                    pass
            id_exo = data.get("id_exo") or f"{src.value}_{uuid.uuid4().hex[:8]}"
            id_origin = (data.get("id_origin") or data.get("mac")
                         or data.get("ip") or id_exo)
            try:
                missed = int(data.get("missed_scans", 0) or 0)
            except (TypeError, ValueError):
                missed = 0
            dev = Device(
                id_exo=id_exo,
                id_origin=id_origin,
                source=src,
                type=dtype,
                name=data.get("name") or id_origin,
                room_id=data.get("room_id", ""),
                capabilities=caps,
                state=dict(data.get("state") or {}),
                ip=data.get("ip", ""),
                mac=data.get("mac", ""),
                vendor=data.get("vendor", ""),
                ha_entity=data.get("ha_entity", ""),
                parent_id=data.get("parent_id", ""),
                integration=str(data.get("integration") or "").strip().lower(),
                last_seen=data.get("last_seen") or time.time(),
                online=False,
                missed_scans=max(missed, OFFLINE_AFTER_MISSED_SCANS),
            )
            self._devices[id_exo] = dev
            restored += 1
        if restored:
            log.info("Restored %d offline devices from %s", restored, self._state_path)

    def merge_links(self, links: list[dict]) -> int:
        """Merge network links into the HomeGraph."""
        count = 0
        for raw in links:
            from_id = raw.get("from_id", "")
            to_id = raw.get("to_id", "")
            if not from_id or not to_id:
                continue
            try:
                lt = LinkType(raw.get("type", "unknown"))
            except ValueError:
                lt = LinkType.UNKNOWN

            # Avoid duplicates
            exists = any(
                lnk.from_id == from_id and lnk.to_id == to_id
                for lnk in self._links
            )
            if not exists:
                self._links.append(Link(from_id=from_id, to_id=to_id, type=lt))
                count += 1
        return count

    def merge_rooms(self, rooms: list[dict]) -> int:
        """Merge rooms from connectors."""
        count = 0
        for raw in rooms:
            rid = raw.get("id", "")
            name = raw.get("name", "")
            if not rid:
                continue
            if rid not in self._rooms:
                self._rooms[rid] = Room(id=rid, name=name)
                count += 1
            else:
                self._rooms[rid].name = name or self._rooms[rid].name
        return count

    # ── Connector communication ─────────────────────

    async def _query_connector(self, name: str, action: str,
                                params: dict | None = None,
                                timeout: float = CONNECTOR_TIMEOUT) -> dict | None:
        """Send action to a connector and return the response."""
        url = self._connector_urls.get(name)
        if not url:
            return None
        try:
            async with websockets.connect(
                url, open_timeout=CONNECTOR_TIMEOUT
            ) as ws:
                # Consume ready message
                await asyncio.wait_for(ws.recv(), timeout=5)
                msg = {"action": action}
                if params:
                    msg["params"] = params
                await ws.send(json.dumps(msg))
                raw = await asyncio.wait_for(ws.recv(), timeout=timeout)
                return json.loads(raw)
        except Exception as e:
            log.warning("Connector %s (%s) unreachable: %s", name, action, e)
            return None

    async def refresh_all(self) -> dict:
        """Refresh from all connectors in parallel."""
        results = {}
        connectors = ["domotic", "camera", "samsung", "echo"]

        tasks = [self._query_connector(c, "list_devices") for c in connectors]
        responses = await asyncio.gather(*tasks, return_exceptions=True)

        for name, resp in zip(connectors, responses):
            if isinstance(resp, Exception) or resp is None:
                results[name] = {"status": "unreachable"}
                continue
            if resp.get("ok"):
                devices = resp.get("data", {}).get("devices", [])
                rooms = resp.get("data", {}).get("rooms", [])
                # Rooms avant devices : merge_devices range chaque appareil
                # dans sa room (device_ids) des que la room existe.
                if rooms:
                    self.merge_rooms(rooms)
                merged = self.merge_devices(name, devices)
                if name == "domotic" and devices:
                    self.prune_missing_ha(devices)
                results[name] = {"status": "ok", "merged": merged}
            else:
                results[name] = {"status": "error", "msg": resp.get("error", "")}

        # Network scan — NetworkMap renvoie {"devices": [...], "topology": {"nodes": [...], "links": [...]}}
        net_resp = await self._query_connector("network", "scan",
                                               timeout=NETWORK_SCAN_TIMEOUT)
        if net_resp and net_resp.get("ok"):
            data = net_resp.get("data") or {}
            nodes = data.get("devices") or data.get("nodes") or []
            topo = data.get("topology") or {}
            links = topo.get("links") or data.get("links") or []
            merged = self.merge_devices("network", nodes)
            self.mark_missing_offline("network", nodes)
            self.merge_links(links)
            results["network"] = {"status": "ok", "nodes": merged}
        else:
            results["network"] = {"status": "unreachable"}

        self.sync_ha_links()
        self._refresh_parent_links()
        self._apply_room_overrides()
        await self.refresh_ha_scenes()
        log.info("Refresh complete: %d devices, %d rooms, %d links",
                 len(self._devices), len(self._rooms), len(self._links))
        return results

    async def apply_command(self, id_exo: str, command: str,
                             params: dict | None = None) -> dict:
        """Send a command to a device via its connector."""
        dev = self._devices.get(id_exo)
        if not dev:
            return {"ok": False, "error": f"Device not found: {id_exo}"}

        connector, target_origin, ha_ref = self._resolve_target(dev)

        payload: dict = {"device_id": target_origin, "command": command}
        if params:
            payload.update(params)
            payload["params"] = dict(params)

        resp = await self._query_connector(connector, "apply_command", payload)
        if resp and resp.get("ok"):
            # Update local state (connecteurs : state a la racine ou sous data)
            new_state = ((resp.get("data") or {}).get("state")
                         or resp.get("state") or {})
            if new_state:
                self._store_state(dev, new_state)
                if ha_ref and ha_ref != dev.id_origin:
                    ha_dev = self._devices_by_origin(ha_ref)
                    if ha_dev is not None:
                        self._store_state(ha_dev, new_state)
                asyncio.get_running_loop().create_task(
                    self._events.on_event(id_exo, dev.state)
                )
            return {"ok": True, "state": dev.state}
        if not resp:
            return {"ok": False, "error": "Unreachable"}
        result = {"ok": False, "error": resp.get("error", "Command failed")}
        if resp.get("state") is not None:
            result["state"] = resp["state"]
        return result


# ═══════════════════════════════════════════════════════
#  WebSocket Handler
# ═══════════════════════════════════════════════════════

async def handle_client(ws, hg: HomeGraphManager) -> None:
    await ws.send(json.dumps({
        "type": "ready", "service": "homegraph", "version": "v2"
    }))
    try:
        async for raw in ws:
            if not isinstance(raw, str):
                continue
            try:
                msg = json.loads(raw)
            except (ValueError, TypeError) as e:
                log.warning("homegraph: invalid JSON dropped (%s): %.80s", e, raw)
                continue
            action = msg.get("action", msg.get("type", ""))
            params = msg.get("params", {})

            if action == "ping":
                await ws.send(json.dumps({"type": "pong"}))
                continue

            if action == "list_devices":
                data = hg.list_devices()
                await ws.send(json.dumps({"ok": True, "data": {"devices": data, "count": len(data)}}))

            elif action == "list_devices_by_room":
                data = hg.list_devices_by_room(params.get("room_id", ""))
                await ws.send(json.dumps({"ok": True, "data": {"devices": data}}))

            elif action == "list_rooms":
                data = hg.list_rooms()
                await ws.send(json.dumps({"ok": True, "data": {"rooms": data}}))

            elif action == "get_device":
                dev = hg.get_device(params.get("id_exo", ""))
                if dev:
                    await ws.send(json.dumps({"ok": True, "data": dev}))
                else:
                    await ws.send(json.dumps({"ok": False, "error": "Appareil introuvable"}))

            elif action == "find_device":
                name = params.get("name", "")
                dtype = params.get("type", "")
                if name:
                    results = hg.find_device_by_name(name)
                elif dtype:
                    results = hg.find_devices_by_type(dtype)
                else:
                    results = []
                await ws.send(json.dumps({"ok": True, "data": {"devices": results}}))

            elif action == "update_state":
                ok = hg.update_device_state(params.get("id_exo", ""), params.get("state", {}))
                await ws.send(json.dumps({"ok": ok}))

            elif action == "apply_command":
                result = await hg.apply_command(
                    params.get("id_exo", ""),
                    params.get("command", ""),
                    params.get("params"),
                )
                await ws.send(json.dumps(result))

            elif action == "refresh_all":
                result = await hg.refresh_all()
                await ws.send(json.dumps({"ok": True, "data": result}))

            elif action == "add_room":
                room = hg.add_room(params.get("id", ""), params.get("name", ""))
                await ws.send(json.dumps({"ok": True, "data": room}))

            elif action == "assign_room":
                id_exo = params.get("id_exo", "")
                room_id = params.get("room_id", "")
                ok = hg.set_device_room(id_exo, room_id)
                payload: dict = {"ok": ok}
                if ok:
                    payload["data"] = {"assigned": True, "id_exo": id_exo, "room_id": room_id}
                else:
                    payload["error"] = "Appareil ou piece introuvable"
                await ws.send(json.dumps(payload))

            elif action == "get_network_links":
                links = hg.get_network_links()
                await ws.send(json.dumps({"ok": True, "data": {"links": links}}))

            elif action == "domotic_action":
                # Agent integration: unified action endpoint
                target = params.get("target", "")
                cmd = params.get("command", params.get("action", ""))
                cmd_params = params.get("params", {})

                # Resolve target: could be id_exo, name, or room
                devices = []
                if target in hg._devices:
                    devices = [target]
                else:
                    found = hg.find_device_by_name(target)
                    devices = [d["id_exo"] for d in found]

                results = []
                for did in devices:
                    r = await hg.apply_command(did, cmd, cmd_params)
                    results.append({"device": did, **r})
                await ws.send(json.dumps({
                    "ok": len(results) > 0,
                    "data": {"results": results, "count": len(results)},
                }))

            elif action == "domotic_query":
                # Agent integration: query devices by natural language fragments
                query = params.get("query", "")
                results = hg.find_device_by_name(query)
                if not results:
                    results = hg.find_devices_by_type(query)
                await ws.send(json.dumps({
                    "ok": True,
                    "data": {"devices": results, "count": len(results)},
                }))

            # ── v2 actions ──────────────────────────────

            elif action == "refresh_device":
                result = await hg.refresh_device(params.get("id_exo", ""))
                await ws.send(json.dumps(result))

            elif action == "list_ha_links":
                await ws.send(json.dumps({
                    "ok": True,
                    "data": {"links": hg.get_ha_links()},
                }))

            elif action == "link_ha_entity":
                added = hg.register_ha_link(
                    mac=params.get("mac", ""),
                    ip=params.get("ip", ""),
                    entity_id=params.get("entity_id", ""),
                )
                synced = hg.sync_ha_links() if added else 0
                await ws.send(json.dumps({
                    "ok": added > 0,
                    "data": {
                        "added": added,
                        "synced": synced,
                        "links": hg.get_ha_links(),
                    },
                }))

            elif action == "list_by_type":
                data = hg.list_devices_by_type(params.get("type", ""))
                await ws.send(json.dumps({"ok": True, "data": {"devices": data}}))

            elif action == "get_capabilities":
                caps = hg.get_capabilities(params.get("id_exo", ""))
                if caps is not None:
                    await ws.send(json.dumps({"ok": True, "data": caps}))
                else:
                    await ws.send(json.dumps({"ok": False, "error": "Appareil introuvable"}))

            elif action == "get_vendor":
                vendor = hg.get_vendor(params.get("id_exo", ""))
                if vendor is not None:
                    await ws.send(json.dumps({"ok": True, "data": {"vendor": vendor}}))
                else:
                    await ws.send(json.dumps({"ok": False, "error": "Appareil introuvable"}))

            elif action == "list_scenarios":
                data = hg.list_scenarios()
                await ws.send(json.dumps({"ok": True, "data": {"scenarios": data}}))

            elif action == "run_scenario":
                result = await hg.run_scenario(
                    params.get("name", ""),
                    params.get("devices"),
                )
                await ws.send(json.dumps({"ok": True, "data": result}))

            elif action == "discovery":
                result = await hg.run_discovery()
                await ws.send(json.dumps({"ok": True, "data": result}))

            elif action == "network_scan":
                result = await hg.run_network_scan()
                await ws.send(json.dumps(result, default=str))

            elif action == "network_topology":
                data = hg.get_network_topology()
                await ws.send(json.dumps({"ok": True, "data": data}))

            elif action == "cache_stats":
                await ws.send(json.dumps({"ok": True, "data": hg.get_cache_stats()}))

            elif action == "event_stats":
                await ws.send(json.dumps({"ok": True, "data": hg.get_event_stats()}))

            elif action == "capabilities":
                await ws.send(json.dumps({"ok": True, "data": hg.capabilities()}))

            elif action == "metadata":
                await ws.send(json.dumps({"ok": True, "data": hg.metadata()}))

            elif action == "gui_state":
                # Composite action for GUI: returns devices + rooms + scenarios.
                # params.refresh=true (bouton rafraichir) force un refresh_all avant la reponse.
                if params.get("refresh"):
                    try:
                        await hg.refresh_all()
                    except Exception as e:
                        log.warning("gui_state: refresh_all echoue : %s", e)
                await ws.send(json.dumps({
                    "ok": True,
                    "data": {
                        "devices": hg.list_gui_devices(),
                        "rooms": hg.list_rooms(),
                        "scenarios": hg.list_scenarios(),
                    },
                }))

            else:
                await ws.send(json.dumps({"ok": False, "error": f"Unknown action: {action}"}))

    except websockets.exceptions.ConnectionClosed:
        pass
    except Exception as e:
        log.error("Handler error: %s", e)


async def startup_refresh(hg: HomeGraphManager, delay_s: float = 2.0) -> None:
    """Rafraichit le graphe au demarrage de HomeGraph (connecteurs + scan reseau)."""
    if delay_s:
        await asyncio.sleep(delay_s)
    try:
        result = await hg.refresh_all()
        summary = {name: info.get("status", "?") for name, info in result.items()}
        log.info("Startup refresh termine : %s (%d appareils, %d pieces, %d liens)",
                 summary, len(hg._devices), len(hg._rooms), len(hg._links))
    except Exception as e:
        log.warning("Startup refresh echoue : %s", e)


async def _ha_subscribe_states(ws, token: str) -> None:
    """Authentifie une connexion WS HA et s'abonne a state_changed."""
    async for raw in ws:
        msg = json.loads(raw)
        mtype = msg.get("type")
        if mtype == "auth_required":
            await ws.send(json.dumps({"type": "auth", "access_token": token}))
        elif mtype == "auth_ok":
            break
        elif mtype == "auth_invalid":
            raise RuntimeError("authentification HA refusee")
    await ws.send(json.dumps({
        "id": 1, "type": "subscribe_events", "event_type": "state_changed",
    }))
    async for raw in ws:
        msg = json.loads(raw)
        if msg.get("id") == 1 and msg.get("type") == "result":
            if not msg.get("success"):
                raise RuntimeError(f"abonnement state_changed refuse: {msg.get('error')}")
            return


async def resync_ha_states_from_domotic(hg: HomeGraphManager) -> None:
    """Rattrape les etats HA via domotic (sans scan reseau)."""
    resp = await hg._query_connector("domotic", "list_devices")
    if not resp or not resp.get("ok"):
        return
    devices = (resp.get("data") or {}).get("devices", [])
    if not devices:
        return
    merged = hg.merge_devices("domotic", devices)
    hg.sync_ha_links()
    log.info("HA event sync: rattrapage domotic (%d appareils)", merged)


async def ha_event_sync_loop(hg: HomeGraphManager,
                             reconnect_delay: float = HA_RECONNECT_DELAY) -> None:
    """Synchronise les etats HomeGraph depuis les evenements Home Assistant.

    Ecoute state_changed via le websocket HA. A chaque (re)connexion, un
    rattrapage via domotic couvre les changements manques pendant une coupure.
    """
    while True:
        base = (os.getenv("EXO_HA_URL") or os.getenv("HA_URL") or "").rstrip("/")
        token = os.getenv("EXO_HA_TOKEN") or os.getenv("HA_TOKEN") or ""
        if not (base and token):
            log.info("HA event sync: Home Assistant non configure, synchro auto desactivee")
            return
        ws_url = base.replace("https://", "wss://").replace("http://", "ws://") + "/api/websocket"
        try:
            async with websockets.connect(ws_url, ping_interval=20, ping_timeout=20,
                                          max_size=None) as ws:
                await _ha_subscribe_states(ws, token)
                log.info("HA event sync: abonne aux evenements state_changed")
                await resync_ha_states_from_domotic(hg)
                async for raw in ws:
                    msg = json.loads(raw)
                    if msg.get("type") != "event":
                        continue
                    data = (msg.get("event") or {}).get("data") or {}
                    entity_id = data.get("entity_id")
                    if entity_id:
                        hg.apply_ha_state_event(entity_id, data.get("new_state"))
        except asyncio.CancelledError:
            raise
        except Exception as e:
            log.warning("HA event sync: %s (reconnexion dans %.0fs)", e, reconnect_delay)
        await asyncio.sleep(reconnect_delay)


async def main() -> None:
    import argparse
    parser = argparse.ArgumentParser(description="EXO HomeGraph Manager")
    parser.add_argument("--host", default="localhost")
    parser.add_argument("--port", type=int, default=PORT)
    args = parser.parse_args()

    ensure_single_instance(args.port, "homegraph")
    _v9 = init_v9("homegraph", args.port)

    state_path = os.getenv("EXO_HOMEGRAPH_STATE_FILE", str(DEFAULT_STATE_PATH))
    hg = HomeGraphManager(state_path=state_path)

    server = await websockets.serve(
        lambda ws: handle_client(ws, hg),
        args.host, args.port,
        ping_interval=None, ping_timeout=None,
    )
    log.info("HomeGraph running on ws://%s:%d", args.host, args.port)
    # Premier chargement en arriere-plan : la liste des appareils est prete peu apres le demarrage.
    asyncio.create_task(startup_refresh(hg))
    asyncio.create_task(ha_event_sync_loop(hg))
    await asyncio.Future()


if __name__ == "__main__":
    asyncio.run(main())
