#!/usr/bin/env python3
"""EXO HaGuard — démarre Home Assistant avec EXO et le maintient en vie.

Le service écoute sur un port WebSocket (ready pour ServiceSupervisor) et
surveille Home Assistant par une requête HTTP réelle sur le port 8123.
Si Home Assistant n'écoute pas, il le lance. S'il s'arrête, s'il ne répond
plus en HTTP ou s'il n'est pas prêt dans le délai de démarrage, il arrête
tout son arbre de processus et le relance.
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
LAUNCH_ERROR_DELAY_S = 30.0

log = logging.getLogger("ha_guard")


def ha_port_open(timeout: float = 0.7) -> bool:
    try:
        with socket.create_connection((HA_HOST, HA_PORT), timeout=timeout):
            return True
    except OSError:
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
    except (OSError, http.client.HTTPException):
        return False
    finally:
        conn.close()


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
        result = _run_hidden(["netstat", "-ano"], timeout=5.0)
    except Exception:
        return None
    for line in (result.stdout or "").splitlines():
        parts = line.split()
        if len(parts) < 5 or parts[0] != "TCP" or parts[3] != "LISTENING":
            continue
        if parts[1].endswith(f":{port}") and parts[4].isdigit():
            return int(parts[4])
    return None


def _ha_tree_root(pid: int) -> int | None:
    """Retourne le PID Home Assistant à tuer, ou None si le port n'est pas à HA."""
    if sys.platform != "win32":
        return None
    command = (
        f"$p = Get-CimInstance Win32_Process -Filter \"ProcessId={pid}\"; "
        "if ($p -and ($p.CommandLine -match 'hass_win|homeassistant')) { "
        "$parent = Get-CimInstance Win32_Process -Filter \"ProcessId=$($p.ParentProcessId)\"; "
        "if ($parent -and ($parent.CommandLine -match 'hass_win|homeassistant')) "
        "{ $parent.ProcessId } else { $p.ProcessId } }"
    )
    try:
        result = _run_hidden(["powershell.exe", "-NoProfile", "-Command", command], timeout=8.0)
    except Exception:
        return None
    text = (result.stdout or "").strip()
    return int(text) if text.isdigit() else None


def _taskkill_tree(pid: int) -> bool:
    if sys.platform != "win32":
        return False
    try:
        result = _run_hidden(["taskkill", "/PID", str(pid), "/T", "/F"], timeout=10.0)
    except Exception:
        log.exception("Échec de taskkill pour le PID %s", pid)
        return False
    if result.returncode != 0:
        detail = (result.stderr or result.stdout or "").strip()[:200]
        log.warning("taskkill PID %s code %s : %s", pid, result.returncode, detail)
        return False
    return True


def kill_ha_listener() -> bool:
    """Arrête l'arbre Home Assistant qui écoute sur 8123 (bloqué ou orphelin)."""
    pid = _find_port_listener(HA_PORT)
    if pid is None:
        return False
    root = _ha_tree_root(pid)
    if root is None:
        log.warning("Port %d occupé par un processus qui n'est pas Home Assistant (PID %s)", HA_PORT, pid)
        return False
    if not _taskkill_tree(root):
        return False
    log.warning("Processus Home Assistant arrêté (PID %s, arbre %s)", pid, root)
    return True


