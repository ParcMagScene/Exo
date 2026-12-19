"""
EXO NetworkMap v2 — ARPScanner

Scan ARP local : extraction IP + MAC, détection gateway,
enrichissement vendor via OUI.
"""

from __future__ import annotations

import asyncio
import logging
import platform
import re
import time
from ipaddress import ip_address

log = logging.getLogger("networkmap.arp")


def is_device_ip(ip: str) -> bool:
    """Retourne True si l'IP peut désigner un appareil (valide, pas multicast)."""
    try:
        return not ip_address(ip).is_multicast
    except ValueError:
        return False


class ARPScanner:
    """Scanner ARP : balayage actif du sous-réseau puis lecture de la table ARP."""

    TIMEOUT = 2.0  # secondes
    SWEEP_PREFIX = "192.168.1."
    SWEEP_TIMEOUT_MS = 300
    SWEEP_CONCURRENCY = 64

    def __init__(self, vendor_lookup=None):
        self._vendor_lookup = vendor_lookup  # callable(mac) -> str
        self._last_scan: float = 0
        self._gateway_ip: str = ""
        self._gateway_mac: str = ""

    @property
    def gateway_ip(self) -> str:
        return self._gateway_ip

    @property
    def gateway_mac(self) -> str:
        return self._gateway_mac

    async def _sweep_subnet(self) -> None:
        """Balayage actif 192.168.1.1-254 pour remplir la table ARP."""
        is_windows = platform.system().lower() == "windows"
        sem = asyncio.Semaphore(self.SWEEP_CONCURRENCY)

        async def probe(ip: str) -> None:
            async with sem:
                if is_windows:
                    cmd = ["ping", "-n", "1", "-w", str(self.SWEEP_TIMEOUT_MS), ip]
                else:
                    cmd = ["ping", "-c", "1", "-W", "1", ip]
                try:
                    proc = await asyncio.create_subprocess_exec(
                        *cmd,
                        stdout=asyncio.subprocess.DEVNULL,
                        stderr=asyncio.subprocess.DEVNULL,
                    )
                    try:
                        await asyncio.wait_for(proc.communicate(), timeout=1.5)
                    except asyncio.TimeoutError:
                        proc.kill()
                        await proc.wait()
                except Exception:
                    pass

        await asyncio.gather(
            *(probe(f"{self.SWEEP_PREFIX}{i}") for i in range(1, 255)),
            return_exceptions=True,
        )

    async def scan(self, active_sweep: bool = True) -> list[dict]:
        """Parse ARP table (Windows: arp -a). Returns list of devices."""
        t0 = time.monotonic()
        results: list[dict] = []
        self._gateway_ip = ""
        self._gateway_mac = ""

        if active_sweep:
            t_sweep = time.monotonic()
            await self._sweep_subnet()
            log.info("Subnet sweep: 254 hosts (%dms)",
                     round((time.monotonic() - t_sweep) * 1000))

        try:
            proc = await asyncio.create_subprocess_exec(
                "arp", "-a",
                stdout=asyncio.subprocess.PIPE,
                stderr=asyncio.subprocess.PIPE,
            )
            stdout, _ = await asyncio.wait_for(
                proc.communicate(), timeout=self.TIMEOUT + 8
            )
            output = stdout.decode("utf-8", errors="ignore")

            for line in output.splitlines():
                m = re.search(
                    r"(\d+\.\d+\.\d+\.\d+)\s+"
                    r"([0-9a-fA-F]{2}[:-][0-9a-fA-F]{2}[:-]"
                    r"[0-9a-fA-F]{2}[:-][0-9a-fA-F]{2}[:-]"
                    r"[0-9a-fA-F]{2}[:-][0-9a-fA-F]{2})",
                    line,
                )
                if not m:
                    continue
                ip = m.group(1)
                # Ignorer les adresses multicast (224.0.0.0/4 : 224.x, 239.x...)
                # que Windows met dans la table ARP (mDNS, SSDP, IGMP).
                if not is_device_ip(ip):
                    continue
                mac = m.group(2).replace("-", ":").upper()

                if mac == "FF:FF:FF:FF:FF:FF":
                    continue

                vendor = ""
                if self._vendor_lookup:
                    vendor = self._vendor_lookup(mac)

                is_gateway = ip.endswith(".1") or ip.endswith(".254")
                if is_gateway and not self._gateway_mac:
                    self._gateway_ip = ip
                    self._gateway_mac = mac

                results.append({
                    "ip": ip,
                    "mac": mac,
                    "vendor": vendor,
                    "type": "router" if is_gateway else "unknown",
                    "online": True,
                    "source": "arp",
                    "last_seen": time.time(),
                })

        except asyncio.TimeoutError:
            log.warning("ARP scan timed out after %.1fs", self.TIMEOUT + 8)
        except Exception as e:
            log.warning("ARP scan failed: %s", e)

        elapsed_ms = round((time.monotonic() - t0) * 1000)
        self._last_scan = time.time()
        log.info("ARP scan: %d devices (%dms)", len(results), elapsed_ms)

        return results

    def metrics(self) -> dict:
        return {
            "gateway_ip": self._gateway_ip,
            "gateway_mac": self._gateway_mac,
            "last_scan": self._last_scan,
        }
