"""Conversion d'un etat Home Assistant vers l'etat EXO.

Partagee entre DomoticService (liste des appareils) et HomeGraph
(evenements state_changed), pour une seule logique de conversion.
"""

from __future__ import annotations


def ha_state_from_entity(entity_id: str, raw_state: dict) -> tuple[dict, bool]:
    """Convertit une entite HA en (etat EXO, en_ligne).

    Seuls les attributs non None sont repris : certaines entites (ex. Overkiz)
    annoncent des attributs a None.
    """
    state = str(raw_state.get("state") or "unavailable")
    attrs = raw_state.get("attributes") or {}
    domain = entity_id.split(".")[0] if "." in entity_id else ""
    if domain == "cover":
        position = attrs.get("current_position")
        out = {
            "on": state == "open",
            "position": position if position is not None else 0,
        }
    else:
        out = {"on": state not in ("off", "unavailable", "unknown")}
    if attrs.get("brightness") is not None:
        out["brightness"] = round(attrs["brightness"] / 255 * 100)
    if attrs.get("color_temp") is not None:
        out["color_temp"] = attrs["color_temp"]
    if attrs.get("rgb_color") is not None:
        out["color"] = attrs["rgb_color"]
    if attrs.get("volume_level") is not None:
        out["volume"] = round(attrs["volume_level"] * 100)
    if attrs.get("temperature") is not None:
        out["temp"] = attrs["temperature"]
    if attrs.get("source") is not None:
        out["source"] = attrs["source"]
    return out, state != "unavailable"
