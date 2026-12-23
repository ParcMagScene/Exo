#!/usr/bin/env python3
"""Tests unitaires — HomeGraphManager + Domotique v2."""

import asyncio
import json
import sys
from pathlib import Path

import pytest

from domotique.models import Device, Room, Link, DeviceSource, DeviceType, Capability, LinkType


# ═══════════════════════════════════════════════════════
#  Tests Models
# ═══════════════════════════════════════════════════════

class TestDevice:
    def test_to_dict_basic(self):
        d = Device(
            id_exo="light_1",
            id_origin="hue:123",
            source=DeviceSource.HUE,
            type=DeviceType.LIGHT,
            name="Lampe salon",
            capabilities=[Capability.ON_OFF, Capability.BRIGHTNESS],
        )
        out = d.to_dict()
        assert out["id_exo"] == "light_1"
        assert out["source"] == "hue"
        assert out["type"] == "light"
        assert "on_off" in out["capabilities"]
        assert "brightness" in out["capabilities"]

    def test_to_dict_with_state(self):
        d = Device(
            id_exo="tv_1",
            id_origin="samsung:456",
            source=DeviceSource.SAMSUNG,
            type=DeviceType.TV,
            name="TV Salon",
            state={"on": True, "volume": 30},
        )
        out = d.to_dict()
        assert out["state"]["on"] is True
        assert out["state"]["volume"] == 30

    def test_default_values(self):
        d = Device(
            id_exo="x",
            id_origin="y",
            source=DeviceSource.OTHER,
            type=DeviceType.UNKNOWN,
            name="Test",
        )
        assert d.room_id == ""
        assert d.capabilities == set()
        assert d.state == {}
        assert d.online is True


class TestRoom:
    def test_to_dict(self):
        r = Room(id="salon", name="Salon", device_ids=["light_1", "tv_1"])
        out = r.to_dict()
        assert out["id"] == "salon"
        assert out["name"] == "Salon"
        assert len(out["device_ids"]) == 2


class TestLink:
    def test_to_dict(self):
        lk = Link(from_id="device_a", to_id="router", type=LinkType.WIFI)
        out = lk.to_dict()
        assert out["from_id"] == "device_a"
        assert out["to_id"] == "router"
        assert out["type"] == "wifi"


# ═══════════════════════════════════════════════════════
#  Tests HomeGraphManager
# ═══════════════════════════════════════════════════════

from domotique.homegraph_server import HomeGraphManager


class TestHomeGraphManager:
    def setup_method(self):
        self.hg = HomeGraphManager()

    def test_connector_default_urls_use_ipv4(self, monkeypatch):
        # Avec "localhost", Windows essaie ::1 puis perd ~2 s par commande.
        for var in ("EXO_DOMOTIC_URL", "EXO_CAMERA_URL", "EXO_SAMSUNG_URL",
                    "EXO_ECHO_URL", "EXO_NETWORK_URL"):
            monkeypatch.delenv(var, raising=False)
        hg = HomeGraphManager()
        assert all(url.startswith("ws://127.0.0.1:")
                   for url in hg._connector_urls.values())

    def test_merge_devices(self):
        devices = [
            {
                "id_origin": "hue:1",
                "source": "hue",
                "type": "light",
                "name": "Lampe bureau",
                "capabilities": ["on_off", "brightness"],
                "state": {"on": True},
            },
            {
                "id_origin": "tapo:2",
                "source": "tapo",
                "type": "plug",
                "name": "Prise salon",
                "capabilities": ["on_off"],
                "state": {"on": False},
            },
        ]
        self.hg.merge_devices("hue", devices[:1])
        self.hg.merge_devices("tapo", devices[1:])
        assert len(self.hg.list_devices()) == 2

    def test_merge_rooms(self):
        rooms = [
            {"id": "salon", "name": "Salon"},
            {"id": "bureau", "name": "Bureau"},
        ]
        self.hg.merge_rooms(rooms)
        assert len(self.hg.list_rooms()) == 2

    def test_assign_device_to_room(self):
        self.hg.merge_devices("hue", [
            {"id_origin": "hue:1", "source": "hue", "type": "light",
             "name": "L1", "capabilities": [], "state": {}},
        ])
        self.hg.add_room("salon", "Salon")
        devs = self.hg.list_devices()
        assert len(devs) == 1
        dev_id = devs[0]["id_exo"]
        self.hg.assign_device_to_room(dev_id, "salon")
        rooms = self.hg.list_rooms()
        assert dev_id in rooms[0]["device_ids"]

    def test_find_device_by_name(self):
        self.hg.merge_devices("samsung", [
            {"id_origin": "samsung:tv1", "source": "samsung", "type": "tv",
             "name": "TV Salon", "capabilities": ["on_off"], "state": {}},
        ])
        result = self.hg.find_device_by_name("tv salon")
        assert isinstance(result, list)
        assert len(result) >= 1
        assert result[0]["name"] == "TV Salon"

    def test_find_device_by_name_not_found(self):
        result = self.hg.find_device_by_name("inexistant")
        assert result == []

    def test_find_devices_by_type(self):
        self.hg.merge_devices("hue", [
            {"id_origin": "hue:1", "source": "hue", "type": "light",
             "name": "L1", "capabilities": [], "state": {}},
            {"id_origin": "hue:2", "source": "hue", "type": "light",
             "name": "L2", "capabilities": [], "state": {}},
        ])
        self.hg.merge_devices("samsung", [
            {"id_origin": "samsung:tv1", "source": "samsung", "type": "tv",
             "name": "TV", "capabilities": [], "state": {}},
        ])
        lights = self.hg.find_devices_by_type("light")
        assert len(lights) == 2

    def test_update_device_state(self):
        self.hg.merge_devices("hue", [
            {"id_origin": "hue:1", "source": "hue", "type": "light",
             "name": "L1", "capabilities": [], "state": {"on": False}},
        ])
        devs = self.hg.list_devices()
        dev_id = devs[0]["id_exo"]
        ok = self.hg.update_device_state(dev_id, {"on": True, "brightness": 80})
        assert ok is True
        dev = self.hg.get_device(dev_id)
        assert dev["state"]["on"] is True
        assert dev["state"]["brightness"] == 80

    def test_update_device_state_not_found(self):
        ok = self.hg.update_device_state("nonexistent", {"on": True})
        assert ok is False

    def test_list_devices_by_room(self):
        self.hg.merge_devices("hue", [
            {"id_origin": "hue:1", "source": "hue", "type": "light",
             "name": "L1", "capabilities": [], "state": {}},
            {"id_origin": "hue:2", "source": "hue", "type": "light",
             "name": "L2", "capabilities": [], "state": {}},
        ])
        self.hg.add_room("salon", "Salon")
        devs = self.hg.list_devices()
        self.hg.assign_device_to_room(devs[0]["id_exo"], "salon")
        salon_devs = self.hg.list_devices_by_room("salon")
        assert len(salon_devs) == 1

    def test_missing_network_device_stays_displayed_offline(self):
        devices = [
            {"mac": "AA:BB:CC:DD:EE:01", "ip": "192.168.1.10", "source": "arp",
             "type": "plug", "name": "Prise 1", "vendor": "TP-Link", "online": True},
            {"mac": "AA:BB:CC:DD:EE:02", "ip": "192.168.1.11", "source": "arp",
             "type": "plug", "name": "Prise 2", "vendor": "TP-Link", "online": True},
        ]
        self.hg.merge_devices("network", devices)
        # Premier scan incomplet : la prise absente reste en ligne.
        merged = self.hg.merge_devices("network", devices[:1])
        assert merged == 1
        assert self.hg.mark_missing_offline("network", devices[:1]) == 0
        by_name = {d["name"]: d for d in self.hg.list_devices()}
        assert by_name["Prise 2"]["online"] is True

        # Deuxième scan consécutif sans la prise : elle passe hors ligne.
        offline = self.hg.mark_missing_offline("network", devices[:1])
        assert offline == 1

        by_name = {d["name"]: d for d in self.hg.list_devices()}
        assert "Prise 2" in by_name
        assert by_name["Prise 1"]["online"] is True
        assert by_name["Prise 2"]["online"] is False
        for d in by_name.values():
            assert d["type"] == "plug"
            assert d["vendor"] == "TP-Link"
            assert d["mac"].startswith("AA:BB:CC")
            assert d["ip"].startswith("192.168.1.")

        # Retour en ligne au scan suivant.
        self.hg.merge_devices("network", devices)
        by_name = {d["name"]: d for d in self.hg.list_devices()}
        assert by_name["Prise 2"]["online"] is True

    @pytest.mark.asyncio
    async def test_refresh_all_marks_missing_network_device_offline(self):
        devices = [
            {"mac": "AA:BB:CC:DD:EE:01", "ip": "192.168.1.10", "source": "arp",
             "type": "plug", "name": "Prise 1", "online": True},
            {"mac": "AA:BB:CC:DD:EE:02", "ip": "192.168.1.11", "source": "arp",
             "type": "plug", "name": "Prise 2", "online": True},
        ]
        self.hg.merge_devices("network", devices)

        async def fake_query(name, action, params=None, timeout=0):
            if name == "network" and action == "scan":
                return {"ok": True, "data": {"devices": devices[:1], "topology": {"links": []}}}
            return None

        self.hg._query_connector = fake_query
        # Un premier refresh incomplet : la prise absente reste en ligne.
        await self.hg.refresh_all()
        by_name = {d["name"]: d for d in self.hg.list_devices()}
        assert by_name["Prise 2"]["online"] is True

        # Deuxième refresh consécutif sans la prise : elle passe hors ligne.
        await self.hg.refresh_all()
        by_name = {d["name"]: d for d in self.hg.list_devices()}
        assert by_name["Prise 1"]["online"] is True
        assert by_name["Prise 2"]["online"] is False

    def test_online_device_needs_consecutive_missed_scans(self):
        devices = [
            {"mac": "AA:BB:CC:DD:EE:01", "ip": "192.168.1.10", "source": "arp",
             "type": "plug", "name": "Prise 1", "online": True},
            {"mac": "AA:BB:CC:DD:EE:02", "ip": "192.168.1.11", "source": "arp",
             "type": "plug", "name": "Prise 2", "online": True},
        ]
        self.hg.merge_devices("network", devices)

        # Un seul scan sans la prise : elle reste en ligne.
        self.hg.mark_missing_offline("network", devices[:1])
        by_name = {d["name"]: d for d in self.hg.list_devices()}
        assert by_name["Prise 2"]["online"] is True

        # Scan suivant où la prise est revue : le compteur repart à zéro.
        self.hg.merge_devices("network", devices)
        self.hg.mark_missing_offline("network", devices[:1])
        by_name = {d["name"]: d for d in self.hg.list_devices()}
        assert by_name["Prise 2"]["online"] is True

        # Deux scans consécutifs sans elle : elle passe hors ligne.
        self.hg.mark_missing_offline("network", devices[:1])
        by_name = {d["name"]: d for d in self.hg.list_devices()}
        assert by_name["Prise 2"]["online"] is False

        # Elle réapparaît : retour en ligne.
        self.hg.merge_devices("network", devices)
        by_name = {d["name"]: d for d in self.hg.list_devices()}
        assert by_name["Prise 2"]["online"] is True
        assert self.hg._devices[by_name["Prise 2"]["id_exo"]].missed_scans == 0

    def test_offline_devices_saved_and_restored_at_startup(self, tmp_path):
        import json
        state_file = tmp_path / "homegraph_state.json"
        hg = HomeGraphManager(state_path=state_file)
        devices = [
            {"mac": "AA:BB:CC:DD:EE:01", "ip": "192.168.1.10", "source": "arp",
             "type": "shutter", "name": "Somfy box", "vendor": "Espressif Inc.",
             "online": True},
            {"mac": "AA:BB:CC:DD:EE:02", "ip": "192.168.1.11", "source": "arp",
             "type": "litter", "name": "Litière Titus", "vendor": "Espressif Inc.",
             "online": True},
        ]
        hg.merge_devices("network", devices)

        # Un seul scan manqué : l'appareil reste en ligne, rien hors ligne à sauver.
        hg.mark_missing_offline("network", devices[:1])
        if state_file.exists():
            assert json.loads(state_file.read_text(encoding="utf-8"))["devices"] == []

        # Deuxième scan manqué : l'appareil passe hors ligne et est sauvegardé.
        hg.mark_missing_offline("network", devices[:1])
        saved = json.loads(state_file.read_text(encoding="utf-8"))
        assert [d["name"] for d in saved["devices"]] == ["Litière Titus"]

        # Redémarrage simulé : l'appareil hors ligne est restauré avec ses champs.
        hg2 = HomeGraphManager(state_path=state_file)
        restored = hg2.list_devices()
        assert len(restored) == 1
        dev = restored[0]
        assert dev["name"] == "Litière Titus"
        assert dev["online"] is False
        assert dev["type"] == "litter"
        assert dev["vendor"] == "Espressif Inc."
        assert dev["mac"] == "AA:BB:CC:DD:EE:02"
        assert dev["ip"] == "192.168.1.11"
        assert dev["source"] == "network"

        # L'appareil revient : il repasse en ligne et sort du fichier hors ligne.
        hg2.merge_devices("network", devices)
        by_name = {d["name"]: d for d in hg2.list_devices()}
        assert by_name["Litière Titus"]["online"] is True
        saved = json.loads(state_file.read_text(encoding="utf-8"))
        assert saved["devices"] == []

    @pytest.mark.asyncio
    async def test_startup_refresh_keeps_restored_offline_device(self, tmp_path):
        from domotique.homegraph_server import startup_refresh
        state_file = tmp_path / "homegraph_state.json"
        devices = [
            {"mac": "AA:BB:CC:DD:EE:01", "ip": "192.168.1.10", "source": "arp",
             "type": "plug", "name": "Prise 1", "online": True},
            {"mac": "AA:BB:CC:DD:EE:02", "ip": "192.168.1.11", "source": "arp",
             "type": "litter", "name": "Litière Titus", "online": True},
        ]
        hg = HomeGraphManager(state_path=state_file)
        hg.merge_devices("network", devices)
        hg.mark_missing_offline("network", devices[:1])
        hg.mark_missing_offline("network", devices[:1])

        # Au redemarrage, le scan reseau ne voit que la Prise 1.
        hg2 = HomeGraphManager(state_path=state_file)

        async def fake_query(connector, action, params=None, timeout=None):
            if connector == "network" and action == "scan":
                return {"ok": True, "data": {"devices": devices[:1], "topology": {"links": []}}}
            return None

        hg2._query_connector = fake_query
        await startup_refresh(hg2, delay_s=0)

        by_name = {d["name"]: d for d in hg2.list_devices()}
        assert "Litière Titus" in by_name
        assert by_name["Litière Titus"]["online"] is False
        assert by_name["Prise 1"]["online"] is True

    def test_merge_links(self):
        links = [
            {"from_id": "dev1", "to_id": "router", "type": "wifi"},
            {"from_id": "dev2", "to_id": "router", "type": "eth"},
        ]
        self.hg.merge_links(links)
        net = self.hg.get_network_links()
        assert len(net) == 2


# ═══════════════════════════════════════════════════════
#  Tests SamsungService
# ═══════════════════════════════════════════════════════

from domotique.samsung_service import SamsungService


class TestSamsungService:
    def setup_method(self):
        self.svc = SamsungService()

    def test_not_configured(self):
        assert self.svc.configured is False

    @pytest.mark.asyncio
    async def test_list_devices_empty(self):
        devices = await self.svc.list_devices()
        assert isinstance(devices, list)

    @pytest.mark.asyncio
    async def test_home_assistant_fallback(self, monkeypatch, tmp_path):
        import domotique.samsung_service as samsung_module

        cfg = tmp_path / "samsung_devices.json"
        cfg.write_text(json.dumps({"devices": [
            {"entity_id": "media_player.tv1",
             "name": "TV Salon", "type": "tv"},
            {"entity_id": "media_player.bar1",
             "name": "Barre Salon", "type": "soundbar"},
        ]}), encoding="utf-8")
        monkeypatch.setattr(samsung_module, "SAMSUNG_DEVICES_FILE", cfg)
        monkeypatch.setenv("EXO_HA_URL", "http://ha.test:8123")
        monkeypatch.setenv("EXO_HA_TOKEN", "test-token")
        monkeypatch.delenv("EXO_SMARTTHINGS_TOKEN", raising=False)
        monkeypatch.delenv("HA_URL", raising=False)
        monkeypatch.delenv("HA_TOKEN", raising=False)

        svc = SamsungService()
        assert svc.configured is True
        assert svc.backend == "home_assistant"

        tv_state = {
            "entity_id": "media_player.tv1",
            "state": "on",
            "attributes": {
                "volume_level": 0.35,
                "is_volume_muted": False,
                "source": "HDMI1",
            },
        }
        bar_state = {
            "entity_id": "media_player.bar1",
            "state": "unavailable",
            "attributes": {},
        }
        responses = {"states": [tv_state, bar_state], "single": tv_state}
        calls = []

        async def fake_request(method, endpoint, data=None):
            calls.append((method, endpoint, data))
            if method == "GET" and endpoint == "states":
                return responses["states"]
            if method == "GET" and endpoint == "states/media_player.tv1":
                return responses["single"]
            if method == "POST":
                return []
            return None

        monkeypatch.setattr(svc, "_ha_request", fake_request)

        devices = await svc.list_devices()
        assert len(devices) == 2
        tv = next(d for d in devices if d["id_origin"] == "samsung:tv1")
        assert tv["source"] == "samsung"
        assert tv["type"] == "tv"
        assert tv["online"] is True
        assert tv["state"] == {
            "on": True, "volume": 35, "mute": False, "source": "HDMI1",
        }

        bar = next(d for d in devices if d["id_origin"] == "samsung:bar1")
        assert bar["type"] == "soundbar"
        assert bar["online"] is False

        state = await svc.get_state("samsung:tv1")
        assert state["id_origin"] == "samsung:tv1"
        assert state["state"]["on"] is True
        assert await svc.get_state("samsung:inconnu") is None

        calls.clear()
        result = await svc.set_state("samsung:tv1", {"on": False, "volume": 50})
        assert result["ok"] is True
        assert calls == [
            ("GET", "states/media_player.tv1", None),
            ("POST", "services/media_player/turn_off",
             {"entity_id": "media_player.tv1"}),
            ("POST", "services/media_player/volume_set",
             {"entity_id": "media_player.tv1", "volume_level": 0.5}),
        ]

        calls.clear()
        result = await svc.set_state("samsung:tv1", {"volume": "bad"})
        assert result["ok"] is False
        assert calls == []

        result = await svc.set_state("samsung:inconnu", {"on": True})
        assert result["ok"] is False

        # TV sans support de turn_on : erreur claire, aucune commande envoyee.
        responses["single"] = {
            "entity_id": "media_player.tv1",
            "state": "off",
            "attributes": {"supported_features": 24381},
        }
        calls.clear()
        result = await svc.set_state("samsung:tv1", {"on": True})
        assert result == {
            "ok": False, "error": "Allumage non supporté par l'appareil",
        }
        assert [c for c in calls if c[0] == "POST"] == []

        # TV eteinte : volume refuse au lieu de repondre ok.
        calls.clear()
        result = await svc.set_state("samsung:tv1", {"volume": 30})
        assert result == {"ok": False, "error": "Appareil éteint"}
        assert [c for c in calls if c[0] == "POST"] == []

        # Entite indisponible : commande refusee.
        responses["single"] = bar_state
        calls.clear()
        result = await svc.set_state("samsung:tv1", {"on": False})
        assert result == {"ok": False, "error": "Appareil injoignable"}
        assert [c for c in calls if c[0] == "POST"] == []

        # HA ne repond pas : commande refusee.
        responses["single"] = None
        result = await svc.set_state("samsung:tv1", {"on": False})
        assert result == {"ok": False, "error": "Appareil injoignable"}

        responses["single"] = tv_state

        # Entite absente de HA : retires de la liste et du compteur.
        responses["states"] = [tv_state]
        devices = await svc.list_devices()
        assert [d["id_origin"] for d in devices] == ["samsung:tv1"]
        assert svc.metadata()["devices_count"] == 1

        # HA indisponible : on conserve le dernier etat connu.
        responses["states"] = None
        devices = await svc.list_devices()
        assert [d["id_origin"] for d in devices] == ["samsung:tv1"]

        # Attribut volume invalide : ignore sans planter.
        responses["states"] = [{
            "entity_id": "media_player.tv1",
            "state": "off",
            "attributes": {"volume_level": "bad"},
        }]
        devices = await svc.list_devices()
        assert devices[0]["state"] == {"on": False}


