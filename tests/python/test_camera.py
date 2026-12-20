"""Tests CameraService (video-surveillance EZVIZ, sans compte reel)."""

from __future__ import annotations

import base64
import json
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "python"))

from domotique.camera_service import CameraService  # noqa: E402


class FakeResponse:
    def __init__(self, body):
        self._body = body

    def json(self):
        return self._body


class FakeSession:
    def __init__(self, body=None):
        self.posts = []
        self.body = body if body is not None else {
            "data": {"url": "https://hls.example/live.m3u8"}, "meta": {"code": 200}}

    def post(self, url, data=None, timeout=None):
        self.posts.append((url, data))
        return FakeResponse(self.body)


class FakeClient:
    def __init__(self):
        self.calls = []
        self._token = {"api_url": "apiieu.ezvizlife.com", "session_id": "s"}
        self._session = FakeSession()
        self.cameras = {
            "SN1": {
                "name": "Camera Salon 1", "version": "CS-C6N", "status": 1,
                "local_ip": "192.168.1.31", "mac_address": "0c:a6:4c:05:18:b4",
                "battery_level": None, "last_alarm_time": "12:00",
                "last_alarm_type_name": "Mouvement",
            },
            "SN2": {
                "name": "Camera HorsReseau", "version": "CS-C3N", "status": 0,
                "local_ip": "192.168.1.99", "mac_address": "aa:bb:cc:dd:ee:ff",
            },
        }
        self.alarms = {
            "SN1": {"data": {"alarmList": [
                {"alarmName": "Personne", "alarmTime": 1700000000000, "timeStr": "10:00"},
                {"alarmName": "Mouvement", "alarmTime": 1700000600000, "timeStr": "10:10"},
            ]}},
            "SN2": {"data": {"alarmList": []}},
        }
        self.fail_defence = set()
        self.media_key = "cle-test-123"
        self.fail_mfa = False

    def login(self):
        self.calls.append(("login",))

    def load_cameras(self, refresh=True):
        self.calls.append(("load_cameras", refresh))
        return self.cameras

    def save_image(self, serial, output, channel=1):
        output.write(b"\xff\xd8\xff\xe0" + b"jpegdata")
        self.calls.append(("save_image", serial, channel))

    def set_camera_defence(self, serial, enable):
        if serial in self.fail_defence:
            raise RuntimeError("refus cloud")
        self.calls.append(("defence", serial, enable))

    def set_camera_switch(self, serial, switch_type, enabled, channel_no=0):
        self.calls.append(("switch", serial, switch_type, enabled, channel_no))

    def sound_alarm(self, serial, enable):
        self.calls.append(("siren", serial, enable))

    def ptz_control(self, command, serial, action, *, channel=1):
        self.calls.append(("ptz", command, serial, action, channel))

    def get_cam_key(self, serial, max_retries=0, smscode=None):
        self.calls.append(("cam_key", serial, max_retries, smscode))
        if self.fail_mfa:
            class EzvizAuthVerificationCode(Exception):
                pass
            raise EzvizAuthVerificationCode("MFA code required")
        return self.media_key

    def get_alarminfo(self, serial, limit=1):
        self.calls.append(("alarms", serial, limit))
        return self.alarms.get(serial, {"data": {"alarmList": []}})


NETWORK = [
    {"id_exo": "net_1", "id_origin": "0C:A6:4C:05:18:B4", "type": "camera",
     "name": "Camera Salon 1", "ip": "192.168.1.31", "mac": "0C:A6:4C:05:18:B4",
     "room_id": "salon", "vendor": "Hangzhou Ezviz Software Co.,Ltd.", "online": True},
    {"id_exo": "net_2", "id_origin": "94:EC:13:28:79:C8", "type": "camera",
     "name": "Camera Inconnue", "ip": "192.168.1.40", "mac": "94:EC:13:28:79:C8",
     "room_id": "", "vendor": "Hangzhou Ezviz Software Co.,Ltd.", "online": True},
]


def make_service(tmp_path, client=None, configured=True, network=None):
    fake = client or FakeClient()
    svc = CameraService(
        username="user@example.com" if configured else "",
        password="secret" if configured else "",
        region="eu",
        session_path=tmp_path / "session.json",
        surveillance_path=tmp_path / "surveillance.json",
        media_keys_path=tmp_path / "keys.json",
        recordings_dir=tmp_path / "recordings",
        client_factory=lambda token: fake,
        stream_port=0,
    )

    async def fake_network():
        return [dict(d) for d in (network if network is not None else NETWORK)]

    svc._network_cameras = fake_network  # type: ignore[method-assign]
    return svc, fake


