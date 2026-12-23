#!/usr/bin/env python3
"""Crée un jeton d'administration EXO dans le fichier des jetons.

Le jeton en clair (préfixe « exo_ ») est affiché une seule fois. Seule son
empreinte SHA-256 est écrite dans config/api/tokens.json, au format attendu
par TokenStore. Le fichier est écrit de façon atomique et les jetons
existants sont conservés.

Après la création, redémarrer EXO pour que l'API charge le fichier :
    schtasks /End /TN EXO

Exemples :
    .venv/Scripts/python.exe tools/api/create_admin_token.py
    .venv/Scripts/python.exe tools/api/create_admin_token.py --name "Administration HAL9000"
    .venv/Scripts/python.exe tools/api/create_admin_token.py --force
"""

from __future__ import annotations

import argparse
import base64
import datetime as _dt
import hashlib
import json
import os
import secrets
import sys
import tempfile
from pathlib import Path

PROJECT_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_CONFIG = PROJECT_ROOT / "config" / "api" / "api.json"
DEFAULT_NAME = "Administration HAL9000"


def _now_utc() -> _dt.datetime:
    return _dt.datetime.now(_dt.timezone.utc).replace(microsecond=0)


def _iso_utc(value: _dt.datetime) -> str:
    return value.astimezone(_dt.timezone.utc).replace(microsecond=0).isoformat().replace(
        "+00:00", "Z"
    )


def _tokens_path(config_path: Path | None, explicit: Path | None) -> Path:
    if explicit is not None:
        return explicit
    if config_path is None:
        env_path = os.environ.get("EXO_API_CONFIG", "").strip()
        config_path = Path(env_path) if env_path else DEFAULT_CONFIG
    try:
        config = json.loads(config_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise SystemExit(f"Lecture de la configuration API impossible ({config_path}) : {exc}")
    tokens_file = (config.get("storage") or {}).get("tokensFile")
    if not isinstance(tokens_file, str) or not tokens_file.strip():
        raise SystemExit(f"storage.tokensFile absent dans {config_path}")
    path = Path(tokens_file.strip())
    return path if path.is_absolute() else PROJECT_ROOT / path


def _new_token() -> str:
    raw = secrets.token_bytes(32)
    encoded = base64.urlsafe_b64encode(raw).rstrip(b"=").decode("ascii")
    return "exo_" + encoded


def _new_token_id(existing: set[str]) -> str:
    while True:
        token_id = "tok_" + secrets.token_hex(8)
        if token_id not in existing:
            return token_id


def _token_expiry(entry: dict) -> _dt.datetime | None:
    value = entry.get("expiresAt")
    if not isinstance(value, str) or not value.strip():
        return None
    try:
        parsed = _dt.datetime.fromisoformat(value.strip().replace("Z", "+00:00"))
    except ValueError:
        return None
    if parsed.tzinfo is None:
        parsed = parsed.replace(tzinfo=_dt.timezone.utc)
    return parsed.astimezone(_dt.timezone.utc)


def _has_active_admin(tokens: list, now: _dt.datetime) -> str | None:
    for entry in tokens:
        if not isinstance(entry, dict):
            continue
        if entry.get("role") != "administration" or not entry.get("enabled", True):
            continue
        expiry = _token_expiry(entry)
        if expiry is None or expiry > now:
            return str(entry.get("tokenId") or "token inconnu")
    return None


def _write_atomic(path: Path, payload: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, temp_name = tempfile.mkstemp(prefix=".tokens-", suffix=".tmp", dir=path.parent)
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="\n") as handle:
            json.dump(payload, handle, ensure_ascii=False, indent=2)
            handle.write("\n")
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(temp_name, path)
        try:
            os.chmod(path, 0o600)
        except OSError:
            pass
    finally:
        if os.path.exists(temp_name):
            os.unlink(temp_name)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Crée un jeton d'administration EXO (affiché une seule fois)."
    )
    parser.add_argument(
        "--name",
        default=DEFAULT_NAME,
        help=f"Nom de l'appareil (défaut : {DEFAULT_NAME!r})",
    )
    parser.add_argument(
        "--tokens-file",
        type=Path,
        help="Fichier des jetons (défaut : storage.tokensFile de config/api/api.json)",
    )
    parser.add_argument(
        "--config",
        type=Path,
        help="Configuration API (défaut : config/api/api.json ou EXO_API_CONFIG)",
    )
    parser.add_argument(
        "--force",
        action="store_true",
        help="Créer un jeton même si un jeton d'administration actif existe",
    )
    args = parser.parse_args()

    name = args.name.strip()
    if not name or len(name) > 80:
        print("ERREUR: le nom doit contenir 1 à 80 caractères.", file=sys.stderr)
        return 1

    tokens_path = _tokens_path(args.config, args.tokens_file)
    now = _now_utc()
    root: dict = {"version": 1, "tokens": []}
    if tokens_path.exists():
        try:
            existing = json.loads(tokens_path.read_text(encoding="utf-8"))
        except (OSError, ValueError) as exc:
            print(
                f"ERREUR: lecture de {tokens_path} impossible : {exc}",
                file=sys.stderr,
            )
            return 1
        if not isinstance(existing, dict) or not isinstance(existing.get("tokens", []), list):
            print(f"ERREUR: format invalide dans {tokens_path}.", file=sys.stderr)
            return 1
        root = existing
        root.setdefault("version", 1)
        root.setdefault("tokens", [])
    tokens = root["tokens"]

    active_admin = _has_active_admin(tokens, now)
    if active_admin is not None and not args.force:
        print(
            f"Un jeton d'administration actif existe déjà ({active_admin}).\n"
            "Utilise-le pour créer un code d'appairage, ou relance avec --force "
            "pour créer un autre jeton.",
            file=sys.stderr,
        )
        return 1

    plain_token = _new_token()
    token_id = _new_token_id(
        {str(entry.get("tokenId")) for entry in tokens if isinstance(entry, dict)}
    )
    expires_at = now + _dt.timedelta(days=365)
    tokens.append(
        {
            "tokenId": token_id,
            "tokenHash": hashlib.sha256(plain_token.encode("utf-8")).hexdigest(),
            "deviceName": name,
            "deviceType": "desktop",
            "role": "administration",
            "createdAt": _iso_utc(now),
            "expiresAt": _iso_utc(expires_at),
            "enabled": True,
        }
    )
    try:
        _write_atomic(tokens_path, root)
    except OSError as exc:
        print(f"ERREUR: écriture de {tokens_path} impossible : {exc}", file=sys.stderr)
        return 1

    print("Jeton d'administration créé.")
    print(f"  tokenId    : {token_id}")
    print(f"  appareil   : {name}")
    print(f"  expiration : {_iso_utc(expires_at)}")
    print(f"  fichier    : {tokens_path}")
    print()
    print("Jeton en clair (affiché une seule fois, à copier maintenant) :")
    print(plain_token)
    print()
    print("Redémarre EXO pour que l'API charge le fichier :")
    print("  schtasks /End /TN EXO")
    print("Puis attends que https://exo.hal9000.local/health/ready réponde 200.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