# ═══════════════════════════════════════════════════════
#  Tests EchoService
# ═══════════════════════════════════════════════════════

from domotique.echo_service import EchoService


class TestEchoService:
    def setup_method(self):
        self.svc = EchoService()

    @pytest.mark.asyncio
    async def test_list_devices_empty(self):
        devices = await self.svc.list_devices()
        assert isinstance(devices, list)

    @pytest.mark.asyncio
    async def test_get_state_not_found(self):
        state = await self.svc.get_state("nonexistent")
        assert state is None

    @pytest.mark.asyncio
    async def test_apply_command_unknown(self):
        result = await self.svc.apply_command("echo:x", "unknown_cmd")
        assert result["ok"] is False

    @pytest.mark.asyncio
    async def test_home_assistant_alexa_media(self, monkeypatch, tmp_path):
        import domotique.echo_service as echo_module

        cfg = tmp_path / "echo_devices.json"
        cfg.write_text(json.dumps({"devices": [
            {"id": "AA:BB:CC:DD:EE:01", "name": "Echo Salon", "ip": "192.168.1.12"},
            {"id": "AA:BB:CC:DD:EE:02", "name": "Echo Cuisine", "ip": "192.168.1.13"},
        ]}), encoding="utf-8")
        monkeypatch.setattr(echo_module, "ECHO_DEVICES_FILE", cfg)
        monkeypatch.setenv("EXO_HA_URL", "http://ha.test:8123")
        monkeypatch.setenv("EXO_HA_TOKEN", "test-token")
        monkeypatch.delenv("HA_URL", raising=False)
        monkeypatch.delenv("HA_TOKEN", raising=False)

        svc = EchoService()
        assert svc.configured is True
        assert svc.backend == "home_assistant"

        salon_state = {
            "entity_id": "media_player.echo_salon",
            "state": "in_progress",
            "attributes": {
                "friendly_name": "Echo Salon",
                "volume_level": 0.30,
                "is_volume_muted": False,
            },
        }
        cuisine_state = {
            "entity_id": "media_player.echo_cuisine",
            "state": "unavailable",
            "attributes": {"friendly_name": "Echo Cuisine"},
        }
        responses = {"states": [salon_state, cuisine_state]}
        calls = []

        async def fake_request(method, endpoint, data=None):
            calls.append((method, endpoint, data))
            if method == "GET" and endpoint == "states":
                return responses["states"]
            if method == "POST":
                return []
            return None

        monkeypatch.setattr(svc, "_ha_request", fake_request)

        devices = await svc.list_devices()
        assert len(devices) == 2
        salon = next(d for d in devices if d["id_origin"] == "echo:AA:BB:CC:DD:EE:01")
        assert salon["online"] is True
        assert salon["state"] == {"on": True, "volume": 30, "mute": False}
        cuisine = next(d for d in devices if d["id_origin"] == "echo:AA:BB:CC:DD:EE:02")
        assert cuisine["online"] is False

        state = await svc.get_state("echo:AA:BB:CC:DD:EE:01")
        assert state["state"]["volume"] == 30
        assert await svc.get_state("echo:inconnu") is None

        calls.clear()
        result = await svc.set_state("echo:AA:BB:CC:DD:EE:01", {"volume": 25})
        assert result["ok"] is True
        assert calls == [
            ("GET", "states", None),
            ("POST", "services/media_player/volume_set",
             {"entity_id": "media_player.echo_salon", "volume_level": 0.25}),
        ]

        calls.clear()
        result = await svc.set_state("echo:AA:BB:CC:DD:EE:01", {"mute": True})
        assert result["ok"] is True
        assert calls == [
            ("GET", "states", None),
            ("POST", "services/media_player/volume_mute",
             {"entity_id": "media_player.echo_salon", "is_volume_muted": True}),
        ]

        calls.clear()
        result = await svc.set_state("echo:AA:BB:CC:DD:EE:01", {"volume": "bad"})
        assert result == {"ok": False, "error": "Volume invalide"}
        assert calls == []

        result = await svc.set_state("echo:AA:BB:CC:DD:EE:02", {"volume": 30})
        assert result == {"ok": False, "error": "Appareil injoignable"}

        calls.clear()
        result = await svc.send_tts("echo:AA:BB:CC:DD:EE:01", "Bonjour")
        assert result == {"ok": True, "spoken": "Bonjour"}
        assert calls == [
            ("GET", "states", None),
            ("POST", "notify/alexa_media", {
                "message": "Bonjour",
                "target": ["media_player.echo_salon"],
                "data": {"type": "tts"},
            }),
        ]

        calls.clear()
        result = await svc.send_tts("echo:AA:BB:CC:DD:EE:01", "   ")
        assert result == {"ok": False, "error": "Texte vide"}
        assert calls == []

        result = await svc.send_tts("echo:AA:BB:CC:DD:EE:02", "Bonjour")
        assert result == {"ok": False, "error": "Appareil injoignable"}

        # Entite absente de HA : appareil hors ligne, commande refusee.
        responses["states"] = []
        devices = await svc.list_devices()
        assert all(d["online"] is False for d in devices)
        result = await svc.send_tts("echo:AA:BB:CC:DD:EE:01", "Bonjour")
        assert result == {"ok": False, "error": "Appareil introuvable dans Home Assistant"}

        # HA injoignable.
        responses["states"] = None
        result = await svc.set_state("echo:AA:BB:CC:DD:EE:01", {"volume": 30})
        assert result == {"ok": False, "error": "Home Assistant injoignable"}

    @pytest.mark.asyncio
    async def test_no_home_assistant(self, monkeypatch, tmp_path):
        import domotique.echo_service as echo_module

        cfg = tmp_path / "echo_devices.json"
        cfg.write_text(json.dumps({"devices": [
            {"id": "AA:BB:CC:DD:EE:01", "name": "Echo Salon", "ip": "192.168.1.12"},
        ]}), encoding="utf-8")
        monkeypatch.setattr(echo_module, "ECHO_DEVICES_FILE", cfg)
        for key in ("EXO_HA_URL", "EXO_HA_TOKEN", "HA_URL", "HA_TOKEN"):
            monkeypatch.delenv(key, raising=False)

        svc = EchoService()
        assert svc.configured is False
        assert svc.backend == "stub"
        result = await svc.set_state("echo:AA:BB:CC:DD:EE:01", {"volume": 30})
        assert result == {"ok": False, "error": "Home Assistant non configuré"}
        result = await svc.send_tts("echo:AA:BB:CC:DD:EE:01", "Bonjour")
        assert result == {"ok": False, "error": "Home Assistant non configuré"}


# ═══════════════════════════════════════════════════════
#  Tests NetworkMapService
# ═══════════════════════════════════════════════════════

from network.network_map_service import NetworkMapService


class TestNetworkMapService:
    def setup_method(self):
        self.svc = NetworkMapService()

    def test_list_nodes_empty(self):
        nodes = self.svc.list_nodes()
        assert isinstance(nodes, list)
        assert len(nodes) == 0

    def test_list_links_empty(self):
        links = self.svc.list_links()
        assert isinstance(links, list)

    def test_get_node_not_found(self):
        node = self.svc.get_node_details("FF:FF:FF:FF:FF:FF")
        assert node is None

    def test_vendor_lookup_no_oui(self):
        vendor = self.svc.get_vendor("AA:BB:CC:DD:EE:FF")
        assert vendor == ""

    def test_capabilities(self):
        caps = self.svc.capabilities()
        assert "scan_full" in caps
        assert "scan_fast" in caps
        assert "get_topology" in caps

    def test_metadata(self):
        meta = self.svc.metadata()
        assert meta["name"] == "network_map"
        assert meta["version"] == "v2"

    def test_health_check(self):
        hc = self.svc.health_check()
        assert hc["status"] == "ok"
        assert hc["devices_count"] == 0

    def test_get_topology_empty(self):
        topo = self.svc.get_topology()
        assert "nodes" in topo
        assert "links" in topo

    def test_get_latency_unknown(self):
        lat = self.svc.get_latency("1.2.3.4")
        assert lat is None

    def test_classify_device(self):
        dtype = self.svc.classify_device({"vendor": "Samsung", "type": "unknown"})
        assert dtype == "tv"

    def test_get_metrics(self):
        m = self.svc.get_metrics()
        assert "scans_total" in m
        assert "devices_found" in m

    def test_restart(self):
        result = self.svc.restart()
        assert result["status"] == "restarted"

    def test_export_json(self):
        data = self.svc.export_json()
        import json
        parsed = json.loads(data)
        assert "devices" in parsed
        assert "topology" in parsed


# ═══════════════════════════════════════════════════════
#  Tests NetworkMap v2 — VendorLookup
# ═══════════════════════════════════════════════════════

import tempfile
from network.vendor_lookup import VendorLookup


class TestVendorLookup:
    def test_empty_lookup(self):
        vl = VendorLookup()
        assert vl.lookup("AA:BB:CC:DD:EE:FF") == ""
        assert vl.count == 0

    def test_load_and_lookup(self):
        content = (
            "AA-BB-CC   (hex)   TestVendor Inc.\n"
            "11-22-33   (hex)   Another Corp\n"
        )
        with tempfile.NamedTemporaryFile(mode="w", suffix=".txt", delete=False) as f:
            f.write(content)
            f.flush()
            vl = VendorLookup(f.name)
        assert vl.count == 2
        assert vl.lookup("AA:BB:CC:DD:EE:FF") == "TestVendor Inc."
        assert vl.lookup("11:22:33:44:55:66") == "Another Corp"
        assert vl.lookup("FF:FF:FF:FF:FF:FF") == ""

    def test_lookup_case_insensitive_mac(self):
        content = "AA-BB-CC   (hex)   TestVendor\n"
        with tempfile.NamedTemporaryFile(mode="w", suffix=".txt", delete=False) as f:
            f.write(content)
            f.flush()
            vl = VendorLookup(f.name)
        assert vl.lookup("aa:bb:cc:dd:ee:ff") == "TestVendor"
        assert vl.lookup("AA-BB-CC-DD-EE-FF") == "TestVendor"

    def test_load_missing_file(self):
        vl = VendorLookup("/nonexistent/path/oui.txt")
        assert vl.count == 0

    def test_stats(self):
        vl = VendorLookup()
        s = vl.stats()
        assert s["entries"] == 0
        assert s["loaded"] is False

    def test_lookup_from_config_oui_file(self):
        from pathlib import Path
        oui_path = Path(__file__).resolve().parents[2] / "config" / "oui.txt"
        assert oui_path.is_file()
        vl = VendorLookup(oui_path)
        assert vl.count > 0
        assert vl.lookup("EC:B5:FA:94:86:4B") == "Philips Lighting BV"
        assert vl.lookup("00:00:0C:11:22:33") == "Cisco Systems, Inc"

    def test_manager_vendor_with_config_oui_file(self):
        from pathlib import Path
        oui_path = Path(__file__).resolve().parents[2] / "config" / "oui.txt"
        mgr = NetworkMapManager(oui_path=oui_path)
        assert mgr.health_check()["oui_entries"] > 0
        assert mgr.get_vendor("00:17:88:01:02:03") == "Philips Lighting BV"


# ═══════════════════════════════════════════════════════
#  Tests NetworkMap v2 — DeviceClassifier
# ═══════════════════════════════════════════════════════

from network.device_classifier import DeviceClassifier


class TestDeviceClassifier:
    def setup_method(self):
        self.cls = DeviceClassifier()

    def test_already_classified(self):
        assert self.cls.classify({"type": "tv"}) == "tv"

    def test_unknown_stays_unknown(self):
        assert self.cls.classify({"type": "unknown"}) == "unknown"
        assert self.cls.classify({}) == "unknown"

    def test_classify_by_service_mdns(self):
        dev = {"type": "unknown", "services": ["_hue._tcp"]}
        assert self.cls.classify(dev) == "bridge"

    def test_classify_by_ssdp_manufacturer(self):
        dev = {"type": "unknown", "ssdp_manufacturer": "Samsung TV"}
        assert self.cls.classify(dev) == "tv"

    def test_classify_by_hostname(self):
        dev = {"type": "unknown", "hostname": "echo-dot-salon"}
        assert self.cls.classify(dev) == "speaker"

    def test_classify_by_vendor(self):
        dev = {"type": "unknown", "vendor": "Philips Lighting"}
        assert self.cls.classify(dev) == "bridge"

    def test_classify_hue_bridge_by_name(self):
        dev = {"type": "unknown", "name": "Philips HUE HUB"}
        assert self.cls.classify(dev) == "bridge"

    def test_classify_soundbar_by_name(self):
        for name in ("Barre de son", "Soundbar Salon"):
            dev = {"type": "unknown", "name": name,
                   "vendor": "Samsung Electronics Co.,Ltd"}
            assert self.cls.classify(dev) == "soundbar"

    def test_classify_pc_by_vendor(self):
        dev = {"type": "unknown", "vendor": "Intel Corporate"}
        assert self.cls.classify(dev) == "pc"

    def test_classify_camera(self):
        dev = {"type": "unknown", "hostname": "EZVIZ-C6N"}
        assert self.cls.classify(dev) == "camera"

    def test_classify_printer(self):
        dev = {"type": "unknown", "services": ["_ipp._tcp"]}
        assert self.cls.classify(dev) == "printer"

    def test_classify_nas(self):
        dev = {"type": "unknown", "hostname": "synology-ds220"}
        assert self.cls.classify(dev) == "nas"

    def test_classify_batch(self):
        devices = [
            {"type": "unknown", "vendor": "Samsung"},
            {"type": "unknown", "hostname": "echo-dot"},
            {"type": "light"},
        ]
        result = self.cls.classify_batch(devices)
        assert result[0]["type"] == "tv"
        assert result[1]["type"] == "speaker"
        assert result[2]["type"] == "light"

    def test_classify_by_name_fallback(self):
        dev = {"type": "unknown", "name": "TV-Salon"}
        assert self.cls.classify(dev) == "tv"

    def test_classify_plug(self):
        dev = {"type": "unknown", "services": ["_tapo._tcp"]}
        assert self.cls.classify(dev) == "plug"

    def test_classify_iot_vendor(self):
        dev = {"type": "unknown", "vendor": "Espressif Inc."}
        assert self.cls.classify(dev) == "iot"

    def test_classify_litter_by_name(self):
        dev = {"type": "unknown", "name": "Litière Titus", "vendor": "Espressif Inc."}
        assert self.cls.classify(dev) == "litter"

    def test_classify_shutter_by_name(self):
        for name in ("Somfy box", "Volets Salon", "shutter cuisine"):
            dev = {"type": "unknown", "name": name, "vendor": "Espressif Inc."}
            assert self.cls.classify(dev) == "shutter"

    def test_classify_shutter_by_name_with_hostname(self):
        dev = {"type": "unknown", "hostname": "esp-a1b2", "name": "Somfy box",
               "vendor": "Espressif Inc."}
        assert self.cls.classify(dev) == "shutter"


# ═══════════════════════════════════════════════════════
#  Tests NetworkMap v2 — TopologyBuilder
# ═══════════════════════════════════════════════════════

from network.topology_builder import TopologyBuilder


