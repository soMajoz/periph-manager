#!/usr/bin/env python3
"""Extract weapon recoil properties from an installed Rust Unity build.

Rust's current client does not store a deterministic per-shot recoil table for
these weapons.  It stores RecoilProperties (ranges, curves and ADS scale) in
the serialized weapon prefabs.  This tool exports those values verbatim so the
firmware can be calibrated against the actual installed build instead of an
older hand-maintained table.

The script needs the optional ``UnityPy`` package (``python -m pip install
UnityPy``).  It only reads the game files.
"""

from __future__ import annotations

import argparse
import json
import math
import os
from pathlib import Path
from typing import Any

import UnityPy


PROFILE_PREFABS = {
    "AK47": "assets/prefabs/weapons/ak47u/ak47u.entity.prefab",
    "LR300": "assets/prefabs/weapons/lr300/lr300.entity.prefab",
    "MP5A4": "assets/prefabs/weapons/mp5/mp5.entity.prefab",
    "THOMPSON": "assets/prefabs/weapons/thompson/thompson.entity.prefab",
    "Custom SMG": "assets/prefabs/weapons/smg/smg.entity.prefab",
    "T1_SMG": "assets/prefabs/weapons/t1 smg/t1_smg.entity.prefab",
    "HMLMG": "assets/prefabs/weapons/hmlmg/hmlmg.entity.prefab",
    "M249": "assets/prefabs/weapons/m249/m249.entity.prefab",
    "SAR": "assets/prefabs/weapons/semi auto rifle/semi_auto_rifle.entity.prefab",
    "M39": "assets/prefabs/weapons/m39 emr/m39.entity.prefab",
    "P250": "assets/prefabs/weapons/semi auto pistol/pistol_semiauto.entity.prefab",
    "M92": "assets/prefabs/weapons/m92/m92.entity.prefab",
    # Prototype 17 uses the Glock entity prefab in the current client.  The
    # item catalogue points to this prefab even though the weapon keeps its
    # own Prototype 17 item shortname.
    "PROTOTYPE 17": "assets/prefabs/weapons/glockskin/glock.entity.prefab",
    "PYTHON": "assets/prefabs/weapons/python/python.entity.prefab",
    "REVOLVER": "assets/prefabs/weapons/revolver/pistol_revolver.entity.prefab",
    "MINIGUN": "assets/prefabs/weapons/minigun/minigun.entity.prefab",
    "SKS": "assets/prefabs/weapons/sks/sks.entity.prefab",
}


def finite(value: Any) -> Any:
    if isinstance(value, float):
        return value if math.isfinite(value) else None
    return value


def curve(value: Any) -> list[dict[str, Any]] | None:
    if value is None or not hasattr(value, "m_Curve"):
        return None
    result = []
    for key in value.m_Curve:
        result.append(
            {
                "time": finite(float(key.time)),
                "value": finite(float(key.value)),
                "in_slope": finite(float(key.inSlope)),
                "out_slope": finite(float(key.outSlope)),
            }
        )
    return result


def scalar(value: Any) -> Any:
    if isinstance(value, (int, bool, str)) or value is None:
        return value
    if isinstance(value, float):
        return finite(value)
    if hasattr(value, "m_Curve"):
        return curve(value)
    return repr(value)


def serialise_recoil(obj: Any) -> dict[str, Any]:
    fields = (
        "m_Name",
        "recoilYawMin",
        "recoilYawMax",
        "recoilPitchMin",
        "recoilPitchMax",
        "timeToTakeMin",
        "timeToTakeMax",
        "ADSScale",
        "movementPenalty",
        "clampPitch",
        "useCurves",
        "curvesAsScalar",
        "shotsUntilMax",
        "maxRecoilRadius",
        "overrideAimconeWithCurve",
        "aimconeCurveScale",
        "aimconeCurve",
        "yawCurve",
        "pitchCurve",
    )
    return {name: scalar(getattr(obj, name, None)) for name in fields}


def resolve_pointer(env: Any, pointer: Any) -> Any:
    if pointer is None or getattr(pointer, "m_PathID", 0) == 0:
        return None
    if pointer.m_FileID == 0:
        return pointer.read()
    assetsfile = pointer.assetsfile
    external = assetsfile.externals[pointer.m_FileID - 1]
    key = external.path.rsplit("/", 1)[-1].lower()
    target = env.find_file(key)
    if target is None:
        for cab_name, candidate in env.cabs.items():
            if cab_name.lower() == key:
                target = candidate
                break
    if target is None:
        raise FileNotFoundError(f"Unable to resolve Unity external file {external.path}")
    return target.objects[pointer.m_PathID].parse_as_object()


def object_index(env: Any) -> dict[str, Any]:
    index: dict[str, Any] = {}
    for obj in env.objects:
        if obj.type.name != "GameObject":
            continue
        try:
            index[str(obj.read().m_Name)] = obj
        except Exception:
            continue
    return index


def extract_profile(env: Any, index: dict[str, Any], profile_id: str, prefab: str | None) -> dict[str, Any]:
    if prefab is None:
        return {
            "profile_id": profile_id,
            "available_in_client_bundle": False,
            "reason": "item is listed, but no entity prefab is present in assetscenes.bundle",
        }
    game_object = index.get(prefab)
    if game_object is None:
        raise KeyError(f"GameObject not found: {prefab}")

    entity = None
    for component in game_object.read().m_Component:
        if component.component.type.name != "MonoBehaviour":
            continue
        parsed = component.component.read()
        if hasattr(parsed, "recoil"):
            entity = parsed
            break
    if entity is None:
        raise KeyError(f"Weapon component with recoil not found: {prefab}")

    primary = getattr(entity, "primaryMagazine", None)
    definition = getattr(primary, "definition", None)
    recoil_object = resolve_pointer(env, entity.recoil)
    override_object = resolve_pointer(env, recoil_object.newRecoilOverride)
    return {
        "profile_id": profile_id,
        "available_in_client_bundle": True,
        "prefab": prefab,
        "prefab_id": int(entity.prefabID),
        "repeat_delay_s": finite(float(entity.repeatDelay)),
        "automatic": bool(entity.automatic),
        "reload_time_s": finite(float(entity.reloadTime)),
        "magazine_size": int(getattr(definition, "builtInSize", 0) or 0),
        "recoil_properties": serialise_recoil(recoil_object),
        "new_recoil_override": serialise_recoil(override_object) if override_object is not None else None,
    }


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--rust-root",
        type=Path,
        default=Path(r"C:\Program Files (x86)\Steam\steamapps\common\Rust"),
    )
    parser.add_argument(
        "--output",
        type=Path,
        default=Path("tools/rust-game-recoil.json"),
    )
    args = parser.parse_args()

    shared = args.rust_root / "Bundles" / "shared"
    asset_scene = shared / "assetscenes.bundle"
    content = shared / "content.bundle"
    for path in (asset_scene, content):
        if not path.is_file():
            raise SystemExit(f"Rust bundle not found: {path}")

    env = UnityPy.load(str(asset_scene))
    env.load_file(str(content), is_dependency=True)
    index = object_index(env)
    profiles = [extract_profile(env, index, profile_id, prefab) for profile_id, prefab in PROFILE_PREFABS.items()]
    document = {
        "source": str(args.rust_root),
        "asset_scene": str(asset_scene),
        "content_bundle": str(content),
        "content_mtime": os.path.getmtime(content),
        "profiles": profiles,
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(document, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"Extracted {len(profiles)} weapon recoil definitions to {args.output}")


if __name__ == "__main__":
    main()