class TestCameraServiceState:
    @pytest.mark.asyncio
    async def test_unconfigured_lists_network_cameras_only(self, tmp_path):
        svc, fake = make_service(tmp_path, configured=False)
        state = await svc.dispatch("state")
        assert state["ok"] is True
        data = state["data"]
        assert data["configured"] is False
        assert data["error"] == ""
        names = [c["name"] for c in data["cameras"]]
        assert names == ["Camera Salon 1", "Camera Inconnue"]
        assert all(c["cloud"] is False and c["serial"] == "" for c in data["cameras"])
        assert fake.calls == []  # aucun appel cloud sans compte
        assert data["surveillance"]["armed"] is False

    @pytest.mark.asyncio
    async def test_cloud_cameras_merged_with_network_scan(self, tmp_path):
        svc, fake = make_service(tmp_path)
        state = (await svc.dispatch("state"))["data"]
        cams = {c["serial"]: c for c in state["cameras"] if c["cloud"]}
        assert set(cams) == {"SN1", "SN2"}
        salon = cams["SN1"]
        # Renseignee par le scan reseau (IP identique).
        assert salon["room_id"] == "salon"
        assert salon["vendor"] == "Hangzhou Ezviz Software Co.,Ltd."
        assert salon["online"] is True
        assert salon["last_alarm"]["type"] == "Mouvement"
        # Camera cloud absente du reseau : garde ses infos cloud.
        assert cams["SN2"]["online"] is False
        assert cams["SN2"]["vendor"] == "EZVIZ"
        # Camera reseau non couverte par le compte : ajoutee.
        net_names = [c["name"] for c in state["cameras"] if not c["cloud"]]
        assert net_names == ["Camera Inconnue"]
        assert ("load_cameras", False) in fake.calls

    @pytest.mark.asyncio
    async def test_camera_entries_carry_homegraph_source(self, tmp_path):
        svc, _ = make_service(tmp_path, configured=False)
        cams = {c["mac"]: c for c in (await svc.dispatch("state"))["data"]["cameras"]}
        net = cams["0C:A6:4C:05:18:B4"]
        assert net["type"] == "camera"
        assert net["source"] == "network"
        assert net["id_origin"] == "0C:A6:4C:05:18:B4"

        svc, fake = make_service(tmp_path)
        cams = {c["serial"]: c for c in (await svc.dispatch("state"))["data"]["cameras"] if c["cloud"]}
        snack = cams["SN1"]
        assert snack["type"] == "camera"
        assert snack["source"] == "ezviz"
        assert snack["id_origin"] == "ezviz:SN1"
        assert "SN2" in cams

    @pytest.mark.asyncio
    async def test_network_cameras_only_from_network_source(self, tmp_path, monkeypatch):
        import json as _json

        class _FakeWs:
            def __init__(self):
                self.sent = ""
                self.msgs = [
                    _json.dumps({"type": "ready"}),
                    _json.dumps({"data": {"devices": [
                        {"id_origin": "net:1", "type": "camera", "source": "network",
                         "mac": "AA:BB:CC:DD:EE:01", "name": "Cam reseau"},
                        {"id_origin": "ha:camera.salon", "type": "camera", "source": "other",
                         "mac": "AA:BB:CC:DD:EE:02", "name": "Salon"},
                        {"id_origin": "net:3", "type": "camera", "source": "ezviz",
                         "mac": "AA:BB:CC:DD:EE:03", "name": "Cam EZVIZ"},
                        {"id_origin": "net:4", "type": "tv", "source": "network"},
                    ]}}),
                ]

            async def __aenter__(self):
                return self

            async def __aexit__(self, *exc):
                return False

            async def recv(self):
                return self.msgs.pop(0)

            async def send(self, raw):
                self.sent = raw

        monkeypatch.setattr("domotique.camera_service.websockets.connect",
                            lambda url, **kw: _FakeWs())
        svc, _ = make_service(tmp_path, configured=False)
        cams = await CameraService._network_cameras(svc)
        assert [c["name"] for c in cams] == ["Cam reseau"]

    @pytest.mark.asyncio
    async def test_login_failure_reported_not_raised(self, tmp_path):
        class BadClient(FakeClient):
            def login(self):
                raise RuntimeError("mot de passe refuse")

        svc, _ = make_service(tmp_path, client=BadClient())
        state = (await svc.dispatch("state"))["data"]
        assert "Connexion EZVIZ impossible" in state["error"]
        # Les cameras reseau restent visibles.
        assert len(state["cameras"]) == 2

    @pytest.mark.asyncio
    async def test_unknown_action(self, tmp_path):
        svc, _ = make_service(tmp_path)
        res = await svc.dispatch("nope")
        assert res["ok"] is False
        assert "inconnue" in res["error"]

    @pytest.mark.asyncio
    async def test_ping(self, tmp_path):
        svc, _ = make_service(tmp_path)
        assert (await svc.dispatch("ping"))["ok"] is True