class TestTopologyBuilder:
    def setup_method(self):
        self.tb = TopologyBuilder()

    def _sample_devices(self):
        return [
            {"ip": "192.168.1.1", "mac": "AA:BB:CC:00:00:01", "vendor": "", "type": "router", "online": True},
            {"ip": "192.168.1.10", "mac": "AA:BB:CC:00:00:10", "vendor": "Intel", "type": "pc", "online": True},
            {"ip": "192.168.1.20", "mac": "AA:BB:CC:00:00:20", "vendor": "Philips", "type": "light", "online": True},
        ]

    def test_build_basic(self):
        topo = self.tb.build(self._sample_devices(), gateway_ip="192.168.1.1", gateway_mac="AA:BB:CC:00:00:01")
        assert topo["stats"]["total_nodes"] == 3
        assert topo["stats"]["total_links"] == 2  # pc→gw + light→gw
        assert topo["gateway"]["ip"] == "192.168.1.1"

    def test_nodes_have_required_fields(self):
        topo = self.tb.build(self._sample_devices(), gateway_ip="192.168.1.1")
        for node in topo["nodes"]:
            assert "id" in node
            assert "ip" in node
            assert "mac" in node
            assert "type" in node
            assert "is_gateway" in node
            assert "is_exo" in node
            assert "priority" in node

    def test_gateway_detection_auto(self):
        devices = self._sample_devices()
        topo = self.tb.build(devices)
        assert topo["gateway"]["ip"] == "192.168.1.1"

    def test_gateway_priority(self):
        topo = self.tb.build(self._sample_devices(), gateway_ip="192.168.1.1")
        gw_node = [n for n in topo["nodes"] if n["is_gateway"]][0]
        assert gw_node["priority"] == 0

    def test_link_types(self):
        topo = self.tb.build(self._sample_devices(), gateway_ip="192.168.1.1", gateway_mac="AA:BB:CC:00:00:01")
        link_types = {l["from_id"]: l["type"] for l in topo["links"]}
        # PC → eth, light → iot
        assert link_types.get("AA:BB:CC:00:00:10") == "eth"
        assert link_types.get("AA:BB:CC:00:00:20") == "iot"

    def test_latencies_in_links(self):
        latencies = {
            "192.168.1.10": {"reachable": True, "latency_ms": 2.5},
            "192.168.1.20": {"reachable": True, "latency_ms": 15.0},
        }
        topo = self.tb.build(self._sample_devices(), gateway_ip="192.168.1.1",
                             gateway_mac="AA:BB:CC:00:00:01", latencies=latencies)
        for link in topo["links"]:
            assert "latency_ms" in link

    def test_empty_devices(self):
        topo = self.tb.build([])
        assert topo["stats"]["total_nodes"] == 0
        assert topo["stats"]["total_links"] == 0

    def test_get_topology_after_build(self):
        self.tb.build(self._sample_devices(), gateway_ip="192.168.1.1")
        topo = self.tb.get_topology()
        assert len(topo["nodes"]) == 3

    def test_get_links(self):
        self.tb.build(self._sample_devices(), gateway_ip="192.168.1.1", gateway_mac="AA:BB:CC:00:00:01")
        links = self.tb.get_links()
        assert len(links) == 2


# ═══════════════════════════════════════════════════════
#  Tests NetworkMap v2 — ARPScanner
# ═══════════════════════════════════════════════════════

from unittest.mock import AsyncMock, MagicMock, patch
from network.arp_scanner import ARPScanner


class TestARPScanner:
    def setup_method(self):
        self.scanner = ARPScanner()

    @pytest.mark.asyncio
    async def test_scan_parses_output(self):
        fake_output = (
            "Interface: 192.168.1.100 --- 0xd\n"
            "  Internet Address      Physical Address      Type\n"
            "  192.168.1.1            aa-bb-cc-00-00-01     dynamic\n"
            "  192.168.1.10           11-22-33-44-55-66     dynamic\n"
            "  192.168.1.255          ff-ff-ff-ff-ff-ff     static\n"
        )
        proc_mock = AsyncMock()
        proc_mock.communicate.return_value = (fake_output.encode(), b"")
        proc_mock.returncode = 0

        with patch("asyncio.create_subprocess_exec", return_value=proc_mock):
            results = await self.scanner.scan()

        assert len(results) == 2  # ff:ff:ff:ff:ff:ff filtered
        ips = [r["ip"] for r in results]
        assert "192.168.1.1" in ips
        assert "192.168.1.10" in ips

    @pytest.mark.asyncio
    async def test_gateway_detection(self):
        fake_output = "  192.168.1.1   aa-bb-cc-00-00-01     dynamic\n"
        proc_mock = AsyncMock()
        proc_mock.communicate.return_value = (fake_output.encode(), b"")

        with patch("asyncio.create_subprocess_exec", return_value=proc_mock):
            await self.scanner.scan()

        assert self.scanner.gateway_ip == "192.168.1.1"
        assert self.scanner.gateway_mac == "AA:BB:CC:00:00:01"

    @pytest.mark.asyncio
    async def test_vendor_lookup_called(self):
        fake_output = "  192.168.1.10   11-22-33-44-55-66     dynamic\n"
        proc_mock = AsyncMock()
        proc_mock.communicate.return_value = (fake_output.encode(), b"")

        vendor_fn = MagicMock(return_value="TestVendor")
        scanner = ARPScanner(vendor_lookup=vendor_fn)

        with patch("asyncio.create_subprocess_exec", return_value=proc_mock):
            results = await scanner.scan()

        vendor_fn.assert_called_once_with("11:22:33:44:55:66")
        assert results[0]["vendor"] == "TestVendor"

    @pytest.mark.asyncio
    async def test_scan_timeout(self):
        with patch("asyncio.create_subprocess_exec", side_effect=asyncio.TimeoutError):
            results = await self.scanner.scan()
        assert results == []

    def test_metrics_initial(self):
        m = self.scanner.metrics()
        assert m["gateway_ip"] == ""
        assert m["last_scan"] == 0

    @pytest.mark.asyncio
    async def test_mac_format_normalized(self):
        fake_output = "  192.168.1.5   AB-cd-EF-12-34-56     dynamic\n"
        proc_mock = AsyncMock()
        proc_mock.communicate.return_value = (fake_output.encode(), b"")

        with patch("asyncio.create_subprocess_exec", return_value=proc_mock):
            results = await self.scanner.scan()

        assert results[0]["mac"] == "AB:CD:EF:12:34:56"

    @pytest.mark.asyncio
    async def test_scan_filters_multicast_addresses(self):
        # 224.0.0.1 est en premier : il ne doit pas devenir la passerelle.
        fake_output = (
            "  224.0.0.1    01-00-5e-00-00-01     static\n"
            "  224.0.0.22   01-00-5e-00-00-16     static\n"
            "  239.255.255.250   01-00-5e-7f-ff-fa     static\n"
            "  192.168.1.1           aa-bb-cc-00-00-01     dynamic\n"
            "  192.168.1.40          dc-21-48-7e-05-ea     dynamic\n"
        )
        proc_mock = AsyncMock()
        proc_mock.communicate.return_value = (fake_output.encode(), b"")

        with patch("asyncio.create_subprocess_exec", return_value=proc_mock):
            results = await self.scanner.scan()

        assert [r["ip"] for r in results] == ["192.168.1.1", "192.168.1.40"]
        assert self.scanner.gateway_ip == "192.168.1.1"

    @pytest.mark.asyncio
    async def test_scan_sweeps_subnet_before_arp_read(self):
        calls = []

        async def fake_exec(*args, **kwargs):
            calls.append(args)
            proc = AsyncMock()
            proc.communicate.return_value = (b"", b"")
            return proc

        with patch("asyncio.create_subprocess_exec", side_effect=fake_exec):
            await self.scanner.scan()

        assert calls[-1][:2] == ("arp", "-a")
        assert len(calls) == 255
        assert all(c[0] == "ping" for c in calls[:-1])
        assert {c[-1] for c in calls[:-1]} == {
            f"192.168.1.{i}" for i in range(1, 255)
        }


# ═══════════════════════════════════════════════════════
#  Tests NetworkMap v2 — MDNSScanner
# ═══════════════════════════════════════════════════════

from network.mdns_scanner import MDNSScanner


class TestMDNSScanner:
    def setup_method(self):
        self.scanner = MDNSScanner()

    @pytest.mark.asyncio
    async def test_scan_resolves_ips(self):
        async def fake_gethostbyaddr(ip):
            return (f"host-{ip.split('.')[-1]}", [], [ip])

        with patch("socket.gethostbyaddr", side_effect=lambda ip: (f"host-{ip.split('.')[-1]}", [], [ip])):
            results = await self.scanner.scan(["192.168.1.10", "192.168.1.20"])

        assert len(results) == 2
        assert results["192.168.1.10"]["hostname"] == "host-10"

    @pytest.mark.asyncio
    async def test_scan_handles_failures(self):
        import socket
        with patch("socket.gethostbyaddr", side_effect=socket.herror("not found")):
            results = await self.scanner.scan(["192.168.1.10"])
        assert len(results) == 0

    def test_infer_type_tv(self):
        assert MDNSScanner._infer_type("Samsung-TV-Salon") == "tv"

    def test_infer_type_speaker(self):
        assert MDNSScanner._infer_type("echo-dot-kitchen") == "speaker"

    def test_infer_type_phone(self):
        assert MDNSScanner._infer_type("iPhone-de-Alex") == "phone"

    def test_infer_type_camera(self):
        assert MDNSScanner._infer_type("EZVIZ-C6N-001") == "camera"

    def test_infer_type_unknown(self):
        assert MDNSScanner._infer_type("random-device") == "unknown"

    def test_infer_services_hue(self):
        svcs = MDNSScanner._infer_services("Philips-HUE-Bridge")
        assert "_hue._tcp" in svcs

    def test_infer_services_chromecast(self):
        svcs = MDNSScanner._infer_services("Chromecast-Salon")
        assert "_googlecast._tcp" in svcs

    def test_infer_services_none(self):
        svcs = MDNSScanner._infer_services("generic-host")
        assert svcs == []


# ═══════════════════════════════════════════════════════
#  Tests NetworkMap v2 — SSDPScanner
# ═══════════════════════════════════════════════════════

from network.ssdp_scanner import SSDPScanner


class TestSSDPScanner:
    def setup_method(self):
        self.scanner = SSDPScanner()

    def test_parse_headers(self):
        text = (
            "HTTP/1.1 200 OK\r\n"
            "SERVER: Linux UPnP/1.0 Samsung\r\n"
            "LOCATION: http://192.168.1.50:8080/desc.xml\r\n"
            "ST: ssdp:all\r\n"
        )
        headers = SSDPScanner._parse_headers(text)
        assert "server" in headers
        assert "Samsung" in headers["server"]
        assert "location" in headers

    def test_extract_manufacturer_samsung(self):
        headers = {"server": "Linux/3.14 UPnP/1.0 Samsung TV"}
        assert SSDPScanner._extract_manufacturer(headers) == "Samsung"

    def test_extract_manufacturer_lg(self):
        headers = {"server": "Linux UPnP LG WebOS"}
        assert SSDPScanner._extract_manufacturer(headers) == "LG"

    def test_extract_manufacturer_unknown(self):
        headers = {"server": "Generic UPnP Device"}
        assert SSDPScanner._extract_manufacturer(headers) == ""

    def test_extract_manufacturer_google(self):
        headers = {"server": "Linux UPnP/1.0 Google Cast"}
        assert SSDPScanner._extract_manufacturer(headers) == "Google"

    def test_scan_with_timeout(self):
        with patch("socket.socket") as mock_sock:
            instance = MagicMock()
            mock_sock.return_value = instance
            instance.recvfrom.side_effect = IOError("timeout")
            results = self.scanner.scan(timeout=0.1)
        assert isinstance(results, list)


# ═══════════════════════════════════════════════════════
#  Tests NetworkMap v2 — PingScanner
# ═══════════════════════════════════════════════════════

from network.ping_scanner import PingScanner


class TestPingScanner:
    def setup_method(self):
        self.scanner = PingScanner()

    def test_extract_latency_windows(self):
        output = "Reply from 192.168.1.1: bytes=32 time=2ms TTL=64"
        assert PingScanner._extract_latency(output) == 2.0

    def test_extract_latency_linux(self):
        output = "64 bytes from 192.168.1.1: icmp_seq=1 ttl=64 time=1.23 ms"
        assert PingScanner._extract_latency(output) == 1.23

    def test_extract_latency_french(self):
        output = "Réponse de 192.168.1.1 : octets=32 temps=5ms TTL=64"
        assert PingScanner._extract_latency(output) == 5.0

    def test_extract_latency_none(self):
        output = "Request timed out."
        assert PingScanner._extract_latency(output) is None

    @pytest.mark.asyncio
    async def test_ping_reachable(self):
        proc_mock = AsyncMock()
        proc_mock.communicate.return_value = (b"time=3ms", b"")
        proc_mock.returncode = 0

        with patch("asyncio.create_subprocess_exec", return_value=proc_mock):
            result = await self.scanner.ping("192.168.1.1")

        assert result["reachable"] is True
        assert result["latency_ms"] == 3.0

    @pytest.mark.asyncio
    async def test_ping_unreachable(self):
        proc_mock = AsyncMock()
        proc_mock.communicate.return_value = (b"Request timed out", b"")
        proc_mock.returncode = 1

        with patch("asyncio.create_subprocess_exec", return_value=proc_mock):
            result = await self.scanner.ping("192.168.1.99")

        assert result["reachable"] is False

    @pytest.mark.asyncio
    async def test_scan_parallel(self):
        async def fake_ping(ip):
            return {"reachable": True, "latency_ms": 1.0}

        with patch.object(self.scanner, "ping", side_effect=fake_ping):
            results = await self.scanner.scan(["192.168.1.1", "192.168.1.2"])

        assert len(results) == 2
        assert all(r["reachable"] for r in results.values())

    @pytest.mark.asyncio
    async def test_ping_timeout(self):
        with patch("asyncio.create_subprocess_exec", side_effect=asyncio.TimeoutError):
            result = await self.scanner.ping("192.168.1.1")
        assert result["reachable"] is False
        assert result["latency_ms"] is None


# ═══════════════════════════════════════════════════════
#  Tests NetworkMap v2 — NetworkMapManager
# ═══════════════════════════════════════════════════════

from network.network_map_manager import NetworkMapManager