class HaSupervisor:
    """Surveille Home Assistant et le relance sans interruption prolongée."""

    def __init__(self) -> None:
        self.proc: subprocess.Popen | None = None
        self.log_handles: list = []
        self.started_at = 0.0
        self.ready_seen = False
        self.unhealthy_since: float | None = None
        self.next_launch_at = 0.0
        self.starts = 0
        self.last_error = ""

    def _env(self) -> dict[str, str]:
        python_dir = HA_BASE / "python"
        env = os.environ.copy()
        env["WINPYDIR"] = str(python_dir)
        env["PATH"] = f"{python_dir};{python_dir / 'Scripts'};{env.get('PATH', '')}"
        env["HOME"] = str(HA_SETTINGS)
        env["PYTHONIOENCODING"] = "utf-8"
        env["PYTHONUTF8"] = "1"
        return env

    def _close_logs(self) -> None:
        for handle in self.log_handles:
            try:
                handle.close()
            except OSError:
                pass
        self.log_handles = []

    def launch(self, now: float) -> None:
        if not HA_PYTHON.exists():
            self.last_error = f"interpréteur HA introuvable: {HA_PYTHON}"
            self.next_launch_at = now + LAUNCH_ERROR_DELAY_S
            log.error(self.last_error)
            return
        flags = subprocess.CREATE_NO_WINDOW if sys.platform == "win32" else 0
        try:
            HA_LOGS.mkdir(parents=True, exist_ok=True)
            for name in ("ha.out.log", "ha.err.log"):
                self.log_handles.append(
                    open(HA_LOGS / name, "a", encoding="utf-8", errors="replace")
                )
            self.proc = subprocess.Popen(
                [str(HA_PYTHON), "-m", "hass_win", "--config", str(HA_CONFIG)],
                cwd=str(HA_BASE),
                env=self._env(),
                stdin=subprocess.DEVNULL,
                stdout=self.log_handles[0],
                stderr=self.log_handles[1],
                creationflags=flags,
            )
        except Exception as exc:
            self.last_error = f"échec lancement HA: {exc}"
            self.proc = None
            self._close_logs()
            self.next_launch_at = now + LAUNCH_ERROR_DELAY_S
            log.exception(self.last_error)
            return
        self.started_at = now
        self.ready_seen = False
        self.unhealthy_since = None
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
            _taskkill_tree(proc.pid)
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
        self._close_logs()
        self.ready_seen = False
        self.unhealthy_since = None
        if ha_port_open(timeout=0.3):
            kill_ha_listener()

    def schedule_restart(self, now: float, reason: str) -> None:
        self.next_launch_at = now + RESTART_DELAY_S
        log.warning("Redémarrage de Home Assistant dans %.0f s (%s)", RESTART_DELAY_S, reason)

    def _handle_exit(self, now: float, port_up: bool, healthy: bool) -> None:
        code = self.proc.returncode if self.proc is not None else None
        ran_for = now - self.started_at
        self._close_logs()
        self.proc = None
        self.unhealthy_since = None
        if healthy:
            # Le lanceur est mort mais le serveur HTTP répond encore : on le surveille.
            self.ready_seen = True
            log.warning(
                "Processus parent Home Assistant terminé (code %s) mais HTTP répond encore ; surveillance",
                code,
            )
            return
        self.ready_seen = False
        self.last_error = f"processus HA terminé (code {code})"
        log.warning("%s après %.0f s", self.last_error, ran_for)
        if port_up:
            kill_ha_listener()
        self.schedule_restart(now, self.last_error)

    def check(self) -> None:
        now = time.monotonic()
        port_up = ha_port_open()
        healthy = port_up and ha_http_ok()

        if self.proc is not None and self.proc.poll() is not None:
            self._handle_exit(now, port_up, healthy)
            return

        if healthy:
            if not self.ready_seen:
                log.info("Home Assistant répond en HTTP sur %s:%d", HA_HOST, HA_PORT)
            self.ready_seen = True
            self.unhealthy_since = None
            return

        if self.proc is None:
            if port_up:
                # Home Assistant lancé hors HaGuard et bloqué : on attend, puis on le relance.
                if self.unhealthy_since is None:
                    self.unhealthy_since = now
                    log.warning("Port %d ouvert mais Home Assistant ne répond pas en HTTP", HA_PORT)
                elif now - self.unhealthy_since >= DOWN_GRACE_S:
                    self.unhealthy_since = None
                    if kill_ha_listener():
                        self.last_error = "Home Assistant bloqué (processus externe arrêté)"
                        self.schedule_restart(now, self.last_error)
                    else:
                        self.last_error = f"port {HA_PORT} occupé par un processus non Home Assistant ou non arrêtable"
                        log.error(self.last_error)
                return
            if now >= self.next_launch_at:
                self.launch(now)
            return

        if self.ready_seen:
            if self.unhealthy_since is None:
                self.unhealthy_since = now
                log.warning(
                    "Home Assistant ne répond plus (port %s, HTTP %s)",
                    "ouvert" if port_up else "fermé",
                    "muet" if port_up else "injoignable",
                )
            elif now - self.unhealthy_since >= DOWN_GRACE_S:
                reason = "Home Assistant bloqué (HTTP sans réponse)" if port_up else "Home Assistant muet (port fermé)"
                self.last_error = reason
                self.stop(reason)
                self.schedule_restart(now, reason)
            return

        if now - self.started_at >= STARTUP_GRACE_S:
            reason = f"Home Assistant n'a pas répondu en HTTP en {STARTUP_GRACE_S:.0f} s"
            self.last_error = reason
            self.stop(reason)
            self.schedule_restart(now, reason)

    def status(self) -> dict:
        port_up = ha_port_open(timeout=0.3)
        return {
            "haListening": port_up,
            "httpOk": ha_http_ok(timeout=1.5) if port_up else False,
            "haPid": self.proc.pid if self.proc is not None and self.proc.poll() is None else None,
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
            if not isinstance(msg, dict):
                continue
            action = msg.get("action", msg.get("type", ""))
            if action == "ping":
                await ws.send(json.dumps({"type": "pong"}))
            elif action == "status":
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