class TestCameraCommands:
    @pytest.mark.asyncio
    async def test_snapshot_returns_jpeg_data_url(self, tmp_path):
        svc, fake = make_service(tmp_path)
        res = await svc.dispatch("get_snapshot", {"serial": "SN1"})
        assert res["ok"] is True
        image = res["data"]["image"]
        assert image.startswith("data:image/jpeg;base64,")
        raw = base64.b64decode(image.split(",", 1)[1])
        assert raw.startswith(b"\xff\xd8\xff")
        assert ("save_image", "SN1", 1) in fake.calls

    @pytest.mark.asyncio
    async def test_stream_url_returns_local_mpegts_proxy(self, tmp_path, monkeypatch):
        svc, fake = make_service(tmp_path)

        def fake_stream(serial, output, channel=1):
            output.write(b"\x47" + b"\x00" * 187)
            output.flush()

        monkeypatch.setattr(svc, "_stream_to", fake_stream)
        res = await svc.dispatch("get_stream_url", {"serial": "SN1"})
        assert res["ok"] is True
        data = res["data"]
        assert data["protocol"] == "mpegts"
        assert data["url"].startswith("http://127.0.0.1:")
        assert data["url"].endswith("/stream/SN1.ts")
        # Plus d'appel a l'ancien endpoint HLS.
        assert fake._session.posts == []

    @pytest.mark.asyncio
    async def test_stream_proxy_serves_mpegts_bytes(self, tmp_path, monkeypatch):
        import urllib.request

        svc, _ = make_service(tmp_path)
        payload = b"\x47" + b"\x00" * 187
        seen = []

        def fake_stream(serial, output, channel=1):
            seen.append(serial)
            output.write(payload)
            output.flush()

        monkeypatch.setattr(svc, "_stream_to", fake_stream)
        res = await svc.dispatch("get_stream_url", {"serial": "SN1"})
        url = res["data"]["url"]

        def fetch():
            with urllib.request.urlopen(url, timeout=5) as resp:
                return resp.status, resp.headers.get("Content-Type"), resp.read()

        import asyncio
        status, ctype, body = await asyncio.to_thread(fetch)
        assert status == 200
        assert ctype == "video/MP2T"
        assert body == payload
        assert seen == ["SN1"]

    def test_media_key_cached_and_mfa_error(self, tmp_path):
        svc, fake = make_service(tmp_path)
        assert svc._media_key("SN1") == "cle-test-123"
        assert svc._media_key("SN1") == "cle-test-123"
        # Deuxieme lecture : cache local, pas de nouvel appel cloud.
        assert [c for c in fake.calls if c[0] == "cam_key"] == [
            ("cam_key", "SN1", 1, None)]
        assert json.loads((tmp_path / "keys.json").read_text()) == {
            "SN1": "cle-test-123"}
        svc2, fake2 = make_service(tmp_path)
        fake2.fail_mfa = True
        with pytest.raises(Exception) as exc:
            svc2._media_key("SN2")
        assert "verification EZVIZ requis" in str(exc.value)

    @pytest.mark.asyncio
    async def test_stream_url_refused_without_account(self, tmp_path):
        svc, _ = make_service(tmp_path, configured=False)
        res = await svc.dispatch("get_stream_url", {"serial": "SN1"})
        assert res["ok"] is False
        assert "non configure" in res["error"]

    @pytest.mark.asyncio
    async def test_ptz_commands(self, tmp_path):
        svc, fake = make_service(tmp_path)
        res = await svc.dispatch("ptz", {"serial": "SN1", "command": "left", "action": "start"})
        assert res["ok"] is True
        assert ("ptz", "LEFT", "SN1", "START", 1) in fake.calls
        bad = await svc.dispatch("ptz", {"serial": "SN1", "command": "EXPLODE"})
        assert bad["ok"] is False

    @pytest.mark.asyncio
    async def test_set_switch_maps_features(self, tmp_path):
        svc, fake = make_service(tmp_path)
        for name, expected in (("audio", ("switch", "SN1", 22, True, 0)),
                               ("detection", ("switch", "SN1", 200, True, 1)),
                               ("siren", ("siren", "SN1", 1)),
                               ("motion", ("defence", "SN1", 1))):
            res = await svc.dispatch("set_switch", {"serial": "SN1", "switch": name, "enabled": True})
            assert res["ok"] is True
            assert expected in fake.calls
        bad = await svc.dispatch("set_switch", {"serial": "SN1", "switch": "laser", "enabled": True})
        assert bad["ok"] is False

    @pytest.mark.asyncio
    async def test_events_parsed_and_sorted(self, tmp_path):
        svc, fake = make_service(tmp_path)
        events = (await svc.dispatch("get_events"))["data"]["events"]
        assert [e["type"] for e in events] == ["Mouvement", "Personne"]
        assert events[0]["camera"] == "Camera Salon 1"
        assert events[0]["time"] == "10:10"