class TestNetworkMapManager:
    def setup_method(self):
        self.mgr = NetworkMapManager()

    def test_initial_state(self):
        assert self.mgr.get_devices() == []
        assert self.mgr.get_topology() == {"nodes": [], "links": []}
        assert self.mgr.get_links() == []

    def test_health_check(self):
        hc = self.mgr.health_check()
        assert hc["status"] == "ok"
        assert hc["devices_count"] == 0

    def test_capabilities(self):
        caps = self.mgr.capabilities()
        assert len(caps) == 14
        assert "scan_full" in caps
        assert "scan_fast" in caps

    def test_metadata(self):
        meta = self.mgr.metadata()
        assert meta["version"] == "v2"
        assert meta["backend"] == "arp+mdns+ssdp+ping"

    def test_restart(self):
        result = self.mgr.restart()
        assert result["status"] == "restarted"

    def test_get_device_not_found(self):
        assert self.mgr.get_device("1.2.3.4") is None

    def test_get_vendor_empty(self):
        assert self.mgr.get_vendor("AA:BB:CC:DD:EE:FF") == ""

    def test_get_latency_empty(self):
        assert self.mgr.get_latency("1.2.3.4") is None

    def test_classify_device(self):
        assert self.mgr.classify_device({"type": "unknown", "vendor": "Samsung"}) == "tv"

    def test_export_json(self):
        import json
        data = json.loads(self.mgr.export_json())
        assert "devices" in data
        assert "topology" in data
        assert "metrics" in data

    def test_get_metrics(self):
        m = self.mgr.get_metrics()
        assert m["scans_total"] == 0
        assert m["devices_found"] == 0

    @pytest.mark.asyncio
    async def test_scan_fast(self):
        fake_arp = [
            {"ip": "192.168.1.1", "mac": "AA:BB:CC:00:00:01", "vendor": "", "type": "router",
             "online": True, "source": "arp", "last_seen": 0},
            {"ip": "192.168.1.10", "mac": "11:22:33:44:55:66", "vendor": "Intel", "type": "unknown",
             "online": True, "source": "arp", "last_seen": 0},
        ]
        with patch.object(self.mgr._arp, "scan", return_value=fake_arp):
            result = await self.mgr.scan_fast()

        assert len(result["devices"]) == 2
        assert result["scan_time_ms"] >= 0
        # Intel → pc
        devs = {d["ip"]: d for d in result["devices"]}
        assert devs["192.168.1.10"]["type"] == "pc"

    @pytest.mark.asyncio
    async def test_scan_fast_does_not_sweep_subnet(self):
        calls = []

        async def fake_exec(*args, **kwargs):
            calls.append(args)
            proc = AsyncMock()
            proc.communicate.return_value = (b"", b"")
            return proc

        with patch("asyncio.create_subprocess_exec", side_effect=fake_exec):
            await self.mgr.scan_fast()

        assert calls == [("arp", "-a")]

    @pytest.mark.asyncio
    async def test_scan_full_with_mocks(self):
        fake_arp = [
            {"ip": "192.168.1.1", "mac": "AA:BB:CC:00:00:01", "vendor": "", "type": "router",
             "online": True, "source": "arp", "sources": ["arp"], "last_seen": 0},
            {"ip": "192.168.1.10", "mac": "11:22:33:44:55:66", "vendor": "Samsung", "type": "unknown",
             "online": True, "source": "arp", "sources": ["arp"], "last_seen": 0},
        ]
        fake_mdns = {
            "192.168.1.10": {"hostname": "Samsung-TV", "services": [], "type": "tv"},
        }
        fake_ssdp = [
            {"ip": "192.168.1.10", "server": "Samsung TV", "manufacturer": "Samsung"},
        ]
        fake_ping = {
            "192.168.1.1": {"reachable": True, "latency_ms": 1.0},
            "192.168.1.10": {"reachable": True, "latency_ms": 5.0},
        }

        self.mgr._arp._gateway_ip = "192.168.1.1"
        self.mgr._arp._gateway_mac = "AA:BB:CC:00:00:01"

        with patch.object(self.mgr._arp, "scan", return_value=fake_arp), \
             patch.object(self.mgr._mdns, "scan", return_value=fake_mdns), \
             patch.object(self.mgr._ssdp, "scan", return_value=fake_ssdp), \
             patch.object(self.mgr._ping, "scan", return_value=fake_ping):
            result = await self.mgr.scan_full()

        assert len(result["devices"]) == 2
        assert "topology" in result
        assert result["topology"]["stats"]["total_nodes"] == 2
        assert result["scan_time_ms"] >= 0

    @pytest.mark.asyncio
    async def test_scan_full_resilience_mdns_failure(self):
        fake_arp = [
            {"ip": "192.168.1.10", "mac": "11:22:33:44:55:66", "vendor": "", "type": "unknown",
             "online": True, "source": "arp", "sources": ["arp"], "last_seen": 0},
        ]
        self.mgr._arp._gateway_ip = ""
        self.mgr._arp._gateway_mac = ""

        with patch.object(self.mgr._arp, "scan", return_value=fake_arp), \
             patch.object(self.mgr._mdns, "scan", side_effect=Exception("mDNS failed")), \
             patch.object(self.mgr._ssdp, "scan", return_value=[]), \
             patch.object(self.mgr._ping, "scan", return_value={}):
            result = await self.mgr.scan_full()

        assert len(result["devices"]) == 1
        assert result["metrics"]["scan_errors"] >= 1

    @pytest.mark.asyncio
    async def test_scan_full_filters_multicast(self):
        fake_arp = [
            {"ip": "192.168.1.1", "mac": "AA:BB:CC:00:00:01", "vendor": "", "type": "router",
             "online": True, "source": "arp", "sources": ["arp"], "last_seen": 0},
        ]
        fake_ssdp = [
            {"ip": "239.255.255.250", "server": "all-routers.mcast.net", "manufacturer": ""},
            {"ip": "224.0.0.251", "server": "mdns.mcast.net", "manufacturer": ""},
            {"ip": "not-an-ip", "server": "bad", "manufacturer": ""},
            {"ip": "192.168.1.50", "server": "Samsung TV", "manufacturer": "Samsung"},
        ]

        with patch.object(self.mgr._arp, "scan", return_value=fake_arp), \
             patch.object(self.mgr._mdns, "scan", return_value={}), \
             patch.object(self.mgr._ssdp, "scan", return_value=fake_ssdp), \
             patch.object(self.mgr._ping, "scan", return_value={}):
            result = await self.mgr.scan_full()

        ips = sorted(d["ip"] for d in result["devices"])
        assert ips == ["192.168.1.1", "192.168.1.50"]
        assert self.mgr.get_device("192.168.1.50")["source"] == "ssdp"

    @staticmethod
    def _fake_arp_home():
        return [
            {"ip": "192.168.1.1", "mac": "C8:7F:2B:C5:2F:D0", "hostname": "router",
             "vendor": "", "type": "router", "online": True, "source": "arp",
             "sources": ["arp"], "last_seen": 0},
        ]

    @pytest.mark.asyncio
    async def test_names_file_applied_after_scan_fast(self, tmp_path):
        import json
        names_file = tmp_path / "network_names.json"
        # Clé en minuscules et avec tirets : doit être normalisée.
        names_file.write_text(
            json.dumps({"c8-7f-2b-c5-2f-d0": " Livebox "}),
            encoding="utf-8",
        )
        mgr = NetworkMapManager(names_path=names_file)

        with patch.object(mgr._arp, "scan", return_value=self._fake_arp_home()):
            result = await mgr.scan_fast()

        assert result["devices"][0]["name"] == "Livebox"
        assert mgr.get_device("192.168.1.1")["name"] == "Livebox"

    @pytest.mark.asyncio
    async def test_names_file_types_applied_before_classification(self, tmp_path):
        import json
        names_file = tmp_path / "network_names.json"
        names_file.write_text(json.dumps({
            "30:76:F5:B0:A6:98": "Somfy box",
            "20:43:A8:A1:86:10": "Litière Titus",
        }), encoding="utf-8")
        mgr = NetworkMapManager(names_path=names_file)
        fake_arp = [
            {"ip": "192.168.1.11", "mac": "30:76:F5:B0:A6:98", "vendor": "Espressif Inc.",
             "type": "unknown", "online": True, "source": "arp", "last_seen": 0},
            {"ip": "192.168.1.17", "mac": "20:43:A8:A1:86:10", "vendor": "Espressif Inc.",
             "type": "unknown", "online": True, "source": "arp", "last_seen": 0},
        ]

        with patch.object(mgr._arp, "scan", return_value=fake_arp):
            result = await mgr.scan_fast()

        types = {d["ip"]: d["type"] for d in result["devices"]}
        assert types["192.168.1.11"] == "shutter"
        assert types["192.168.1.17"] == "litter"

    @pytest.mark.asyncio
    async def test_names_file_applied_after_scan_full(self, tmp_path):
        import json
        names_file = tmp_path / "network_names.json"
        names_file.write_text(
            json.dumps({"C8:7F:2B:C5:2F:D0": "Livebox"}),
            encoding="utf-8",
        )
        mgr = NetworkMapManager(names_path=names_file)
        mgr._arp._gateway_ip = "192.168.1.1"
        mgr._arp._gateway_mac = "C8:7F:2B:C5:2F:D0"

        with patch.object(mgr._arp, "scan", return_value=self._fake_arp_home()), \
             patch.object(mgr._mdns, "scan", return_value={}), \
             patch.object(mgr._ssdp, "scan", return_value=[]), \
             patch.object(mgr._ping, "scan", return_value={}):
            result = await mgr.scan_full()

        assert result["devices"][0]["name"] == "Livebox"
        nodes = result["topology"]["nodes"]
        assert nodes[0]["name"] == "Livebox"

    @pytest.mark.asyncio
    async def test_names_file_reloaded_on_each_scan(self, tmp_path):
        import json
        names_file = tmp_path / "network_names.json"
        names_file.write_text(
            json.dumps({"C8:7F:2B:C5:2F:D0": "Livebox"}),
            encoding="utf-8",
        )
        mgr = NetworkMapManager(names_path=names_file)

        with patch.object(mgr._arp, "scan", return_value=self._fake_arp_home()):
            first = await mgr.scan_fast()
        assert first["devices"][0]["name"] == "Livebox"

        # Modification du fichier sans recréer le manager.
        names_file.write_text(
            json.dumps({"C8:7F:2B:C5:2F:D0": "Box Salon"}),
            encoding="utf-8",
        )
        with patch.object(mgr._arp, "scan", return_value=self._fake_arp_home()):
            second = await mgr.scan_fast()
        assert second["devices"][0]["name"] == "Box Salon"

    @pytest.mark.asyncio
    async def test_missing_names_file_does_not_break_scan(self, tmp_path):
        mgr = NetworkMapManager(names_path=tmp_path / "missing.json")
        assert mgr._names == {}

        with patch.object(mgr._arp, "scan", return_value=self._fake_arp_home()):
            result = await mgr.scan_fast()

        assert len(result["devices"]) == 1
        assert mgr.get_device("192.168.1.1")["mac"] == "C8:7F:2B:C5:2F:D0"

    @pytest.mark.asyncio
    @pytest.mark.parametrize("content", ["{invalid", "[]", "", '"texte"'])
    async def test_invalid_names_file_does_not_break_scan(self, tmp_path, content):
        names_file = tmp_path / "invalid.json"
        names_file.write_text(content, encoding="utf-8")
        mgr = NetworkMapManager(names_path=names_file)
        assert mgr._names == {}

        with patch.object(mgr._arp, "scan", return_value=self._fake_arp_home()):
            result = await mgr.scan_fast()

        assert len(result["devices"]) == 1
        assert mgr.get_device("192.168.1.1")["mac"] == "C8:7F:2B:C5:2F:D0"


# ═══════════════════════════════════════════════════════
#  Tests v2 — DomoticCache
# ═══════════════════════════════════════════════════════

from domotique.domotic_cache import DomoticCache


class TestDomoticCache:
    def setup_method(self):
        self.cache = DomoticCache(default_ttl=30.0)

    def test_set_and_get(self):
        self.cache.set_state("dev1", {"on": True, "brightness": 80})
        state = self.cache.get_state("dev1")
        assert state is not None
        assert state["on"] is True
        assert state["brightness"] == 80

    def test_get_miss(self):
        state = self.cache.get_state("nonexistent")
        assert state is None

    def test_invalidate(self):
        self.cache.set_state("dev1", {"on": True})
        self.cache.invalidate("dev1")
        state = self.cache.get_state("dev1")
        assert state is None

    def test_invalidate_all(self):
        self.cache.set_state("dev1", {"on": True})
        self.cache.set_state("dev2", {"on": False})
        self.cache.invalidate_all()
        assert self.cache.get_state("dev1") is None
        assert self.cache.get_state("dev2") is None

    def test_has(self):
        self.cache.set_state("dev1", {"on": True})
        assert self.cache.has("dev1") is True
        assert self.cache.has("nonexistent") is False

    def test_stats(self):
        self.cache.set_state("dev1", {"on": True})
        self.cache.get_state("dev1")  # hit
        self.cache.get_state("miss")  # miss
        stats = self.cache.stats()
        assert stats["entries"] >= 1
        assert stats["hits"] >= 1
        assert stats["misses"] >= 1

    def test_expired_entry(self):
        self.cache.set_state("dev1", {"on": True}, ttl=0.0)
        import time
        time.sleep(0.01)
        state = self.cache.get_state("dev1")
        assert state is None

    def test_all_states(self):
        self.cache.set_state("dev1", {"on": True})
        self.cache.set_state("dev2", {"on": False})
        states = self.cache.all_states()
        assert "dev1" in states
        assert "dev2" in states


# ═══════════════════════════════════════════════════════
#  Tests v2 — EventManager
# ═══════════════════════════════════════════════════════

from domotique.event_manager import EventManager


class TestEventManager:
    def setup_method(self):
        self.em = EventManager()
        self.events_received = []

    async def _callback(self, device_id, old_state, new_state):
        self.events_received.append((device_id, old_state, new_state))

    @pytest.mark.asyncio
    async def test_subscribe_and_emit(self):
        self.em.subscribe("dev1", self._callback)
        await self.em.on_event("dev1", {"on": True})
        assert len(self.events_received) == 1
        assert self.events_received[0][0] == "dev1"

    @pytest.mark.asyncio
    async def test_wildcard_subscribe(self):
        self.em.subscribe_all(self._callback)
        await self.em.on_event("dev1", {"on": True})
        await self.em.on_event("dev2", {"on": False})
        assert len(self.events_received) == 2

    @pytest.mark.asyncio
    async def test_no_event_on_same_state(self):
        self.em.subscribe("dev1", self._callback)
        await self.em.on_event("dev1", {"on": True})
        await self.em.on_event("dev1", {"on": True})
        # Second call same state → no new event
        assert len(self.events_received) == 1

    @pytest.mark.asyncio
    async def test_unsubscribe(self):
        self.em.subscribe("dev1", self._callback)
        self.em.unsubscribe("dev1", self._callback)
        await self.em.on_event("dev1", {"on": True})
        assert len(self.events_received) == 0

    def test_stats(self):
        stats = self.em.stats()
        assert "subscriptions" in stats
        assert "total_events" in stats

    @pytest.mark.asyncio
    async def test_recent_events(self):
        self.em.subscribe("dev1", self._callback)
        await self.em.on_event("dev1", {"on": True})
        events = self.em.recent_events(10)
        assert len(events) >= 1

    @pytest.mark.asyncio
    async def test_device_state(self):
        await self.em.on_event("dev1", {"on": True, "brightness": 80})
        state = self.em.device_state("dev1")
        assert state is not None
        assert state["on"] is True


# ═══════════════════════════════════════════════════════
#  Tests v2 — ScenarioManager
# ═══════════════════════════════════════════════════════

from domotique.scenario_manager import ScenarioManager, StepType, ScenarioStep


class TestScenarioManager:
    def setup_method(self):
        self.sm = ScenarioManager()
        self.commands_executed = []

    async def _executor(self, device_id, command, params=None):
        self.commands_executed.append((device_id, command, params))
        return {"ok": True}

    def test_list_builtin_scenarios(self):
        scenarios = self.sm.list_scenarios()
        assert len(scenarios) >= 6
        names = [s["name"] for s in scenarios]
        assert "cinema" in names
        assert "nuit" in names
        assert "absence" in names
        assert "reveil" in names
        assert "securite" in names
        assert "eco" in names

    def test_get_scenario(self):
        s = self.sm.get_scenario("cinema")
        assert s is not None
        assert s["name"] == "cinema"
        assert s["builtin"] is True

    def test_get_scenario_not_found(self):
        s = self.sm.get_scenario("nonexistent")
        assert s is None

    def test_add_custom_scenario(self):
        steps = [{"type": "action", "target": "*light*", "command": "turn_on"}]
        self.sm.add_scenario("test_custom", steps, description="Test")
        s = self.sm.get_scenario("test_custom")
        assert s is not None
        assert s["builtin"] is False

    def test_remove_custom_scenario(self):
        steps = [{"type": "action", "target": "*light*", "command": "turn_on"}]
        self.sm.add_scenario("toremove", steps)
        ok = self.sm.remove_scenario("toremove")
        assert ok is True
        assert self.sm.get_scenario("toremove") is None

    def test_cannot_remove_builtin(self):
        ok = self.sm.remove_scenario("cinema")
        assert ok is False

    @pytest.mark.asyncio
    async def test_run_scenario(self):
        self.sm.set_executor(self._executor)
        devices = [
            {"id_exo": "light_1", "type": "light", "name": "Lampe salon"},
            {"id_exo": "tv_1", "type": "tv", "name": "TV Salon"},
        ]
        result = await self.sm.run_scenario("cinema", devices)
        assert result is not None
        assert len(self.commands_executed) > 0


# ═══════════════════════════════════════════════════════
#  Tests v2 — Models v2 extensions
# ═══════════════════════════════════════════════════════

from domotique.models import Protocol, Connectivity, DeviceEvent


class TestModelsV2:
    def test_protocol_enum(self):
        assert Protocol.HUE == "hue"
        assert Protocol.TAPO == "tapo"
        assert Protocol.SAMSUNG == "samsung"

    def test_connectivity_enum(self):
        assert Connectivity.WIFI == "wifi"
        assert Connectivity.ETH == "eth"

    def test_device_event(self):
        evt = DeviceEvent(
            timestamp=1234567890.0,
            event_type="state_change",
            data={"on": True},
        )
        assert evt.timestamp == 1234567890.0
        assert evt.event_type == "state_change"

    def test_device_v2_fields(self):
        d = Device(
            id_exo="light_1",
            id_origin="hue:123",
            source=DeviceSource.HUE,
            type=DeviceType.LIGHT,
            name="Lampe salon",
            protocol=Protocol.HUE,
            connectivity=Connectivity.WIFI,
            tags=["salon", "ambiance"],
        )
        out = d.to_dict()
        assert out["protocol"] == "hue"
        assert out["connectivity"] == "wifi"
        assert "salon" in out["tags"]

    def test_device_v2_defaults(self):
        d = Device(
            id_exo="x",
            id_origin="y",
            source=DeviceSource.OTHER,
            type=DeviceType.UNKNOWN,
            name="Test",
        )
        assert d.tags == []
        assert d.energy == {}


# ═══════════════════════════════════════════════════════
#  Tests v2 — HomeGraph v2 API
# ═══════════════════════════════════════════════════════

class TestHomeGraphV2:
    def setup_method(self):
        self.hg = HomeGraphManager()

    def test_capabilities(self):
        caps = self.hg.capabilities()
        assert isinstance(caps, list)
        assert "list_devices" in caps
        assert "list_scenarios" in caps
        assert "refresh_device" in caps
        assert "discovery" in caps

    def test_metadata(self):
        meta = self.hg.metadata()
        assert meta["name"] == "homegraph"
        assert meta["version"] == "v2"
        assert "devices_count" in meta
        assert "cache" in meta

    def test_get_capabilities_for_device(self):
        self.hg.merge_devices("hue", [
            {"id_origin": "hue:1", "source": "hue", "type": "light",
             "name": "L1", "capabilities": ["on_off", "brightness"], "state": {}},
        ])
        devs = self.hg.list_devices()
        caps = self.hg.get_capabilities(devs[0]["id_exo"])
        assert "on_off" in caps

    def test_get_vendor(self):
        self.hg.merge_devices("hue", [
            {"id_origin": "hue:1", "source": "hue", "type": "light",
             "name": "L1", "capabilities": [], "state": {}, "vendor": "Philips"},
        ])
        devs = self.hg.list_devices()
        vendor = self.hg.get_vendor(devs[0]["id_exo"])
        assert vendor == "Philips"

    def test_cache_stats(self):
        stats = self.hg.get_cache_stats()
        assert "entries" in stats
        assert "hits" in stats

    def test_event_stats(self):
        stats = self.hg.get_event_stats()
        assert isinstance(stats, dict)

    def test_list_scenarios(self):
        scenarios = self.hg.list_scenarios()
        assert len(scenarios) >= 6

    def test_list_devices_by_type(self):
        self.hg.merge_devices("hue", [
            {"id_origin": "hue:1", "source": "hue", "type": "light",
             "name": "L1", "capabilities": [], "state": {}},
        ])
        lights = self.hg.list_devices_by_type("light")
        assert len(lights) >= 1


# ═══════════════════════════════════════════════════════
#  Tests v2 — Service capabilities/metadata
# ═══════════════════════════════════════════════════════

class TestServiceV2Capabilities:
    def test_samsung_capabilities(self):
        svc = SamsungService()
        caps = svc.capabilities()
        assert "list_devices" in caps
        assert "capabilities" in caps
        assert "metadata" in caps

    def test_samsung_metadata(self):
        svc = SamsungService()
        meta = svc.metadata()
        assert meta["name"] == "samsung"
        assert meta["version"] == "v2"

    def test_echo_capabilities(self):
        svc = EchoService()
        caps = svc.capabilities()
        assert "send_tts" in caps
        assert "set_volume" in caps

    def test_echo_metadata(self):
        svc = EchoService()
        meta = svc.metadata()
        assert meta["name"] == "echo"
        assert meta["version"] == "v2"

    def test_networkmap_capabilities(self):
        svc = NetworkMapService()
        caps = svc.capabilities()
        assert "scan_full" in caps

    def test_networkmap_metadata(self):
        svc = NetworkMapService()
        meta = svc.metadata()
        assert meta["name"] == "network_map"
        assert meta["version"] == "v2"


# ═══════════════════════════════════════════════════════
#  Tests HomeGraph — sources des appareils et routage
# ═══════════════════════════════════════════════════════

class _FakeWS:
    """Fausse connexion WebSocket pour tester handle_client."""

    def __init__(self, messages):
        self._messages = list(messages)
        self.sent = []

    def __aiter__(self):
        return self

    async def __anext__(self):
        if not self._messages:
            raise StopAsyncIteration
        return self._messages.pop(0)

    async def send(self, raw):
        self.sent.append(json.loads(raw))


