#!/usr/bin/env python3
"""EXO HaGuard — démarre Home Assistant avec EXO et le maintient en vie.

Le service écoute sur un port WebSocket (ready pour ServiceSupervisor) et
surveille Home Assistant par une requête HTTP réelle sur le port 8123.
Si Home Assistant n'écoute pas, il le lance. S'il s'arrête ou si le port
est ouvert mais que HTTP ne répond plus (processus bloqué), il l'arrête
et le relance.
"""
from __future__ import annotations

import argparse
import asyncio
import http.client
import json
import logging
import os
import socket
import subprocess
import sys
import time
from pathlib import Path

import websockets

PROJECT_ROOT = Path(__file__).resolve().parents[2]
PYTHON_ROOT = PROJECT_ROOT / "python"
if str(PYTHON_ROOT) not in sys.path:
    sys.path.insert(0, str(PYTHON_ROOT))

from shared.singleton_guard import ensure_single_instance

PORT = 8792
HA_BASE = PROJECT_ROOT / "cache" / "homeassistant"
HA_PYTHON = HA_BASE / "python" / "python.exe"
HA_CONFIG = HA_BASE / "config"
HA_SETTINGS = HA_BASE / "settings"
HA_LOGS = HA_BASE / "logs"
HA_PID_FILE = HA_BASE / "ha.pid"
HA_HOST = "127.0.0.1"
HA_PORT = 8123

CHECK_INTERVAL_S = 5.0
STARTUP_GRACE_S = 240.0
DOWN_GRACE_S = 15.0
HTTP_TIMEOUT_S = 3.0
RESTART_DELAY_S = 5.0
MAX_RESTART_DELAY_S = 30.0

log = logging.getLogger("ha_guard")


def ha_port_open(timeout: float = 0.7) -> bool:
    try:
        with socket.create_connection((HA_HOST, HA_PORT), timeout=timeout):
            return True
    except (ConnectionRefusedError, OSError, TimeoutError):
        return False


def ha_http_ok(timeout: float = HTTP_TIMEOUT_S) -> bool:
    """Vérifie que Home Assistant répond réellement en HTTP sur le port 8123."""
    conn = http.client.HTTPConnection(HA_HOST, HA_PORT, timeout=timeout)
    try:
        conn.request("GET", "/", headers={"Connection": "close"})
        response = conn.getresponse()
        response.read(64)
        # Toute réponse HTTP prouve que le serveur traite les requêtes.
        return response.status > 0
    except (OSError, TimeoutError, http.client.HTTPException):
        return False
    finally:
        try:
            conn.close()
        except OSError:
            pass


def _run_hidden(args: list[str], timeout: float = 8.0) -> subprocess.CompletedProcess:
    flags = subprocess.CREATE_NO_WINDOW if sys.platform == "win32" else 0
    return subprocess.run(
        args,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
        creationflags=flags,
    )


def _find_port_listener(port: int) -> int | None:
    if sys.platform != "win32":
        return None
    try:
        result = _run_hidden(["netstat", "-ano", "-p", "tcp"], timeout=5.0)
    except Exception:
        return None
    for line in (result.stdout or "").splitlines():
        parts = line.split()
        if len(parts) < 5 or parts[0] != "TCP":
            continue
        if parts[1].endswith(f":{port}") and parts[4].isdigit():
            return int(parts[4])
    return None


def _is_ha_process(pid: int) -> bool:
    if sys.platform != "win32":
        return False
    command = (
        "Get-CimInstance Win32_Process | "
        f"Where-Object {{ $_.ProcessId -eq {pid} }} | "
        "Select-Object -ExpandProperty CommandLine"
    )
    try:
        result = _run_hidden(["powershell.exe", "-NoProfile", "-Command", command], timeout=8.0)
    except Exception:
        return False
    line = (result.stdout or "").strip().lower()
    return "hass_win" in line or "homeassistant" in line


def kill_ha_listener() -> bool:
    """Arrête le processus Home Assistant qui écoute sur 8123 (bloqué ou orphelin)."""
    pid = _find_port_listener(HA_PORT)
    if pid is None:
        return False
    if not _is_ha_process(pid):
        log.warning("Port %d occupé par un processus qui n'est pas Home Assistant (PID %s)", HA_PORT, pid)
        return False
    try:
        _run_hidden(["taskkill", "/PID", str(pid), "/F"], timeout=10.0)
        log.warning("Processus Home Assistant bloqué arrêté (PID %s)", pid)
        return True
    except Exception:
        log.exception("Échec de l'arrêt du processus Home Assistant (PID %s)", pid)
        return False