class TestCameraSurveillance:
    @pytest.mark.asyncio
    async def test_unconfigured_surveillance_refused(self, tmp_path):
        svc, _ = make_service(tmp_path, configured=False)
        res = await svc.dispatch("set_surveillance", {"armed": True})
        assert res["ok"] is False
        assert "non configure" in res["error"]

    @pytest.mark.asyncio
    async def test_surveillance_arms_cameras_and_persists(self, tmp_path):
        svc, fake = make_service(tmp_path)
        res = await svc.dispatch("set_surveillance", {"armed": True})
        assert res["ok"] is True
        data = res["data"]
        assert data["surveillance"]["armed"] is True
        assert ("defence", "SN1", 1) in fake.calls
        assert ("defence", "SN2", 1) in fake.calls
        saved = json.loads((tmp_path / "surveillance.json").read_text(encoding="utf-8"))
        assert saved["armed"] is True
        # Nouveau service : l'etat arme est relu depuis le disque.
        svc2, _ = make_service(tmp_path)
        assert svc2._armed is True

    @pytest.mark.asyncio
    async def test_surveillance_reports_partial_failures(self, tmp_path):
        client = FakeClient()
        client.fail_defence = {"SN2"}
        svc, _ = make_service(tmp_path, client=client)
        res = await svc.dispatch("set_surveillance", {"armed": False})
        assert res["ok"] is True
        assert len(res["data"]["failures"]) == 1
        assert res["data"]["surveillance"]["armed"] is False


class TestCameraRecordings:
    def test_list_and_delete_recordings(self, tmp_path):
        svc, _ = make_service(tmp_path)
        folder = tmp_path / "recordings"
        folder.mkdir()
        clip = folder / "SN1_20261220_101500.mkv"
        clip.write_bytes(b"clipdata")
        (folder / "empty.mkv").write_bytes(b"")
        other = folder / "notes.txt"
        other.write_text("x", encoding="utf-8")
        recs = svc.list_recordings()
        assert [r["name"] for r in recs] == ["SN1_20261220_101500.mkv"]
        assert recs[0]["serial"] == "SN1"
        assert recs[0]["url"].startswith("file:///")
        # Suppression : nom simple uniquement.
        assert svc.delete_recording("SN1_20261220_101500.mkv")["deleted"] == clip.name
        assert not clip.exists()
        with pytest.raises(Exception):
            svc.delete_recording("..\\surveillance.json")
        with pytest.raises(Exception):
            svc.delete_recording("notes.txt")

    @pytest.mark.asyncio
    async def test_record_start_requires_account(self, tmp_path):
        svc, _ = make_service(tmp_path, configured=False)
        res = await svc.dispatch("record_start", {"serial": "SN1", "duration": 30})
        assert res["ok"] is False
        assert "non configure" in res["error"]

    @pytest.mark.asyncio
    async def test_record_start_stop_and_exclusion(self, tmp_path, monkeypatch):
        svc, _ = make_service(tmp_path)

        async def fake_url(serial, quality=2):
            return {"serial": serial, "url": "https://hls.example/live.m3u8"}

        monkeypatch.setattr(svc, "_proxy_url_sync", lambda serial, channel=1: "http://127.0.0.1:8791/stream/SN1.ts")
        monkeypatch.setattr(svc, "_record_loop", lambda *a, **k: None)
        res = await svc.dispatch("record_start", {"serial": "SN1", "duration": 20})
        assert res["ok"] is True
        name = res["data"]["name"]
        assert res["data"]["recording"] is True
        rec_path = tmp_path / "recordings" / name
        rec_path.write_bytes(b"partial")
        # Fichier en cours : masque de la liste.
        assert svc.list_recordings() == []
        again = await svc.dispatch("record_start", {"serial": "SN1"})
        assert again["ok"] is False
        stop = await svc.dispatch("record_stop", {"serial": "SN1"})
        assert stop["ok"] is True
        assert svc._recorders["SN1"]["stop"].is_set()
        assert (await svc.dispatch("record_stop", {"serial": "SN2"}))["ok"] is False

    def test_parse_alarms_tolerates_shapes(self):
        cam = {"serial": "SN1", "name": "Cam"}
        events = CameraService._parse_alarms(cam, {"data": {"alarmList": [
            {"alarmName": "Humain", "alarmTime": 1700000000, "timeStr": "09:00"},
            {"alarmType": "VideoLoss", "time": "1700000100000"},
            "bad",
        ]}})
        assert len(events) == 2
        assert events[0]["type"] == "Humain"
        assert events[1]["type"] == "VideoLoss"
        assert events[1]["ts"] == 1700000100.0