class TestHomeGraphRouting:
    @pytest.mark.asyncio
    async def test_refresh_all_keeps_source_and_reads_network_keys(self):
        hg = HomeGraphManager()
        queried = []

        async def fake_query(connector, action, params=None, timeout=None):
            queried.append(connector)
            if action == "list_devices":
                payloads = {
                    "domotic": [
                        {"id_origin": "ha:light.salon", "source": "hue", "type": "light",
                         "name": "Lampe salon", "capabilities": ["on_off"], "state": {"on": True}},
                        {"id_origin": "ha:switch.prise", "source": "tapo", "type": "plug",
                         "name": "Prise", "capabilities": ["on_off"], "state": {"on": False}},
                    ],
                    "camera": [
                        {"id_origin": "ezviz:CAM1", "source": "ezviz", "type": "camera",
                         "name": "Cam salon", "capabilities": ["snapshot"], "state": {}},
                    ],
                    "samsung": [
                        {"id_origin": "samsung:tv1", "source": "samsung", "type": "tv",
                         "name": "TV", "capabilities": ["on_off"], "state": {"on": False}},
                    ],
                    "echo": [
                        {"id_origin": "echo:1", "source": "echo", "type": "speaker",
                         "name": "Echo", "capabilities": ["volume"], "state": {}},
                    ],
                }
                return {"ok": True, "data": {"devices": payloads.get(connector, [])}}
            if connector == "network" and action == "scan":
                return {"ok": True, "data": {
                    "devices": [
                        {"ip": "192.168.1.10", "mac": "EC:B5:FA:94:86:4B", "vendor": "Signify",
                         "type": "light", "online": True, "source": "arp",
                         "hostname": "hue.home"},
                    ],
                    "topology": {
                        "nodes": [{"id": "EC:B5:FA:94:86:4B"}],
                        "links": [{"from_id": "EC:B5:FA:94:86:4B",
                                   "to_id": "C8:7F:2B:C5:2F:D0", "type": "iot"}],
                    },
                }}
            return None

        hg._query_connector = fake_query  # type: ignore[method-assign]
        result = await hg.refresh_all()

        by_origin = {d["id_origin"]: d for d in hg.list_devices()}
        assert by_origin["ha:light.salon"]["source"] == "hue"
        assert by_origin["ha:switch.prise"]["source"] == "tapo"
        assert by_origin["ezviz:CAM1"]["source"] == "ezviz"
        assert by_origin["samsung:tv1"]["source"] == "samsung"
        assert by_origin["echo:1"]["source"] == "echo"
        assert "voltalis" not in queried
        net = by_origin["EC:B5:FA:94:86:4B"]
        assert net["source"] == "network"
        assert net["name"] == "hue.home"
        assert len(hg.get_network_links()) == 1
        assert result["network"] == {"status": "ok", "nodes": 1}

    @pytest.mark.asyncio
    async def test_apply_command_routes_to_device_connector(self):
        hg = HomeGraphManager()
        routed = []

        async def fake_query(connector, action, params=None, timeout=None):
            if action == "apply_command":
                routed.append((connector, params["device_id"], params["command"]))
                return {"ok": True, "data": {"state": {"on": True}}}
            return None

        hg._query_connector = fake_query  # type: ignore[method-assign]
        hg.merge_devices("domotic", [
            {"id_origin": "ha:light.salon", "source": "hue", "type": "light",
             "name": "L", "state": {}},
            {"id_origin": "ha:switch.p", "source": "tapo", "type": "plug",
             "name": "P", "state": {}},
        ])
        hg.merge_devices("camera", [
            {"id_origin": "ezviz:CAM1", "source": "ezviz", "type": "camera",
             "name": "C", "state": {}},
        ])
        # Appareil sans champ "source" : la source vient du connecteur.
        hg.merge_devices("samsung", [
            {"id_origin": "samsung:tv1", "type": "tv", "name": "TV", "state": {}},
        ])
        hg.merge_devices("echo", [
            {"id_origin": "echo:1", "source": "echo", "type": "speaker",
             "name": "E", "state": {}},
        ])

        by_origin = {d["id_origin"]: d["id_exo"] for d in hg.list_devices()}
        expected = [
            ("ha:light.salon", "domotic"),
            ("ha:switch.p", "domotic"),
            ("ezviz:CAM1", "camera"),
            ("samsung:tv1", "samsung"),
            ("echo:1", "echo"),
        ]
        for origin, _connector in expected:
            res = await hg.apply_command(by_origin[origin], "turn_on")
            assert res["ok"] is True

        assert routed == [(connector, origin, "turn_on") for origin, connector in expected]

    @pytest.mark.asyncio
    async def test_startup_refresh_fills_homegraph(self):
        from domotique.homegraph_server import startup_refresh

        hg = HomeGraphManager()

        async def fake_query(connector, action, params=None, timeout=None):
            if connector == "domotic" and action == "list_devices":
                return {"ok": True, "data": {"devices": [
                    {"id_origin": "ha:light.salon", "source": "hue", "type": "light",
                     "name": "Lampe salon", "state": {"on": True}},
                ]}}
            if connector == "network" and action == "scan":
                return {"ok": True, "data": {"devices": [], "topology": {"links": []}}}
            return None

        hg._query_connector = fake_query  # type: ignore[method-assign]
        await startup_refresh(hg, delay_s=0)
        devs = hg.list_devices()
        assert len(devs) == 1
        assert devs[0]["source"] == "hue"

    @pytest.mark.asyncio
    async def test_gui_state_refresh_runs_refresh_all(self):
        import json
        from domotique.homegraph_server import handle_client

        hg = HomeGraphManager()
        calls = []

        async def fake_query(connector, action, params=None, timeout=None):
            calls.append(connector)
            if connector == "domotic" and action == "list_devices":
                return {"ok": True, "data": {"devices": [
                    {"id_origin": "ha:light.salon", "source": "hue", "type": "light",
                     "name": "Lampe salon", "state": {"on": True}},
                ]}}
            return None

        hg._query_connector = fake_query  # type: ignore[method-assign]

        # Sans refresh : lecture memoire uniquement, aucun connecteur appele.
        ws = _FakeWS([json.dumps({"action": "gui_state"})])
        await handle_client(ws, hg)
        assert ws.sent[1]["data"]["devices"] == []
        assert calls == []

        # Avec refresh (bouton rafraichir) : refresh_all puis liste remplie.
        ws = _FakeWS([json.dumps({"action": "gui_state", "params": {"refresh": True}})])
        await handle_client(ws, hg)
        assert "domotic" in calls
        devices = ws.sent[1]["data"]["devices"]
        assert len(devices) == 1
        assert devices[0]["source"] == "hue"
        assert devices[0]["name"] == "Lampe salon"


class TestHomeGraphNoVoltalis:
    @pytest.mark.asyncio
    async def test_refresh_all_skips_voltalis_connector(self):
        hg = HomeGraphManager()
        queried = []

        async def fake_query(connector, action, params=None, timeout=None):
            queried.append(connector)
            return {"ok": True, "data": {"devices": []}}

        hg._query_connector = fake_query  # type: ignore[method-assign]
        assert "voltalis" not in hg._connector_urls
        await hg.refresh_all()
        assert "voltalis" not in queried


# ═══════════════════════════════════════════════════════
#  Tests HomeGraph — correspondance MAC/IP ↔ entité HA
# ═══════════════════════════════════════════════════════