class HaSupervisor:
    """Surveille Home Assistant et le relance sans interruption prolongée."""

    def __init__(self) -> None:
        self.proc: subprocess.Popen | None = None
        self.out_handle = None
        self.err_handle = None
        self.started_at = 0.0
        self.ready_seen = False
        self.down_since: float | None = None
        self.next_launch_at = 0.0
        self.restart_delay = RESTART_DELAY_S
        self.starts = 0
        self.last_error = ""

    def _env(self) -> dict[str, str]:
        env = os.environ.copy()
        python_dir = HA_BASE / "python"
        env["WINPYDIR"] = str(python_dir)
        env["PATH"] = f"{python_dir};{python_dir / 'Scripts'};{env.get('PATH', '')}"
        env["HOME"] = str(HA_SETTINGS)
        env["PYTHONIOENCODING"] = "utf-8"
        env["PYTHONUTF8"] = "1"
        return env

    def _close_handles(self) -> None:
        for handle in (self.out_handle, self.err_handle):
            try:
                if handle:
                    handle.close()
            except OSError:
                pass
        self.out_handle = None
        self.err_handle = None

    def launch(self, now: float) -> None:
        if not HA_PYTHON.exists():
            self.last_error = f"interpréteur HA introuvable: {HA_PYTHON}"
            self.next_launch_at = now + MAX_RESTART_DELAY_S
            log.error(self.last_error)
            return
        HA_LOGS.mkdir(parents=True, exist_ok=True)
        self.out_handle = open(HA_LOGS / "ha.out.log", "a", encoding="utf-8", errors="replace")
        self.err_handle = open(HA_LOGS / "ha.err.log", "a", encoding="utf-8", errors="replace")
        flags = subprocess.CREATE_NO_WINDOW if sys.platform == "win32" else 0
        try:
            self.proc = subprocess.Popen(
                [str(HA_PYTHON), "-m", "hass_win", "--config", str(HA_CONFIG)],
                cwd=str(HA_BASE),
                env=self._env(),
                stdin=subprocess.DEVNULL,
                stdout=self.out_handle,
                stderr=self.err_handle,
                creationflags=flags,
            )
        except Exception as exc:
            self.last_error = f"échec lancement HA: {exc}"
            self.proc = None
            self._close_handles()
            self.next_launch_at = now + MAX_RESTART_DELAY_S
            log.exception(self.last_error)
            return
        self.started_at = now
        self.ready_seen = False
        self.down_since = None
        self.starts += 1
        self.last_error = ""
        try:
            HA_PID_FILE.write_text(str(self.proc.pid), encoding="ascii")
        except OSError:
            pass
        log.info("Home Assistant lancé (PID %s)", self.proc.pid)

    def stop(self, reason: str) -> None:
        proc = self.proc
        self.proc = None
        if proc is not None and proc.poll() is None:
            log.warning("Arrêt de Home Assistant (%s, PID %s)", reason, proc.pid)
            try:
                proc.terminate()
                proc.wait(timeout=10)
            except Exception:
                try:
                    proc.kill()
                except Exception:
                    pass
        self._close_handles()
        self.ready_seen = False
        self.down_since = None
        # Le serveur réel peut survivre au processus parent : on l'arrête aussi.
        if ha_port_open(timeout=0.3):
            kill_ha_listener()

    def schedule_restart(self, now: float, reason: str, quick_failure: bool) -> None:
        if quick_failure:
            self.restart_delay = min(MAX_RESTART_DELAY_S, max(RESTART_DELAY_S, self.restart_delay * 2))
        else:
            self.restart_delay = RESTART_DELAY_S
        self.next_launch_at = now + self.restart_delay
        log.warning("Redémarrage de Home Assistant dans %.0f s (%s)", self.restart_delay, reason)

    def check(self) -> None:
        now = time.monotonic()
        port_up = ha_port_open()
        http_up = ha_http_ok() if port_up else False
        healthy = port_up and http_up

        if healthy:
            if not self.ready_seen:
                log.info("Home Assistant répond en HTTP sur %s:%d", HA_HOST, HA_PORT)
            self.ready_seen = True
            self.down_since = None
            return

        if self.proc is None:
            if port_up and not http_up:
                # Home Assistant lancé hors HaGuard et bloqué : on attend, puis on le relance.
                if self.down_since is None:
                    self.down_since = now
                    log.warning("Port %d ouvert mais Home Assistant ne répond pas en HTTP", HA_PORT)
                elif now - self.down_since >= DOWN_GRACE_S:
                    self.down_since = None
                    kill_ha_listener()
                    self.next_launch_at = now + RESTART_DELAY_S
                return
            if now >= self.next_launch_at:
                self.launch(now)
            return

        exit_code = self.proc.poll()
        if exit_code is not None:
            ran_for = now - self.started_at
            self.last_error = f"processus HA terminé (code {exit_code})"
            log.warning(self.last_error)
            self._close_handles()
            self.proc = None
            self.ready_seen = False
            self.down_since = None
            if port_up:
                kill_ha_listener()
            self.schedule_restart(now, self.last_error, quick_failure=ran_for < 60.0)
            return

        if self.ready_seen:
            if self.down_since is None:
                self.down_since = now
                if port_up:
                    log.warning(
                        "Port %d ouvert mais Home Assistant ne répond pas en HTTP : surveillance",
                        HA_PORT,
                    )
                else:
                    log.warning("Home Assistant ne répond plus sur %s:%d", HA_HOST, HA_PORT)
            elif now - self.down_since >= DOWN_GRACE_S:
                blocked = port_up
                self.stop("HTTP muet" if blocked else "port HTTP muet")
                self.schedule_restart(
                    now,
                    "Home Assistant bloqué (HTTP sans réponse)" if blocked else "port HTTP muet",
                    quick_failure=False,
                )
            return

        if now - self.started_at >= STARTUP_GRACE_S:
            self.last_error = "Home Assistant n'a pas répondu en HTTP sur le port 8123"
            self.stop(self.last_error)
            self.schedule_restart(now, self.last_error, quick_failure=True)

    def status(self) -> dict:
        port_up = ha_port_open(timeout=0.3)
        return {
            "haListening": port_up,
            "httpOk": ha_http_ok(timeout=1.5) if port_up else False,
            "haPid": self.proc.pid if self.proc and self.proc.poll() is None else None,
            "starts": self.starts,
            "readySeen": self.ready_seen,
            "lastError": self.last_error,
        }

    async def monitor(self) -> None:
        while True:
            try:
                self.check()
            except Exception:
                log.exception("Erreur de surveillance Home Assistant")
            await asyncio.sleep(CHECK_INTERVAL_S)