class TestHomeGraphHALinks:
    @staticmethod
    def _ha_light(**extra):
        base = {
            "id_origin": "ha:light.salon", "source": "hue", "type": "light",
            "name": "Lampe salon", "capabilities": ["on_off", "brightness"],
            "state": {"on": True, "brightness": 70},
        }
        base.update(extra)
        return base

    @staticmethod
    def _net_device(**extra):
        base = {
            "mac": "AA:BB:CC:DD:EE:01", "ip": "192.168.1.10", "source": "arp",
            "type": "unknown", "name": "Device salon", "online": True,
        }
        base.update(extra)
        return base

    def test_mac_match_copies_ha_capabilities_and_state(self):
        hg = HomeGraphManager()
        hg.merge_devices("domotic", [self._ha_light(mac="aa:bb:cc:dd:ee:01")])
        hg.merge_devices("network", [self._net_device(mac="AA-BB-CC-DD-EE-01")])
        hg.sync_ha_links()
        devs = hg.list_devices()
        net = [d for d in devs if d["source"] == "network"][0]
        assert net["ha_entity"] == "ha:light.salon"
        assert {"on_off", "brightness"} <= set(net["capabilities"])
        assert net["state"]["on"] is True
        assert net["state"]["brightness"] == 70
        # Type réseau inconnu : repris depuis l'entité HA.
        assert net["type"] == "light"
        assert hg.get_ha_links()["mac:AA:BB:CC:DD:EE:01"] == "ha:light.salon"

    def test_ip_match_copies_cover_capabilities_and_state(self):
        hg = HomeGraphManager()
        hg.register_ha_link(ip="192.168.1.20", entity_id="cover.salon")
        hg.merge_devices("domotic", [{
            "id_origin": "ha:cover.salon", "source": "other", "type": "shutter",
            "name": "Volet salon", "capabilities": ["on_off", "position"],
            "state": {"on": False, "position": 30},
        }])
        hg.merge_devices("network", [self._net_device(
            mac="AA:BB:CC:DD:EE:02", ip="192.168.1.20", type="shutter",
            name="Volet salon",
        )])
        hg.sync_ha_links()
        net = [d for d in hg.list_devices() if d["source"] == "network"][0]
        assert net["ha_entity"] == "ha:cover.salon"
        assert {"on_off", "position"} <= set(net["capabilities"])
        assert net["state"]["on"] is False
        assert net["state"]["position"] == 30

    def test_parent_links_explicit_from_integration(self, tmp_path):
        hubs = tmp_path / "hubs.json"
        hubs.write_text(json.dumps({
            "hue": "ec:b5:fa:94:86:4b",
            "overkiz": "30:76:F5:B0:A6:98",
        }), encoding="utf-8")
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json", hubs_path=hubs)
        hg.merge_devices("domotic", [
            self._ha_light(
                id_origin="ha:light.cuisine_evier", source="other", type="light",
                name="Évier", integration="hue", vendor="Signify Netherlands B.V.",
            ),
            self._ha_light(
                id_origin="ha:cover.cuisine_fenetre_evier", source="other",
                type="shutter", name="Fenêtre évier", integration="overkiz",
                capabilities=["on_off", "position"], state={"on": True},
                vendor="Somfy",
            ),
            self._ha_light(
                id_origin="ha:sensor.orange_livebox_download_speed", source="other",
                type="sensor", name="Orange Livebox Download speed",
                integration="upnp", capabilities=[], state={}, vendor="Sagemcom",
            ),
        ])
        hg.merge_devices("network", [
            self._net_device(mac="C8:7F:2B:C5:2F:D0", ip="192.168.1.1", type="router",
                             name="Livebox", vendor="INGRAM MICRO SERVICES"),
            self._net_device(mac="EC:B5:FA:94:86:4B", ip="192.168.1.10", type="bridge",
                             name="Boitier A", vendor="Fabricant A"),
            self._net_device(mac="30:76:F5:B0:A6:98", ip="192.168.1.11", type="shutter",
                             name="Boitier B", vendor="Fabricant B"),
            self._net_device(mac="88:29:BF:0F:38:C4", ip="192.168.1.12", type="speaker",
                             name="Echo Salon", vendor="Amazon Technologies Inc."),
        ])
        devs = {d["name"]: d for d in hg.list_devices()}
        router = devs["Livebox"]
        hue_hub = devs["Boitier A"]
        somfy_hub = devs["Boitier B"]
        assert router["parent_id"] == ""
        assert hue_hub["parent_id"] == router["id_exo"]
        assert somfy_hub["parent_id"] == router["id_exo"]
        assert devs["Évier"]["parent_id"] == hue_hub["id_exo"]
        assert devs["Évier"]["integration"] == "hue"
        assert devs["Fenêtre évier"]["parent_id"] == somfy_hub["id_exo"]
        assert devs["Fenêtre évier"]["integration"] == "overkiz"
        assert devs["Echo Salon"]["parent_id"] == router["id_exo"]
        assert devs["Orange Livebox Download speed"]["parent_id"] == ""

    def test_parent_links_missing_hub_falls_back_to_router(self, tmp_path):
        hubs = tmp_path / "hubs.json"
        hubs.write_text(json.dumps({"hue": "AA:BB:CC:DD:EE:99"}), encoding="utf-8")
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json", hubs_path=hubs)
        hg.merge_devices("domotic", [
            self._ha_light(
                id_origin="ha:light.salon", source="other", name="Salon",
                integration="hue",
            ),
            self._ha_light(
                id_origin="ha:sensor.salon_illuminance", source="other",
                type="sensor", name="Illuminance", integration="hue",
                capabilities=[], state={},
            ),
            self._ha_light(
                id_origin="ha:sensor.orange_livebox_download_speed", source="other",
                type="sensor", name="Debit Livebox", integration="upnp",
                capabilities=[], state={},
            ),
        ])
        hg.merge_devices("network", [self._net_device(
            mac="C8:7F:2B:C5:2F:D0", ip="192.168.1.1", type="router",
            name="Livebox",
        )])
        devs = {d["name"]: d for d in hg.list_devices()}
        router = devs["Livebox"]
        # Pas de hub Hue : les appareils Hue restent visibles sous la box.
        assert devs["Salon"]["parent_id"] == router["id_exo"]
        assert devs["Illuminance"]["parent_id"] == router["id_exo"]
        # Capteur autonome de la box : toujours hors organigramme.
        assert devs["Debit Livebox"]["parent_id"] == ""

    def test_parent_links_no_name_or_vendor_fallback(self, tmp_path):
        hubs = tmp_path / "hubs.json"
        hubs.write_text(json.dumps({"hue": "EC:B5:FA:94:86:4B"}), encoding="utf-8")
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json", hubs_path=hubs)
        hg.merge_devices("domotic", [
            self._ha_light(
                id_origin="ha:light.salon", source="other", name="Salon",
                integration="hue",
            ),
            self._ha_light(
                id_origin="ha:cover.salon", source="other", type="shutter",
                name="Volet", integration="overkiz",
                capabilities=["on_off", "position"], state={},
            ),
        ])
        hg.merge_devices("network", [
            self._net_device(mac="C8:7F:2B:C5:2F:D0", ip="192.168.1.1",
                             type="router", name="Box"),
            self._net_device(mac="EC:B5:FA:94:86:4B", ip="192.168.1.10",
                             type="bridge", name="Hue sans config",
                             vendor="Fabricant A"),
            self._net_device(mac="30:76:F5:B0:A6:98", ip="192.168.1.11",
                             type="shutter", name="Somfy box",
                             vendor="Espressif Inc."),
        ])
        devs = {d["name"]: d for d in hg.list_devices()}
        box = devs["Box"]
        assert devs["Salon"]["parent_id"] == devs["Hue sans config"]["id_exo"]
        # Integration absente de la config : aucun repli par nom ou vendeur.
        assert devs["Volet"]["parent_id"] == box["id_exo"]

    def test_hubs_config_accepts_id_exo(self, tmp_path):
        hubs = tmp_path / "hubs.json"
        hubs.write_text("{}", encoding="utf-8")
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json", hubs_path=hubs)
        hg.merge_devices("domotic", [self._ha_light(
            id_origin="ha:light.salon", source="other", name="Salon",
            integration="hue",
        )])
        hg.merge_devices("network", [
            self._net_device(mac="C8:7F:2B:C5:2F:D0", ip="192.168.1.1",
                             type="router", name="Box"),
            self._net_device(mac="EC:B5:FA:94:86:4B", ip="192.168.1.10",
                             type="bridge", name="Boitier"),
        ])
        devs = {d["name"]: d for d in hg.list_devices()}
        hub_id = devs["Boitier"]["id_exo"]
        hubs.write_text(json.dumps({"hue": hub_id}), encoding="utf-8")
        hg._load_hubs()
        hg._refresh_parent_links()
        devs = {d["name"]: d for d in hg.list_devices()}
        assert devs["Salon"]["parent_id"] == hub_id

    def test_link_file_formats(self, tmp_path):
        flat = tmp_path / "flat.json"
        flat.write_text(json.dumps({
            "AA:BB:CC:DD:EE:01": "light.salon",
            "192.168.1.20": "cover.salon",
        }), encoding="utf-8")
        assert HomeGraphManager(ha_map_path=flat).get_ha_links() == {
            "mac:AA:BB:CC:DD:EE:01": "ha:light.salon",
            "ip:192.168.1.20": "ha:cover.salon",
        }

        listed = tmp_path / "links.json"
        listed.write_text(json.dumps({"links": [
            {"mac": "AA:BB:CC:DD:EE:02", "ip": "192.168.1.21",
             "entity_id": "switch.prise"},
        ]}), encoding="utf-8")
        assert HomeGraphManager(ha_map_path=listed).get_ha_links() == {
            "mac:AA:BB:CC:DD:EE:02": "ha:switch.prise",
            "ip:192.168.1.21": "ha:switch.prise",
        }

        broken = tmp_path / "broken.json"
        broken.write_text("{invalid", encoding="utf-8")
        assert HomeGraphManager(ha_map_path=broken).get_ha_links() == {}

    @pytest.mark.asyncio
    async def test_refresh_all_links_network_to_ha(self):
        hg = HomeGraphManager()

        async def fake_query(connector, action, params=None, timeout=None):
            if connector == "domotic" and action == "list_devices":
                return {"ok": True, "data": {"devices": [
                    self._ha_light(mac="AA:BB:CC:DD:EE:01", ip="192.168.1.10"),
                ]}}
            if connector == "network" and action == "scan":
                return {"ok": True, "data": {
                    "devices": [self._net_device()], "topology": {"links": []},
                }}
            return None

        hg._query_connector = fake_query  # type: ignore[method-assign]
        await hg.refresh_all()
        net = [d for d in hg.list_devices() if d["source"] == "network"][0]
        assert net["ha_entity"] == "ha:light.salon"
        assert "brightness" in net["capabilities"]
        assert net["state"]["on"] is True

    @pytest.mark.asyncio
    async def test_apply_command_on_network_device_routes_to_ha_entity(self):
        hg = HomeGraphManager()
        routed = []

        async def fake_query(connector, action, params=None, timeout=None):
            if action == "apply_command":
                routed.append((connector, params.get("device_id"),
                               params.get("command"), params.get("value"),
                               params.get("params")))
                return {"ok": True, "data": {"state": {"on": False}}}
            return None

        hg._query_connector = fake_query  # type: ignore[method-assign]
        hg.merge_devices("domotic", [self._ha_light(mac="AA:BB:CC:DD:EE:01")])
        hg.merge_devices("network", [self._net_device()])
        hg.sync_ha_links()
        by_source = {d["source"]: d for d in hg.list_devices()}
        net_id = by_source["network"]["id_exo"]
        ha_id = by_source["hue"]["id_exo"]

        res = await hg.apply_command(net_id, "turn_off")
        assert res["ok"] is True
        assert routed == [("domotic", "ha:light.salon", "turn_off", None, None)]
        assert hg.get_device(net_id)["state"]["on"] is False
        assert hg.get_device(ha_id)["state"]["on"] is False

    @pytest.mark.asyncio
    async def test_apply_command_forwards_params_and_uses_ip_link(self):
        hg = HomeGraphManager()
        hg.register_ha_link(ip="192.168.1.20", entity_id="cover.salon")
        hg.merge_devices("network", [self._net_device(
            mac="AA:BB:CC:DD:EE:02", ip="192.168.1.20", type="shutter",
        )])
        routed = []

        async def fake_query(connector, action, params=None, timeout=None):
            if action == "apply_command":
                routed.append((connector, params.get("device_id"),
                               params.get("command"), params.get("params")))
                # Forme reelle du connecteur domotic : state a la racine.
                return {"ok": True, "state": {"position": 50}}
            return None

        hg._query_connector = fake_query  # type: ignore[method-assign]
        net_id = hg.list_devices()[0]["id_exo"]
        res = await hg.apply_command(net_id, "set_position", {"value": 50})
        assert res["ok"] is True
        assert routed == [("domotic", "ha:cover.salon", "set_position", {"value": 50})]
        assert hg.get_device(net_id)["state"]["position"] == 50

    @pytest.mark.asyncio
    async def test_refresh_device_network_routes_to_ha_entity(self):
        hg = HomeGraphManager()
        hg.register_ha_link(ip="192.168.1.10", entity_id="light.salon")
        hg.merge_devices("network", [self._net_device()])
        routed = []

        async def fake_query(connector, action, params=None, timeout=None):
            if action == "get_state":
                routed.append((connector, params.get("device_id")))
                return {"ok": True, "data": {"state": {"on": True, "brightness": 55}}}
            return None

        hg._query_connector = fake_query  # type: ignore[method-assign]
        net_id = hg.list_devices()[0]["id_exo"]
        res = await hg.refresh_device(net_id)
        assert res["ok"] is True
        assert routed == [("domotic", "ha:light.salon")]
        assert hg.get_device(net_id)["state"]["brightness"] == 55

    def test_ha_entity_persisted_for_offline_network_device(self, tmp_path):
        state_file = tmp_path / "homegraph_state.json"
        hg = HomeGraphManager(state_path=state_file)
        hg.merge_devices("domotic", [self._ha_light(mac="AA:BB:CC:DD:EE:01")])
        hg.merge_devices("network", [self._net_device()])
        hg.sync_ha_links()
        hg.mark_missing_offline("network", [])
        hg.mark_missing_offline("network", [])
        restored = HomeGraphManager(state_path=state_file).list_devices()
        net = [d for d in restored if d["source"] == "network"][0]
        assert net["online"] is False
        assert net["ha_entity"] == "ha:light.salon"
        assert "on_off" in net["capabilities"]

    @pytest.mark.asyncio
    async def test_ws_link_ha_entity_and_list_links(self, tmp_path):
        from domotique.homegraph_server import handle_client
        # Fichier de liens vide : le test ne depend pas de la config locale.
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json")

        ws = _FakeWS([
            json.dumps({"action": "link_ha_entity", "params": {
                "mac": "aa:bb:cc:dd:ee:01", "entity_id": "light.salon",
            }}),
            json.dumps({"action": "list_ha_links"}),
        ])
        await handle_client(ws, hg)
        assert ws.sent[1]["ok"] is True
        assert ws.sent[1]["data"]["links"]["mac:AA:BB:CC:DD:EE:01"] == "ha:light.salon"
        assert ws.sent[2]["data"]["links"]["mac:AA:BB:CC:DD:EE:01"] == "ha:light.salon"
        assert "link_ha_entity" in hg.capabilities()
        assert hg.metadata()["ha_links_count"] == 1

    def test_automation_not_linked(self, tmp_path):
        # Fichier de liens vide : independant de la config locale.
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json")
        hg.merge_devices("domotic", [self._ha_light(
            id_origin="ha:switch.hue_bridge_automation_quitter_le_domicile",
            source="hue", type="automation", name="Quitter le domicile",
            capabilities=["on_off"], state={"on": True},
            mac="aa:bb:cc:dd:ee:01", ip="192.168.1.10",
        )])
        hg.merge_devices("network", [self._net_device(type="plug")])
        hg.sync_ha_links()
        net = [d for d in hg.list_devices() if d["source"] == "network"][0]
        assert net["ha_entity"] == ""
        assert "on_off" not in net["capabilities"]
        assert hg.get_ha_links() == {}

    def test_sensor_not_linked(self, tmp_path):
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json")
        hg.merge_devices("domotic", [self._ha_light(
            id_origin="ha:sensor.orange_livebox_upload_speed",
            source="other", type="sensor", name="Orange Livebox Upload speed",
            capabilities=[], state={},
            mac="aa:bb:cc:dd:ee:01", ip="192.168.1.10",
        )])
        hg.merge_devices("network", [self._net_device(type="plug")])
        hg.sync_ha_links()
        net = [d for d in hg.list_devices() if d["source"] == "network"][0]
        assert net["ha_entity"] == ""
        assert "on_off" not in net["capabilities"]
        assert hg.get_ha_links() == {}

    def test_bridge_not_linked(self, tmp_path):
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json")
        hg.merge_devices("domotic", [self._ha_light(
            type="light", mac="aa:bb:cc:dd:ee:01", ip="192.168.1.10",
        )])
        hg.merge_devices("network", [self._net_device(
            type="bridge", name="Philips HUE HUB",
        )])
        hg.sync_ha_links()
        net = [d for d in hg.list_devices() if d["source"] == "network"][0]
        assert net["ha_entity"] == ""
        assert "on_off" not in net["capabilities"]
        assert hg.get_ha_links() == {}

    def test_router_not_linked(self, tmp_path):
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json")
        hg.merge_devices("domotic", [self._ha_light(
            type="plug", mac="aa:bb:cc:dd:ee:01", ip="192.168.1.10",
        )])
        hg.merge_devices("network", [self._net_device(
            type="router", name="Livebox",
        )])
        hg.sync_ha_links()
        net = [d for d in hg.list_devices() if d["source"] == "network"][0]
        assert net["ha_entity"] == ""
        assert "on_off" not in net["capabilities"]
        assert hg.get_ha_links() == {}

    def test_manual_link_not_overwritten(self, tmp_path):
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json")
        hg.register_ha_link(mac="AA:BB:CC:DD:EE:01", ip="192.168.1.10",
                            entity_id="cover.salon_baie_vitree")
        hg.merge_devices("domotic", [self._ha_light(
            mac="aa:bb:cc:dd:ee:01", ip="192.168.1.10",
        )])
        hg.merge_devices("network", [self._net_device(
            type="shutter", name="Somfy box",
        )])
        hg.sync_ha_links()
        links = hg.get_ha_links()
        assert links["mac:AA:BB:CC:DD:EE:01"] == "ha:cover.salon_baie_vitree"
        assert links["ip:192.168.1.10"] == "ha:cover.salon_baie_vitree"
        net = [d for d in hg.list_devices() if d["source"] == "network"][0]
        assert net["ha_entity"] == "ha:cover.salon_baie_vitree"

    def test_tv_linked_to_media_player(self, tmp_path):
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json")
        hg.merge_devices("domotic", [self._ha_light(
            id_origin="ha:media_player.tele_tq65qe1dauxxc",
            source="other", type="tv", name="Télé (TQ65QE1DAUXXC)",
            capabilities=["mute", "on_off", "source", "volume"],
            state={"on": True, "volume": 15},
            mac="28:e6:a9:61:c9:7a", ip="192.168.1.16",
        )])
        hg.merge_devices("network", [self._net_device(
            mac="28:E6:A9:61:C9:7A", ip="192.168.1.16", type="tv",
            name="Télévision",
        )])
        hg.sync_ha_links()
        net = [d for d in hg.list_devices() if d["source"] == "network"][0]
        assert net["ha_entity"] == "ha:media_player.tele_tq65qe1dauxxc"
        assert {"mute", "on_off", "source", "volume"} <= set(net["capabilities"])
        assert net["state"]["on"] is True
        assert net["state"]["volume"] == 15
        links = hg.get_ha_links()
        assert links["mac:28:E6:A9:61:C9:7A"] == "ha:media_player.tele_tq65qe1dauxxc"
        assert links["ip:192.168.1.16"] == "ha:media_player.tele_tq65qe1dauxxc"

    def test_soundbar_linked_to_ha_media_player_without_mac(self, tmp_path):
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json")
        hg.merge_devices("domotic", [self._ha_light(
            id_origin="ha:media_player.q_series_soundbar",
            source="other", type="soundbar", name="Q-Series Soundbar",
            capabilities=["mute", "on_off", "source", "volume"],
            state={"on": False, "volume": 20}, vendor="Samsung",
        )])
        hg.merge_devices("network", [self._net_device(
            mac="B0:E4:5C:34:B1:16", ip="192.168.1.15", type="soundbar",
            name="Barre de son", vendor="Samsung Electronics Co.,Ltd",
        )])
        hg.sync_ha_links()
        net = [d for d in hg.list_devices() if d["source"] == "network"][0]
        assert net["ha_entity"] == "ha:media_player.q_series_soundbar"
        assert {"mute", "on_off", "source", "volume"} <= set(net["capabilities"])
        assert net["state"]["volume"] == 20
        # La carte HA liee disparait de la page Appareils.
        names = [d["name"] for d in hg.list_gui_devices()]
        assert "Barre de son" in names
        assert "Q-Series Soundbar" not in names

    def test_gui_devices_keeps_two_real_tvs(self, tmp_path):
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json")
        hg.merge_devices("domotic", [
            self._ha_light(
                id_origin="ha:media_player.tele_salon", source="other", type="tv",
                name="Télé salon", capabilities=["on_off"], state={"on": False},
                room_id="salon",
            ),
            self._ha_light(
                id_origin="ha:media_player.tele_salon_2", source="other", type="tv",
                name="Télé salon 2", capabilities=["on_off"], state={"on": False},
                room_id="salon",
            ),
        ])
        names = [d["name"] for d in hg.list_gui_devices()]
        # Deux vraies TV dans la meme piece : aucune n'est masquee.
        assert "Télé salon" in names
        assert "Télé salon 2" in names

    def test_prune_missing_ha_removes_only_absent_entities(self, tmp_path):
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json")
        hg.merge_devices("domotic", [
            self._ha_light(id_origin="ha:light.salon", name="Salon"),
            self._ha_light(
                id_origin="ha:media_player.tele", source="other", type="tv",
                name="Télé", capabilities=["on_off"], state={"on": False},
            ),
        ])
        removed = hg.prune_missing_ha([
            {"id_origin": "ha:light.salon"},
        ])
        assert removed == 1
        origins = {d["id_origin"] for d in hg.list_devices()}
        assert "ha:light.salon" in origins
        assert "ha:media_player.tele" not in origins

    def test_gui_devices_keeps_distinct_media_players(self, tmp_path):
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json")
        hg.merge_devices("domotic", [self._ha_light(
            id_origin="ha:media_player.tv_salon", source="other", type="tv",
            name="Télé salon", capabilities=["on_off"], state={},
            room_id="salon",
        )])
        hg.merge_devices("network", [self._net_device(
            mac="AA:BB:CC:DD:EE:11", ip="192.168.1.31", type="tv",
            name="Télé chambre", room_id="chambre",
        )])
        names = [d["name"] for d in hg.list_gui_devices()]
        assert "Télé salon" in names and "Télé chambre" in names

    @pytest.mark.asyncio
    async def test_gui_state_hides_ha_card_linked_to_network(self, tmp_path):
        from domotique.homegraph_server import handle_client
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json")
        hg.merge_devices("domotic", [
            self._ha_light(
                id_origin="ha:switch.platine", source="other", type="plug",
                name="Platine", capabilities=["on_off"], state={"on": True},
                mac="20:23:51:fd:be:7e", ip="192.168.1.20",
            ),
            self._ha_light(
                id_origin="ha:light.cuisine", source="other", type="light",
                name="Cuisine",
            ),
        ])
        hg.merge_devices("network", [self._net_device(
            mac="20:23:51:FD:BE:7E", ip="192.168.1.20", type="plug",
            name="Prise Platine",
        )])
        hg.sync_ha_links()
        ws = _FakeWS([json.dumps({"action": "gui_state"})])
        await handle_client(ws, hg)
        names = [d["name"] for d in ws.sent[1]["data"]["devices"]]
        assert "Prise Platine" in names
        assert "Cuisine" in names
        # Carte HA liee a une carte reseau : absente de la page Appareils.
        assert "Platine" not in names
        # Le store complet garde les deux cartes (commandes, scenarios).
        all_names = [d["name"] for d in hg.list_devices()]
        assert "Platine" in all_names and "Prise Platine" in all_names

    def test_network_plug_linked_to_ha_light_becomes_light(self, tmp_path):
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json")
        hg.merge_devices("domotic", [
            self._ha_light(
                id_origin="ha:light.applique", source="other", type="light",
                name="Applique", mac="30:68:93:ce:b8:9f", ip="192.168.1.22",
            ),
            self._ha_light(
                id_origin="ha:switch.bureau", source="other", type="plug",
                name="Bureau", capabilities=["on_off"], state={"on": True},
                mac="e4:fa:c4:a9:d9:27", ip="192.168.1.24",
            ),
        ])
        hg.merge_devices("network", [
            self._net_device(mac="30:68:93:CE:B8:9F", ip="192.168.1.22",
                             type="plug", name="Applique Salon"),
            self._net_device(mac="E4:FA:C4:A9:D9:27", ip="192.168.1.24",
                             type="plug", name="Prise Bureau"),
        ])
        hg.sync_ha_links()
        by_name = {d["name"]: d for d in hg.list_devices()
                   if d["source"] == "network"}
        # Ampoule vue "plug" par le scan reseau : la carte suit l'entite HA.
        assert by_name["Applique Salon"]["type"] == "light"
        assert by_name["Applique Salon"]["ha_entity"] == "ha:light.applique"
        # Une vraie prise garde son type plug.
        assert by_name["Prise Bureau"]["type"] == "plug"

    def test_network_card_takes_room_of_linked_ha_entity(self, tmp_path):
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json",
                              room_overrides_path=tmp_path / "rooms.json")
        hg.merge_rooms([{"id": "salon", "name": "Salon"},
                        {"id": "chambre", "name": "Chambre"}])
        hg.merge_devices("domotic", [self._ha_light(
            id_origin="ha:light.applique", source="other", type="light",
            name="Applique", room_id="salon",
            mac="30:68:93:ce:b8:9f", ip="192.168.1.22",
        )])
        hg.merge_devices("network", [
            self._net_device(mac="30:68:93:CE:B8:9F", ip="192.168.1.22",
                             type="plug", name="Applique Salon"),
            self._net_device(mac="AA:BB:CC:DD:EE:02", ip="192.168.1.23",
                             type="plug", name="Prise Chambre", room_id="chambre"),
        ])
        hg.sync_ha_links()
        by_name = {d["name"]: d for d in hg.list_devices()
                   if d["source"] == "network"}
        assert by_name["Applique Salon"]["room_id"] == "salon"
        # Une carte reseau qui a deja une piece la garde.
        assert by_name["Prise Chambre"]["room_id"] == "chambre"
        salon = [r for r in hg.list_rooms() if r["id"] == "salon"][0]
        assert by_name["Applique Salon"]["id_exo"] in salon["device_ids"]

    @pytest.mark.asyncio
    async def test_manual_room_persists_and_overrides_ha_room(self, tmp_path):
        from domotique.homegraph_server import handle_client
        links = tmp_path / "links.json"
        overrides = tmp_path / "rooms.json"
        hg = HomeGraphManager(ha_map_path=links, room_overrides_path=overrides)
        hg.merge_rooms([{"id": "salon", "name": "Salon"},
                        {"id": "chambre", "name": "Chambre"}])
        hg.merge_devices("domotic", [self._ha_light(
            id_origin="ha:light.applique", source="other", type="light",
            name="Applique", room_id="salon",
            mac="30:68:93:ce:b8:9f", ip="192.168.1.22",
        )])
        hg.merge_devices("network", [self._net_device(
            mac="30:68:93:CE:B8:9F", ip="192.168.1.22",
            type="plug", name="Applique Salon",
        )])
        hg.sync_ha_links()
        net = [d for d in hg.list_devices() if d["source"] == "network"][0]
        # Changement de piece via le WS (comme la GUI).
        ws = _FakeWS([json.dumps({"action": "assign_room", "params": {
            "id_exo": net["id_exo"], "room_id": "chambre",
        }})])
        await handle_client(ws, hg)
        assert ws.sent[1]["ok"] is True
        assert ws.sent[1]["data"]["assigned"] is True
        assert overrides.exists()
        # Apres un redemarrage + refresh, la piece choisie prime sur HA.
        hg2 = HomeGraphManager(ha_map_path=links, room_overrides_path=overrides)
        hg2.merge_rooms([{"id": "salon", "name": "Salon"},
                         {"id": "chambre", "name": "Chambre"}])
        hg2.merge_devices("domotic", [self._ha_light(
            id_origin="ha:light.applique", source="other", type="light",
            name="Applique", room_id="salon",
            mac="30:68:93:ce:b8:9f", ip="192.168.1.22",
        )])
        hg2.merge_devices("network", [self._net_device(
            mac="30:68:93:CE:B8:9F", ip="192.168.1.22",
            type="plug", name="Applique Salon",
        )])
        hg2.sync_ha_links()
        hg2._apply_room_overrides()
        net2 = [d for d in hg2.list_devices() if d["source"] == "network"][0]
        assert net2["room_id"] == "chambre"

    def test_network_card_takes_vendor_of_linked_ha_entity(self, tmp_path):
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json",
                              room_overrides_path=tmp_path / "rooms.json")
        hg.merge_devices("domotic", [
            self._ha_light(
                id_origin="ha:light.applique", source="other", type="light",
                name="Applique", vendor="TP-Link",
                mac="30:68:93:ce:b8:9f", ip="192.168.1.22",
            ),
            self._ha_light(
                id_origin="ha:light.cuisine", source="other", type="light",
                name="Cuisine", vendor="Signify Netherlands B.V.",
                mac="aa:bb:cc:dd:ee:09", ip="192.168.1.29",
            ),
        ])
        hg.merge_devices("network", [
            self._net_device(mac="30:68:93:CE:B8:9F", ip="192.168.1.22",
                             type="plug", name="Applique Salon", vendor=""),
            self._net_device(mac="AA:BB:CC:DD:EE:09", ip="192.168.1.29",
                             type="plug", name="Lampe cuisine", vendor="OUI Vendor"),
        ])
        hg.sync_ha_links()
        by_name = {d["name"]: d for d in hg.list_devices()
                   if d["source"] == "network"}
        assert by_name["Applique Salon"]["vendor"] == "TP-Link"
        # Un vendor deja connu par le lookup OUI n'est pas ecrase par HA.
        assert by_name["Lampe cuisine"]["vendor"] == "OUI Vendor"

    def test_camera_linked_to_ha_camera_by_name(self, tmp_path):
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json")
        hg.merge_rooms([{"id": "salon", "name": "Salon"}])
        hg.merge_devices("domotic", [self._ha_light(
            id_origin="ha:camera.salon_1", source="other", type="camera",
            name="Salon 1", capabilities=["snapshot", "stream"],
            state={"on": True}, room_id="salon",
            mac="0c:a6:4c:27:95:59", ip="",
        )])
        hg.merge_devices("network", [self._net_device(
            mac="0C:A6:4C:05:18:B4", ip="192.168.1.31", type="camera",
            name="Caméra Salon 1", source="network",
        )])
        hg.sync_ha_links()
        net = next(d for d in hg.list_devices()
                   if d["source"] == "network" and d["type"] == "camera")
        assert net["ha_entity"] == "ha:camera.salon_1"
        assert {"snapshot", "stream"} <= set(net["capabilities"])
        assert net["room_id"] == "salon"
        names = [d["name"] for d in hg.list_gui_devices()
                 if d["type"] == "camera"]
        assert names == ["Caméra Salon 1"]

    def test_camera_linked_by_explicit_name_rule(self, tmp_path):
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json")
        hg.merge_devices("domotic", [
            self._ha_light(
                id_origin="ha:camera.ext_ouest", source="other", type="camera",
                name="EXT Ouest", capabilities=["snapshot"], state={"on": True},
                mac="94:ec:13:63:84:02",
            ),
        ])
        hg.merge_devices("network", [
            self._net_device(mac="94:EC:13:28:79:C8", ip="192.168.1.30",
                             type="camera", name="Caméra Exterieur", source="network"),
        ])
        hg.sync_ha_links()
        by_name = {d["name"]: d for d in hg.list_gui_devices()
                   if d["type"] == "camera"}
        assert set(by_name) == {"Caméra Exterieur"}
        assert by_name["Caméra Exterieur"]["ha_entity"] == "ha:camera.ext_ouest"

    def test_gui_hides_cloud_camera_duplicate_of_network_camera(self, tmp_path):
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json")
        hg.merge_devices("domotic", [self._ha_light(
            id_origin="ha:camera.ext_ouest", source="other", type="camera",
            name="EXT Ouest", capabilities=["snapshot", "stream"],
            state={"on": True}, room_id="salon",
            mac="94:ec:13:63:84:02",
        )])
        hg.merge_devices("network", [self._net_device(
            mac="94:EC:13:28:79:C8", ip="192.168.1.30", type="camera",
            name="Caméra Exterieur", source="network",
        )])
        hg.merge_devices("camera", [{
            "id": "ezviz:BE3540663", "id_origin": "ezviz:BE3540663",
            "source": "ezviz", "type": "camera", "name": "EXT Ouest",
            "ip": "192.168.1.30", "mac": "94:EC:13:63:84:02",
            "cloud": True,
        }])
        hg.sync_ha_links()
        cams = [d for d in hg.list_gui_devices() if d["type"] == "camera"]
        assert [d["source"] for d in cams] == ["network"]
        # La carte cloud reste dans le store complet (commandes EZVIZ).
        all_cams = [d for d in hg.list_devices() if d["type"] == "camera"]
        assert any(d["source"] == "ezviz" for d in all_cams)

    def test_camera_not_linked_when_only_one_left_each_side(self, tmp_path):
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json")
        hg.merge_devices("domotic", [self._ha_light(
            id_origin="ha:camera.salon_1", source="other", type="camera",
            name="Salon 1", capabilities=["snapshot"], state={"on": True},
            mac="0c:a6:4c:27:95:59",
        )])
        hg.merge_devices("network", [self._net_device(
            mac="94:EC:13:28:79:C8", ip="192.168.1.30",
            type="camera", name="Caméra Inconnue", source="network",
        )])
        hg.sync_ha_links()
        # Un seul reste de chaque cote, mais aucun nom ne correspond : pas de lien.
        net = next(d for d in hg.list_devices() if d["source"] == "network")
        assert net["ha_entity"] == ""
        assert len([d for d in hg.list_gui_devices()
                    if d["type"] == "camera"]) == 2

    def test_cameras_not_linked_when_ambiguous(self, tmp_path):
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json")
        hg.merge_devices("domotic", [
            self._ha_light(id_origin="ha:camera.a", source="other", type="camera",
                           name="Caméra A", capabilities=[], state={}, mac="AA:01"),
            self._ha_light(id_origin="ha:camera.b", source="other", type="camera",
                           name="Caméra B", capabilities=[], state={}, mac="AA:02"),
        ])
        hg.merge_devices("network", [
            self._net_device(mac="BB:01", ip="192.168.1.41", type="camera",
                             name="Caméra X", source="network"),
            self._net_device(mac="BB:02", ip="192.168.1.42", type="camera",
                             name="Caméra Y", source="network"),
        ])
        hg.sync_ha_links()
        nets = [d for d in hg.list_devices() if d["source"] == "network"]
        assert all(not d["ha_entity"] for d in nets)
        assert len([d for d in hg.list_gui_devices() if d["type"] == "camera"]) == 4

    def test_ezviz_network_camera_merged_into_network_card(self, tmp_path):
        hg = HomeGraphManager(ha_map_path=tmp_path / "links.json")
        hg.merge_devices("network", [self._net_device(
            id_origin="0C:A6:4C:05:18:B4", mac="0C:A6:4C:05:18:B4",
            ip="192.168.1.31", type="camera", name="Caméra Salon 1",
            source="network",
        )])
        hg.merge_devices("camera", [{
            "id": "net:0C:A6:4C:05:18:B4",
            "id_origin": "0C:A6:4C:05:18:B4",
            "source": "network", "type": "camera",
            "name": "Caméra Salon 1", "mac": "0C:A6:4C:05:18:B4",
            "ip": "192.168.1.31", "vendor": "EZVIZ", "cloud": False,
        }])
        cams = [d for d in hg.list_gui_devices() if d["type"] == "camera"]
        assert len(cams) == 1
        assert cams[0]["source"] == "network"


# ═══════════════════════════════════════════════════════
#  Tests DomoticService — MAC/IP depuis les registres HA
# ═══════════════════════════════════════════════════════

from domotique.domotic_service import DomoticService


class TestDomoticServiceHARegistries:
    def test_entity_device_uses_registry_mac_and_ip(self):
        svc = DomoticService()
        svc._entity_registry = {
            "light.salon": {"entity_id": "light.salon", "device_id": "dev1",
                             "unique_id": "abc"},
        }
        svc._device_registry = {
            "dev1": {"id": "dev1", "connections": [
                ["mac", "aa:bb:cc:dd:ee:01"], ["ip", "192.168.1.10"],
            ]},
        }
        dev = svc._ha_entity_to_device({
            "entity_id": "light.salon", "state": "on",
            "attributes": {"friendly_name": "Lampe salon",
                           "supported_color_modes": ["brightness"]},
        })
        assert dev["id_origin"] == "ha:light.salon"
        assert dev["mac"] == "AA:BB:CC:DD:EE:01"
        assert dev["ip"] == "192.168.1.10"
        assert set(dev["capabilities"]) == {"on_off", "brightness"}

    def test_entity_integration_from_registry_platform(self):
        svc = DomoticService()
        svc._entity_registry = {
            "light.salon": {"entity_id": "light.salon", "platform": "hue"},
            "cover.cuisine": {"entity_id": "cover.cuisine", "platform": "overkiz"},
        }
        svc._device_registry = {}
        light = svc._ha_entity_to_device({
            "entity_id": "light.salon", "state": "on", "attributes": {},
        })
        cover = svc._ha_entity_to_device({
            "entity_id": "cover.cuisine", "state": "open", "attributes": {},
        })
        assert light["integration"] == "hue"
        assert cover["integration"] == "overkiz"

    def test_entity_mac_from_unique_id(self):
        svc = DomoticService()
        svc._entity_registry = {
            "switch.prise": {"entity_id": "switch.prise", "device_id": "",
                             "unique_id": "AA:BB:CC:DD:EE:02"},
        }
        svc._device_registry = {}
        dev = svc._ha_entity_to_device({
            "entity_id": "switch.prise", "state": "off", "attributes": {},
        })
        assert dev["mac"] == "AA:BB:CC:DD:EE:02"
        assert dev["ip"] == ""

    def test_entity_ip_from_attribute_and_cover_position(self):
        svc = DomoticService()
        dev = svc._ha_entity_to_device({
            "entity_id": "cover.salon", "state": "open",
            "attributes": {"ip_address": "192.168.1.30", "current_position": 42,
                           "supported_features": 15},
        })
        assert dev["type"] == "shutter"
        assert dev["ip"] == "192.168.1.30"
        assert "position" in dev["capabilities"]
        assert dev["state"] == {"on": True, "position": 42}

    def test_ha_command_ok_cover(self):
        before = {"state": "closed", "attributes": {"current_position": 0}}
        # Position atteinte : succes.
        assert DomoticService._ha_command_ok(
            "cover", {"position": 50}, before,
            {"state": "open", "attributes": {"current_position": 50}}) is True
        # Volet en mouvement : la position a quitte sa valeur initiale.
        assert DomoticService._ha_command_ok(
            "cover", {"position": 50}, before,
            {"state": "opening", "attributes": {"current_position": 20}}) is True
        # Echec Somfy : HA revient a l'etat initial, rien n'a bouge.
        assert DomoticService._ha_command_ok(
            "cover", {"position": 50}, before,
            {"state": "closed", "attributes": {"current_position": 0}}) is False
        assert DomoticService._ha_command_ok(
            "cover", {"command": "open"}, before,
            {"state": "closed", "attributes": {"current_position": 0}}) is False
        assert DomoticService._ha_command_ok(
            "cover", {"command": "open"}, before,
            {"state": "opening", "attributes": {"current_position": 10}}) is True
        # Deja ferme : la demande de fermeture est deja satisfaite.
        assert DomoticService._ha_command_ok(
            "cover", {"command": "close"}, before,
            {"state": "closed", "attributes": {"current_position": 0}}) is True
        assert DomoticService._ha_command_ok(
            "cover", {"command": "stop"}, before,
            {"state": "opening", "attributes": {"current_position": 10}}) is True

    def test_ha_command_ok_light(self):
        assert DomoticService._ha_command_ok(
            "light", {"on": True}, {"state": "off"}, {"state": "on"}) is True
        assert DomoticService._ha_command_ok(
            "light", {"on": True}, {"state": "off"}, {"state": "off"}) is False
        # Attribut seul : l'etat doit avoir change.
        before = {"state": "on", "attributes": {"brightness": 100}}
        assert DomoticService._ha_command_ok(
            "light", {"brightness": 80}, before,
            {"state": "on", "attributes": {"brightness": 200}}) is True
        assert DomoticService._ha_command_ok(
            "light", {"brightness": 80}, before,
            {"state": "on", "attributes": {"brightness": 100}}) is False

    @pytest.mark.asyncio
    async def test_set_state_cover_no_effect_returns_error(self, monkeypatch):
        monkeypatch.setattr("domotique.domotic_service.COMMAND_CONFIRM_POLL", 0.01)
        monkeypatch.setattr("domotique.domotic_service.COMMAND_CONFIRM_DELAY", 0.0)
        monkeypatch.setattr("domotique.domotic_service.COMMAND_CONFIRM_ATTEMPTS", 3)
        svc = DomoticService()
        svc._ha_url = "http://ha"
        svc._ha_token = "tok"
        closed = {"entity_id": "cover.baie", "state": "closed",
                  "attributes": {"current_position": 0}}
        sent = {}

        async def fake_get(endpoint):
            return closed

        async def fake_post(endpoint, data):
            sent["endpoint"] = endpoint
            sent["position"] = data.get("position")
            return []

        monkeypatch.setattr(svc, "_ha_get", fake_get)
        monkeypatch.setattr(svc, "_ha_post", fake_post)
        res = await svc.set_state("ha:cover.baie", {"position": 50})
        assert sent == {"endpoint": "services/cover/set_cover_position",
                        "position": 50}
        assert res["ok"] is False
        assert res["state"] == {"on": False, "position": 0}
        assert "error" in res

    @pytest.mark.asyncio
    async def test_set_state_cover_moving_returns_real_state(self, monkeypatch):
        monkeypatch.setattr("domotique.domotic_service.COMMAND_CONFIRM_POLL", 0.01)
        monkeypatch.setattr("domotique.domotic_service.COMMAND_CONFIRM_DELAY", 0.0)
        monkeypatch.setattr("domotique.domotic_service.COMMAND_CONFIRM_ATTEMPTS", 5)
        svc = DomoticService()
        svc._ha_url = "http://ha"
        svc._ha_token = "tok"
        reads = [
            {"state": "closed", "attributes": {"current_position": 0}},
            {"state": "opening", "attributes": {"current_position": 20}},
            {"state": "open", "attributes": {"current_position": 50}},
        ]

        async def fake_get(endpoint):
            return reads.pop(0)

        async def fake_post(endpoint, data):
            return []

        monkeypatch.setattr(svc, "_ha_get", fake_get)
        monkeypatch.setattr(svc, "_ha_post", fake_post)
        res = await svc.set_state("ha:cover.baie", {"position": 50})
        assert res == {"ok": True, "state": {"on": True, "position": 50}}

    @pytest.mark.asyncio
    async def test_list_scenes_filters_scene_domain(self, monkeypatch):
        svc = DomoticService()
        svc._ha_url = "http://ha"
        svc._ha_token = "tok"

        async def fake_get(endpoint):
            assert endpoint == "states"
            return [
                {"entity_id": "light.salon", "state": "off", "attributes": {}},
                {"entity_id": "scene.salon_lumineux", "state": "unknown",
                 "attributes": {"friendly_name": "Salon Lumineux",
                                "group_name": "Salon"}},
                {"entity_id": "scene.cuisine_attenue", "state": "unknown",
                 "attributes": {"friendly_name": "Cuisine Attenue"}},
            ]

        monkeypatch.setattr(svc, "_ha_get", fake_get)
        scenes = await svc.list_scenes()
        assert [s["entity_id"] for s in scenes] == [
            "scene.cuisine_attenue", "scene.salon_lumineux"]
        assert scenes[1]["name"] == "Salon Lumineux"
        assert scenes[1]["group_name"] == "Salon"

    @pytest.mark.asyncio
    async def test_set_state_scene_calls_scene_turn_on(self, monkeypatch):
        svc = DomoticService()
        svc._ha_url = "http://ha"
        svc._ha_token = "tok"
        sent = {}

        async def fake_post(endpoint, data):
            sent["endpoint"] = endpoint
            sent["data"] = data
            return []

        monkeypatch.setattr(svc, "_ha_post", fake_post)
        res = await svc.set_state("ha:scene.salon_lumineux", {"on": True})
        assert sent == {"endpoint": "services/scene/turn_on",
                        "data": {"entity_id": "scene.salon_lumineux"}}
        assert res == {"ok": True}

    def test_entity_none_attributes_do_not_crash(self):
        svc = DomoticService()
        # Entites Overkiz : brightness/color_temp/rgb_color peuvent valoir None.
        light = svc._ha_entity_to_device({
            "entity_id": "light.connectivity_kit_led", "state": "on",
            "attributes": {"brightness": None, "color_temp": None,
                           "rgb_color": None},
        })
        assert light["state"] == {"on": True}
        media = svc._ha_entity_to_device({
            "entity_id": "media_player.salon", "state": "playing",
            "attributes": {"volume_level": None, "source": None},
        })
        assert media["state"] == {"on": True}
        climate = svc._ha_entity_to_device({
            "entity_id": "climate.salon", "state": "heat",
            "attributes": {"temperature": None},
        })
        assert climate["state"] == {"on": True}

    def test_entity_types_switches_and_media_players(self):
        svc = DomoticService()
        cases = [
            ("switch.hue_bridge_automation_rentrer_a_la_maison", {}, "automation"),
            ("switch.salon_entree_motion_sensor_enabled", {}, "switch"),
            ("switch.prise_bureau", {}, "plug"),
            ("media_player.tele_tq65qe1dauxxc", {"friendly_name": "Télé"}, "tv"),
            ("media_player.salon", {"friendly_name": "Barre de son"}, "soundbar"),
            ("media_player.echo_salon", {}, "speaker"),
        ]
        for eid, attrs, expected in cases:
            dev = svc._ha_entity_to_device(
                {"entity_id": eid, "state": "on", "attributes": attrs})
            assert dev["type"] == expected, eid

    def test_cover_none_position_defaults_to_zero(self):
        svc = DomoticService()
        dev = svc._ha_entity_to_device({
            "entity_id": "cover.salon", "state": "closed",
            "attributes": {"current_position": None, "supported_features": 15},
        })
        assert dev["state"] == {"on": False, "position": 0}

    def test_valid_and_zero_attributes_stay_converted(self):
        svc = DomoticService()
        light = svc._ha_entity_to_device({
            "entity_id": "light.salon", "state": "on",
            "attributes": {"brightness": 128},
        })
        assert light["state"]["brightness"] == 50
        media = svc._ha_entity_to_device({
            "entity_id": "media_player.salon", "state": "playing",
            "attributes": {"volume_level": 0.5},
        })
        assert media["state"]["volume"] == 50
        light_off = svc._ha_entity_to_device({
            "entity_id": "light.salon", "state": "on",
            "attributes": {"brightness": 0},
        })
        assert light_off["state"]["brightness"] == 0

    @pytest.mark.asyncio
    async def test_list_devices_hides_tapo_secondary_entities_and_sensors(self, monkeypatch):
        svc = DomoticService()
        svc._ha_url = "http://ha"
        svc._ha_token = "tok"
        svc._entity_registry = {
            "switch.platine": {"entity_id": "switch.platine", "platform": "tplink", "device_id": "d1"},
            "switch.platine_led": {"entity_id": "switch.platine_led", "platform": "tplink", "device_id": "d1"},
            "switch.platine_auto_off_enabled": {"entity_id": "switch.platine_auto_off_enabled", "platform": "tplink", "device_id": "d1"},
            "switch.platine_auto_update_enabled": {"entity_id": "switch.platine_auto_update_enabled", "platform": "tplink", "device_id": "d1"},
            "sensor.platine_voltage": {"entity_id": "sensor.platine_voltage", "platform": "tplink", "device_id": "d1"},
            "sensor.livebox_debit": {"entity_id": "sensor.livebox_debit", "platform": "livebox", "device_id": "d2"},
            "switch.autre_prise_led": {"entity_id": "switch.autre_prise_led", "platform": "other", "device_id": "d3"},
            "switch.salon_entree_motion_sensor_enabled": {"entity_id": "switch.salon_entree_motion_sensor_enabled", "platform": "hue", "device_id": "d4"},
        }
        svc._device_registry = {
            "d1": {"id": "d1", "connections": [["mac", "20:23:51:fd:be:7e"]]},
        }
        states = [
            {"entity_id": "switch.platine", "state": "on", "attributes": {}},
            {"entity_id": "switch.platine_led", "state": "on", "attributes": {}},
            {"entity_id": "switch.platine_auto_off_enabled", "state": "off", "attributes": {}},
            {"entity_id": "switch.platine_auto_update_enabled", "state": "on", "attributes": {}},
            {"entity_id": "sensor.platine_voltage", "state": "230", "attributes": {}},
            {"entity_id": "sensor.livebox_debit", "state": "500", "attributes": {}},
            {"entity_id": "switch.autre_prise_led", "state": "on", "attributes": {}},
            {"entity_id": "switch.salon_entree_motion_sensor_enabled", "state": "off", "attributes": {}},
        ]

        async def fake_get(endpoint):
            assert endpoint == "states"
            return states

        async def fake_load_registries():
            return None

        monkeypatch.setattr(svc, "_ha_get", fake_get)
        monkeypatch.setattr(svc, "_load_registries", fake_load_registries)
        devs = await svc.list_devices()
        ids = {d["id_origin"] for d in devs}
        # Entite principale Tapo et entites d'autres integrations : visibles.
        assert "ha:switch.platine" in ids
        assert "ha:sensor.livebox_debit" in ids
        assert "ha:switch.autre_prise_led" in ids
        assert "ha:switch.salon_entree_motion_sensor_enabled" in ids
        # Reglages Tapo et capteurs d'appareils Tapo : masques.
        for hidden in ("ha:switch.platine_led",
                       "ha:switch.platine_auto_off_enabled",
                       "ha:switch.platine_auto_update_enabled",
                       "ha:sensor.platine_voltage"):
            assert hidden not in ids

    @pytest.mark.asyncio
    async def test_list_devices_one_card_per_ha_device(self, monkeypatch):
        svc = DomoticService()
        svc._ha_url = "http://ha"
        svc._ha_token = "tok"
        svc._entity_registry = {
            "light.salon_salon": {"entity_id": "light.salon_salon", "platform": "hue", "device_id": "d_room"},
            "sensor.salon_salon_illuminance": {"entity_id": "sensor.salon_salon_illuminance", "platform": "hue", "device_id": "d_room"},
            "sensor.salon_entree_temperature": {"entity_id": "sensor.salon_entree_temperature", "platform": "hue", "device_id": "d_entree"},
            "sensor.salon_entree_illuminance": {"entity_id": "sensor.salon_entree_illuminance", "platform": "hue", "device_id": "d_entree"},
            "sensor.salon_entree_battery": {"entity_id": "sensor.salon_entree_battery", "platform": "hue", "device_id": "d_entree", "entity_category": "diagnostic"},
            "switch.salon_entree_motion_sensor_enabled": {"entity_id": "switch.salon_entree_motion_sensor_enabled", "platform": "hue", "device_id": "d_entree", "entity_category": "config"},
            "light.cuisine": {"entity_id": "light.cuisine", "platform": "hue", "device_id": "d_cuisine"},
        }
        states = [
            {"entity_id": "light.salon_salon", "state": "off", "attributes": {}},
            {"entity_id": "sensor.salon_salon_illuminance", "state": "unknown", "attributes": {}},
            {"entity_id": "sensor.salon_entree_temperature", "state": "21", "attributes": {}},
            {"entity_id": "sensor.salon_entree_illuminance", "state": "2", "attributes": {}},
            {"entity_id": "sensor.salon_entree_battery", "state": "100", "attributes": {}},
            {"entity_id": "switch.salon_entree_motion_sensor_enabled", "state": "on", "attributes": {}},
            {"entity_id": "light.cuisine", "state": "off", "attributes": {}},
        ]

        async def fake_get(endpoint):
            return states

        async def fake_load_registries():
            return None

        monkeypatch.setattr(svc, "_ha_get", fake_get)
        monkeypatch.setattr(svc, "_load_registries", fake_load_registries)
        ids = {d["id_origin"] for d in await svc.list_devices()}
        # Un seul carte par appareil HA.
        assert "ha:light.salon_salon" in ids
        assert "ha:sensor.salon_salon_illuminance" not in ids
        assert "ha:light.cuisine" in ids
        entree = [i for i in ids if i in (
            "ha:sensor.salon_entree_temperature",
            "ha:sensor.salon_entree_illuminance")]
        assert len(entree) == 1
        # Reglages et diagnostic HA : masques.
        assert "ha:sensor.salon_entree_battery" not in ids
        assert "ha:switch.salon_entree_motion_sensor_enabled" not in ids

    @pytest.mark.asyncio
    async def test_list_devices_hides_media_player_duplicate(self, monkeypatch):
        svc = DomoticService()
        svc._ha_url = "http://ha"
        svc._ha_token = "tok"
        svc._entity_registry = {
            "media_player.tele": {"entity_id": "media_player.tele", "platform": "cast", "device_id": "d_cast"},
            "media_player.tele_tq65qe1dauxxc": {"entity_id": "media_player.tele_tq65qe1dauxxc", "platform": "samsungtv", "device_id": "d_samsung"},
        }
        svc._device_registry = {
            "d_cast": {"id": "d_cast", "area_id": ""},
            "d_samsung": {"id": "d_samsung", "area_id": "salon"},
        }
        states = [
            {"entity_id": "media_player.tele", "state": "unavailable",
             "attributes": {"friendly_name": "Télé"}},
            {"entity_id": "media_player.tele_tq65qe1dauxxc", "state": "off",
             "attributes": {"friendly_name": "Télé (TQ65QE1DAUXXC)"}},
        ]

        async def fake_get(endpoint):
            return states

        async def fake_load_registries():
            return None

        monkeypatch.setattr(svc, "_ha_get", fake_get)
        monkeypatch.setattr(svc, "_load_registries", fake_load_registries)
        ids = {d["id_origin"] for d in await svc.list_devices()}
        assert "ha:media_player.tele_tq65qe1dauxxc" in ids
        assert "ha:media_player.tele" not in ids

    @pytest.mark.asyncio
    async def test_list_devices_keeps_two_real_tvs(self, monkeypatch):
        svc = DomoticService()
        svc._ha_url = "http://ha"
        svc._ha_token = "tok"
        svc._entity_registry = {
            "media_player.tele_salon": {"entity_id": "media_player.tele_salon", "platform": "cast", "device_id": "d_cast"},
            "media_player.tele_salon_2": {"entity_id": "media_player.tele_salon_2", "platform": "samsungtv", "device_id": "d_samsung"},
        }
        svc._device_registry = {
            "d_cast": {"id": "d_cast", "area_id": "salon"},
            "d_samsung": {"id": "d_samsung", "area_id": "salon"},
        }
        states = [
            {"entity_id": "media_player.tele_salon", "state": "off",
             "attributes": {"friendly_name": "Télé salon"}},
            {"entity_id": "media_player.tele_salon_2", "state": "off",
             "attributes": {"friendly_name": "Télé salon 2"}},
        ]

        async def fake_get(endpoint):
            return states

        async def fake_load_registries():
            return None

        monkeypatch.setattr(svc, "_ha_get", fake_get)
        monkeypatch.setattr(svc, "_load_registries", fake_load_registries)
        ids = {d["id_origin"] for d in await svc.list_devices()}
        # Deux vraies TV (meme piece, noms proches, toutes deux actives) : visibles.
        assert "ha:media_player.tele_salon" in ids
        assert "ha:media_player.tele_salon_2" in ids

    def test_system_sensors_hidden(self):
        svc = DomoticService()
        svc._entity_registry = {
            "sensor.sun_next_dawn": {
                "entity_id": "sensor.sun_next_dawn", "platform": "sun"},
            "sensor.backup_last_successful_automatic_backup": {
                "entity_id": "sensor.backup_last_successful_automatic_backup",
                "platform": "backup"},
            "sensor.sunrise": {
                "entity_id": "sensor.sunrise", "platform": "template"},
            "sensor.sun_power": {
                "entity_id": "sensor.sun_power", "platform": "template"},
            "sensor.backup_temperature": {
                "entity_id": "sensor.backup_temperature", "platform": "template"},
        }
        # Capteurs systeme Sun et Backup : masques.
        assert svc._ha_entity_hidden("sensor.sun_next_dawn") is True
        assert svc._ha_entity_hidden(
            "sensor.backup_last_successful_automatic_backup") is True
        # Capteurs utilisateur dont le nom ressemble a un capteur systeme : visibles.
        assert svc._ha_entity_hidden("sensor.sunrise") is False
        assert svc._ha_entity_hidden("sensor.sun_power") is False
        assert svc._ha_entity_hidden("sensor.backup_temperature") is False
        assert svc._ha_entity_hidden("sensor.livebox_debit") is False

    def test_system_sensors_hidden_without_registry(self):
        svc = DomoticService()
        # Identifiants par defaut des integrations Sun et Backup : masques.
        assert svc._ha_entity_hidden("sensor.sun_next_dusk") is True
        assert svc._ha_entity_hidden("sensor.backup_backup_manager_state") is True
        # Capteurs utilisateur avec un nom proche : visibles.
        assert svc._ha_entity_hidden("sensor.sun_power") is False
        assert svc._ha_entity_hidden("sensor.backup_temperature") is False
        assert svc._ha_entity_hidden("sensor.livebox_debit") is False
        # Une entite qui n'est pas un capteur n'est pas masquee.
        assert svc._ha_entity_hidden("switch.sun_next_dusk") is False

    def test_tapo_fallback_uses_device_manufacturer(self):
        svc = DomoticService()
        svc._entity_registry = {
            "sensor.aquarium_voltage": {"entity_id": "sensor.aquarium_voltage", "platform": "", "device_id": "d1"},
        }
        svc._device_registry = {
            "d1": {"id": "d1", "manufacturer": "TP-Link", "identifiers": [["tplink", "abc"]]},
        }
        assert svc._ha_entity_hidden("sensor.aquarium_voltage") is True
        assert svc._ha_entity_hidden("sensor.livebox_debit") is False

    def test_entity_vendor_from_registry_manufacturer(self):
        svc = DomoticService()
        svc._entity_registry = {
            "light.salon": {"entity_id": "light.salon", "device_id": "d1"},
            "light.autre": {"entity_id": "light.autre", "device_id": "d2"},
        }
        svc._device_registry = {
            "d1": {"id": "d1", "manufacturer": "Signify Netherlands B.V."},
            "d2": {"id": "d2", "manufacturer": "Unknown manufacturer"},
        }
        assert svc._ha_entity_to_device({
            "entity_id": "light.salon", "state": "on", "attributes": {},
        })["vendor"] == "Signify Netherlands B.V."
        assert svc._ha_entity_to_device({
            "entity_id": "light.autre", "state": "on", "attributes": {},
        })["vendor"] == ""