async def handle_client(ws, supervisor: HaSupervisor) -> None:
    await ws.send(json.dumps({"type": "ready", "service": "ha_guard", "version": "v1"}))
    try:
        async for raw in ws:
            if not isinstance(raw, str):
                continue
            try:
                msg = json.loads(raw)
            except (ValueError, TypeError):
                continue
            action = msg.get("action", msg.get("type", ""))
            if action == "ping":
                await ws.send(json.dumps({"type": "pong"}))
            elif action in ("status", "get_status"):
                await ws.send(json.dumps({"ok": True, "data": supervisor.status()}))
            else:
                await ws.send(json.dumps({"ok": False, "error": f"Unknown: {action}"}))
    except websockets.exceptions.ConnectionClosed:
        pass


async def main() -> None:
    parser = argparse.ArgumentParser(description="EXO HaGuard — gardien Home Assistant")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=PORT)
    args = parser.parse_args()

    logging.basicConfig(
        level=logging.INFO,
        format="%(asctime)s [%(name)s] %(levelname)s %(message)s",
    )
    ensure_single_instance(args.port, "ha_guard")

    supervisor = HaSupervisor()
    monitor_task = asyncio.create_task(supervisor.monitor())
    server = await websockets.serve(
        lambda ws: handle_client(ws, supervisor),
        args.host,
        args.port,
        ping_interval=None,
        ping_timeout=None,
    )
    log.info("HaGuard actif sur ws://%s:%d", args.host, args.port)
    try:
        await asyncio.Future()
    finally:
        monitor_task.cancel()
        server.close()
        await server.wait_closed()


if __name__ == "__main__":
    asyncio.run(main())