# ═══════════════════════════════════════════════════════
#  Tests HomeGraph — synchronisation des etats HA (state_changed)
# ═══════════════════════════════════════════════════════

class TestHomeGraphHASync:
    @staticmethod
    def _hg(tmp_path):
        return HomeGraphManager(state_path=tmp_path / "state.json",
                                ha_map_path=tmp_path / "links.json")

    def test_light_state_event_replaces_state(self, tmp_path):
        hg = self._hg(tmp_path)
        hg.merge_devices("domotic", [{
            "id_origin": "ha:light.salon", "source": "other", "type": "light",
            "name": "Salon", "capabilities": ["on_off", "brightness", "color"],
            "state": {"on": False},
        }])
        assert hg.apply_ha_state_event("light.salon", {
            "state": "on",
            "attributes": {"brightness": 128, "rgb_color": [255, 0, 0]},
        }) is True
        dev = hg.list_devices()[0]
        assert dev["state"] == {"on": True, "brightness": 50, "color": [255, 0, 0]}
        # Extinction : les cles absentes de HA doivent disparaitre de l'etat.
        assert hg.apply_ha_state_event("light.salon", {
            "state": "off",
            "attributes": {"brightness": None, "rgb_color": None},
        }) is True
        assert hg.get_device(dev["id_exo"])["state"] == {"on": False}

    def test_cover_state_event_position_and_unavailable(self, tmp_path):
        hg = self._hg(tmp_path)
        hg.merge_devices("domotic", [{
            "id_origin": "ha:cover.baie", "source": "other", "type": "shutter",
            "name": "Baie", "capabilities": ["on_off", "position"],
            "state": {"on": False, "position": 0},
        }])
        hg.apply_ha_state_event("cover.baie", {
            "state": "open", "attributes": {"current_position": 65},
        })
        assert hg.list_devices()[0]["state"] == {"on": True, "position": 65}
        hg.apply_ha_state_event("cover.baie", {
            "state": "unavailable", "attributes": {"current_position": None},
        })
        dev = hg.list_devices()[0]
        assert dev["state"] == {"on": False, "position": 0}
        assert dev["online"] is False

    def test_state_event_propagates_to_linked_network_device(self, tmp_path):
        hg = self._hg(tmp_path)
        hg.merge_devices("domotic", [{
            "id_origin": "ha:cover.baie", "source": "other", "type": "shutter",
            "name": "Baie", "capabilities": ["on_off", "position"],
            "state": {"on": False, "position": 0},
        }])
        hg.merge_devices("network", [{
            "id_origin": "mac:AA:BB:CC:DD:EE:01", "source": "network",
            "type": "unknown", "name": "Somfy box", "capabilities": [],
            "mac": "AA:BB:CC:DD:EE:01", "state": {},
        }])
        hg.register_ha_link(mac="AA:BB:CC:DD:EE:01", entity_id="cover.baie")
        hg.sync_ha_links()
        hg.apply_ha_state_event("cover.baie", {
            "state": "open", "attributes": {"current_position": 65},
        })
        net = next(d for d in hg.list_devices() if d["source"] == "network")
        assert net["state"] == {"on": True, "position": 65}
        # Entite HA indisponible : l'appareil reseau reste en ligne.
        hg.apply_ha_state_event("cover.baie", {
            "state": "unavailable", "attributes": {},
        })
        net = next(d for d in hg.list_devices() if d["source"] == "network")
        assert net["online"] is True

    def test_unknown_entity_event_is_ignored(self, tmp_path):
        hg = self._hg(tmp_path)
        assert hg.apply_ha_state_event("light.absent", {
            "state": "on", "attributes": {},
        }) is False


# ═══════════════════════════════════════════════════════
#  Tests HomeGraph — scènes Home Assistant (Hue)
# ═══════════════════════════════════════════════════════

class TestHomeGraphScenes:
    @staticmethod
    def _hg(tmp_path):
        return HomeGraphManager(state_path=tmp_path / "state.json",
                                ha_map_path=tmp_path / "links.json")

    @pytest.mark.asyncio
    async def test_ha_scenes_loaded_listed_and_run(self, monkeypatch, tmp_path):
        hg = self._hg(tmp_path)
        calls = []

        async def fake_query(connector, action, params=None, timeout=10):
            calls.append((connector, action, params))
            if action == "list_scenes":
                return {"ok": True, "data": {"scenes": [
                    {"entity_id": "scene.salon_lumineux",
                     "name": "Salon Lumineux", "group_name": "Salon"},
                    {"entity_id": "", "name": "Ignoree"},
                ]}}
            return {"ok": True}

        monkeypatch.setattr(hg, "_query_connector", fake_query)
        assert await hg.refresh_ha_scenes() == 1
        scenarios = hg.list_scenarios()
        assert "cinema" in [s["name"] for s in scenarios]
        assert {"name": "Salon Lumineux", "description": "Salon",
                "builtin": False} in scenarios
        res = await hg.run_scenario("salon lumineux")
        assert res == {"ok": True, "scenario": "Salon Lumineux"}
        assert calls[-1] == ("domotic", "apply_command",
                             {"device_id": "ha:scene.salon_lumineux",
                              "command": "turn_on"})

    @pytest.mark.asyncio
    async def test_ha_scene_failure_is_reported(self, monkeypatch, tmp_path):
        hg = self._hg(tmp_path)
        hg._ha_scenes = [{"entity_id": "scene.salon_lumineux",
                          "name": "Salon Lumineux"}]

        async def fake_query(connector, action, params=None, timeout=10):
            return {"ok": False, "error": "refus"}

        monkeypatch.setattr(hg, "_query_connector", fake_query)
        res = await hg.run_scenario("Salon Lumineux")
        assert res["ok"] is False
        assert res["error"] == "refus"

