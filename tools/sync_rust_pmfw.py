#!/usr/bin/env python3
"""Synchronize the Rust PMFW package with SARA's canonical Rust tables.

The PMFW record order and labels stay controller-owned. Capability flags are
derived from the checked-in Rust ``ItemContainer.CanAcceptItem`` export. For
weapons present in the supplied SARA script, the script's raw vectors are used
and converted to its standing (``STAND_STATE``) vectors. The runtime already
applies the matching 0.5 crouch factor, so this preserves SARA's standing and
crouched output without storing a second vector in the PMFW format. Weapons
which SARA does not define (currently T1_SMG, MINIGUN and SKS) retain the
points and timings from the existing PMFW package. RecoilPatterns.json remains
an explicit opt-in override for callers that need it.
"""

from __future__ import annotations

import argparse
import json
import re
import struct
import zlib
from dataclasses import dataclass
from pathlib import Path


PROFILE_SOURCE = {
    "AK47": (1, "AK47"),
    "LR300": (2, "LR300"),
    "MP5A4": (3, "MP5A4"),
    "THOMPSON": (4, "THOMPSON"),
    "Custom SMG": (5, "SMG"),
    "T1_SMG": (17, "T1_SMG"),
    "HMLMG": (6, "HMLMG"),
    "M249": (7, "M249"),
    "SAR": (8, "SAR"),
    "M39": (9, "M39"),
    "P250": (10, "P250"),
    "M92": (11, "M92"),
    "PROTOTYPE 17": (12, "PROTOTYPE"),
    "PYTHON": (13, "PYTHON"),
    "REVOLVER": (14, "REVOLVER"),
    "MINIGUN": (15, "MINIGUN"),
    "SKS": (16, "SKS"),
}

JSON_WEAPONS = {
    "AK47": "rifle.ak",
    "LR300": "rifle.lr300",
    "MP5A4": "smg.mp5",
    "THOMPSON": "smg.thompson",
    "Custom SMG": "smg.2",
    "T1_SMG": "t1_smg",
    "HMLMG": "hmlmg",
    "M249": "lmg.m249",
    "SAR": "rifle.semiauto",
    "M39": "rifle.m39",
    "P250": "pistol.semiauto",
    "M92": "pistol.m92",
    "PYTHON": "pistol.python",
    "REVOLVER": "pistol.revolver",
    "MINIGUN": "minigun",
    "SKS": "rifle.sks",
}

# First-pass field calibration from the latest in-game clamp observations.
# These are deliberately small, reversible corrections to the canonical
# trajectory points; timing and the profiles already reported as good are
# untouched.  Keep this table here (instead of editing SARA's source) so a
# future re-sync does not silently lose the calibration.
CALIBRATION_SCALES = {
    "M249": 1.15,          # under-compensating
    "THOMPSON": 1.06,      # moderate under-compensation
    "Custom SMG": 1.12,    # under-compensating
    "HMLMG": 1.12,         # under-compensating
    "M39": 1.12,           # under-compensating
    "M92": 1.25,           # strong under-compensation
    "PYTHON": 1.25,        # strong under-compensation
    "T1_SMG": 0.68,        # strong over-compensation
    "MINIGUN": 0.85,       # over-compensating
    "SKS": 0.85,           # over-compensating
}
CALIBRATION_REVISION = 1

DEFAULT_MODULE_COMPATIBILITY = Path("tools/rust-module-compatibility.json")


def load_module_capabilities(path: Path) -> dict[str, int]:
    """Convert the Rust attachment matrix into PMFW capability bitmasks.

    Rust's current ``weapon.mod.8x.scope`` is the one variable-zoom item and
    exposes both the 8x and 16x runtime zoom choices.  The legacy PMFW
    ``HANDMADE`` bit has no corresponding item in the current bundle and is
    intentionally left clear.
    """
    document = json.loads(path.read_text(encoding="utf-8-sig"))
    bits = document.get("module_bits")
    profiles = document.get("profiles")
    if not isinstance(bits, dict) or not isinstance(profiles, dict):
        raise ValueError(f"{path}: module_bits/profiles are missing")
    result: dict[str, int] = {}
    for profile_id, entry in profiles.items():
        if not isinstance(entry, dict) or not isinstance(entry.get("modules"), list):
            raise ValueError(f"{path}: invalid module entry for {profile_id!r}")
        capabilities = 0
        for module in entry["modules"]:
            if module not in bits:
                raise ValueError(f"{path}: unknown module {module!r}")
            bit = int(bits[module])
            if not 0 <= bit < 16:
                raise ValueError(f"{path}: invalid capability bit {bit} for {module!r}")
            capabilities |= 1 << bit
            if module == "weapon.mod.8x.scope":
                capabilities |= 1 << int(bits.get("weapon.mod.16x.scope", 4))
        result[profile_id] = capabilities
    return result


def apply_module_capabilities(profiles: list[Profile], matrix: dict[str, int]) -> None:
    for profile in profiles:
        if profile.profile_id in matrix:
            profile.capabilities = matrix[profile.profile_id]


def load_game_metadata(path: Path) -> dict[str, tuple[int, float]]:
    """Read verifiable magazine/timing metadata from the installed Rust client.

    The current client stores recoil as ranges/curves rather than a fixed
    per-shot vector.  We therefore use this file only for the magazine size and
    repeat delay here; the deterministic PMFW vectors remain sourced from the
    canonical pattern file.
    """
    document = json.loads(path.read_text(encoding="utf-8-sig"))
    profiles = document.get("profiles")
    if not isinstance(profiles, list):
        raise ValueError(f"{path}: profiles list is missing")
    metadata: dict[str, tuple[int, float]] = {}
    for item in profiles:
        if not isinstance(item, dict) or not item.get("available_in_client_bundle", False):
            continue
        profile_id = item.get("profile_id")
        if profile_id not in PROFILE_SOURCE:
            continue
        try:
            magazine_size = int(item["magazine_size"])
            repeat_delay_ms = float(item["repeat_delay_s"]) * 1000.0
        except (KeyError, TypeError, ValueError) as error:
            raise ValueError(f"{path}: invalid metadata for {profile_id!r}") from error
        if magazine_size <= 0 or repeat_delay_ms <= 0.0:
            raise ValueError(f"{path}: invalid magazine/timing for {profile_id!r}")
        metadata[profile_id] = (magazine_size, repeat_delay_ms)
    return metadata


def resize_points(points: list[tuple[float, float]], shots: int) -> list[tuple[float, float]]:
    """Match a legacy deterministic vector to the current magazine length.

    Rust's current ``nopattern`` recoil is stochastic, so extending a legacy
    vector with its final point is deliberately conservative: it preserves the
    known trajectory and avoids inventing a fake lateral pattern for shots that
    are not represented in the source table.
    """
    if not points or shots <= 0:
        raise ValueError("cannot resize an empty recoil vector")
    if len(points) >= shots:
        return points[:shots]
    return points + [points[-1]] * (shots - len(points))

EXPECTED_MODIFIERS = {
    "BaseRecoilModifiers": {
        "weapon.mod.8x.scope": 1.5,
        "weapon.mod.small.scope": 1.5,
        "weapon.mod.burstmodule": 0.65,
        "weapon.mod.muzzlebrake": 0.5,
        "weapon.mod.gascompressionovedrive": 1.1,
        "weapon.mod.silencer": 1.0,
    },
    "BaseFireRateModifiers": {
        "weapon.mod.burstmodule": 0.7,
        "weapon.mod.muzzleboost": 0.9,
        "weapon.mod.gascompressionovedrive": 1.2,
        "weapon.mod.silencer": 1.0,
    },
}

TABLE_RECORD = re.compile(
    r"\[(\d+)\]=\{\[1\]=\{([^}]*)\},\[2\]=\{([^}]*)\}",
    re.DOTALL,
)
NUMBER = re.compile(r'"([+-]?(?:\d+(?:\.\d*)?|\.\d+))"|([+-]?(?:\d+(?:\.\d*)?|\.\d+))')


@dataclass
class Profile:
    profile_id: str
    label: str
    flags: int
    reserved: int
    capabilities: int
    reserved_tail: int
    shots: int
    period_ms: float
    attack_ms: float
    points: list[tuple[float, float]]


def numbers(value: str) -> list[float]:
    return [float(quoted or plain) for quoted, plain in NUMBER.findall(value)]


def lua_scalar(source: str, name: str) -> float:
    match = re.search(rf"\b{re.escape(name)}\s*=\s*([+-]?(?:\d+(?:\.\d*)?|\.\d+))", source)
    if match is None:
        raise ValueError(f"Lua scalar {name} is missing")
    return float(match.group(1))


def sara_standing_factors(profile_id: str) -> tuple[float, float]:
    """Return SARA's no-module standing multipliers for X and Y.

    SARA builds ``FullTables`` from the raw ``qwnvnw473`` vectors.  Crouch is
    the raw vector; standing uses ``q=2`` for most weapons and ``r=1.98`` for
    the calibrated weapons. M249 intentionally uses ``r`` on X and ``q`` on
    Y. Encoding the standing vector lets the existing PMFW runtime's crouch
    scale reproduce both states.
    """
    table_index = PROFILE_SOURCE[profile_id][0]
    if table_index == 7:  # M249: X uses r, Y uses q in SARA.
        return 1.98, 2.0
    if table_index in (4, 5):  # Thompson and Custom SMG use q on both axes.
        return 2.0, 2.0
    return 1.98, 1.98


def sara_standing_points(profile_id: str, points: list[tuple[float, float]]) -> list[tuple[float, float]]:
    x_factor, y_factor = sara_standing_factors(profile_id)
    return [(x * x_factor, y * y_factor) for x, y in points]


def calibrated_points(profile_id: str, points: list[tuple[float, float]]) -> list[tuple[float, float]]:
    scale = CALIBRATION_SCALES.get(profile_id, 1.0)
    return [(x * scale, y * scale) for x, y in points]


def parse_lua(path: Path) -> tuple[dict[int, list[tuple[float, float]]], dict[str, tuple[int, float, float]]]:
    """Parse the current minified SARA script.

    Older SARA files called this section ``WeaponPatterns``. The current
    script stores the same raw vectors in ``qwnvnw473`` and has fourteen
    profiles (indices 1..14); missing PMFW profiles are deliberately left to
    the package fallback in :func:`main`.
    """
    source = path.read_text(encoding="utf-8-sig")
    try:
        start = source.index("qwnvnw473=") + len("qwnvnw473=")
        end = source.index("GunsBullets=", start)
    except ValueError as error:
        raise ValueError(f"{path}: SARA qwnvnw473 table section is missing") from error
    tables: dict[int, list[tuple[float, float]]] = {}
    for raw_index, raw_x, raw_y in TABLE_RECORD.findall(source[start:end]):
        xs = numbers(raw_x)
        ys = numbers(raw_y)
        if not xs or len(xs) != len(ys):
            raise ValueError(f"Lua profile {raw_index} has mismatched vectors")
        tables[int(raw_index)] = list(zip(xs, ys, strict=True))
    if not tables:
        raise ValueError(f"{path}: SARA recoil table is empty")

    metadata: dict[str, tuple[int, float, float]] = {}
    for profile_id, (table_index, prefix) in PROFILE_SOURCE.items():
        if table_index not in tables:
            continue
        try:
            metadata[profile_id] = (
                int(lua_scalar(source, f"{prefix}_BULLETS")),
                lua_scalar(source, f"{prefix}_RPM"),
                lua_scalar(source, f"{prefix}_AT"),
            )
        except ValueError as error:
            raise ValueError(f"{path}: metadata is missing for SARA profile {profile_id}") from error
    return tables, metadata


def parse_pmfw(path: Path) -> list[Profile]:
    raw = path.read_bytes()
    if len(raw) < 16 or raw[:4] != b"PMFW" or struct.unpack_from("<H", raw, 4)[0] != 2:
        raise ValueError("Only PMFW v2 packages are supported")
    profile_count = struct.unpack_from("<H", raw, 6)[0]
    payload_length, expected_crc = struct.unpack_from("<II", raw, 8)
    payload = raw[16:]
    if len(payload) != payload_length or zlib.crc32(payload) != expected_crc:
        raise ValueError("PMFW payload length or CRC is invalid")

    profiles: list[Profile] = []
    cursor = 0
    for _ in range(profile_count):
        header = payload[cursor : cursor + 20]
        if len(header) != 20:
            raise ValueError("PMFW profile header is truncated")
        id_length, label_length, flags, reserved = header[:4]
        point_count, shots = struct.unpack_from("<HH", header, 4)
        period_ms, attack_ms = struct.unpack_from("<ff", header, 8)
        capabilities, reserved_tail = struct.unpack_from("<HH", header, 16)
        cursor += 20
        profile_id = payload[cursor : cursor + id_length].decode("ascii")
        cursor += id_length
        label = payload[cursor : cursor + label_length].decode("ascii")
        cursor += label_length
        points = [struct.unpack_from("<ff", payload, cursor + index * 8) for index in range(point_count)]
        cursor += point_count * 8
        profiles.append(
            Profile(profile_id, label, flags, reserved, capabilities, reserved_tail, shots, period_ms, attack_ms, points)
        )
    if cursor != len(payload):
        raise ValueError("PMFW contains trailing bytes")
    return profiles


def encode_pmfw(profiles: list[Profile]) -> bytes:
    payload = bytearray()
    for profile in profiles:
        encoded_id = profile.profile_id.encode("ascii")
        encoded_label = profile.label.encode("ascii")
        payload.extend(
            struct.pack(
                "<BBBBHHffHH",
                len(encoded_id),
                len(encoded_label),
                profile.flags,
                profile.reserved,
                len(profile.points),
                profile.shots,
                profile.period_ms,
                profile.attack_ms,
                profile.capabilities,
                profile.reserved_tail,
            )
        )
        payload.extend(encoded_id)
        payload.extend(encoded_label)
        for x, y in profile.points:
            payload.extend(struct.pack("<ff", x, y))
    return b"PMFW" + struct.pack("<HHII", 2, len(profiles), len(payload), zlib.crc32(payload)) + payload


def validate_modifiers(path: Path) -> None:
    source = json.loads(path.read_text(encoding="utf-8-sig"))
    for group, expected_values in EXPECTED_MODIFIERS.items():
        actual_group = source.get(group)
        if not isinstance(actual_group, dict):
            raise ValueError(f"{path}: modifier group {group} is missing")
        for key, expected in expected_values.items():
            actual = actual_group.get(key)
            if actual is None or abs(float(actual) - expected) > 1e-6:
                raise ValueError(
                    f"{path}: {group}.{key} is {actual!r}, expected {expected}"
                )


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "lua",
        type=Path,
        nargs="?",
        help="canonical Rust_Macro_Universal_Modules.lua",
    )
    parser.add_argument("--json", type=Path, help="RecoilPatterns.json to override Lua patterns")
    parser.add_argument("--modifiers", type=Path, help="RecoilModifiers.json to validate runtime constants")
    parser.add_argument(
        "--game-recoil",
        type=Path,
        help="extracted rust-game-recoil.json for current magazine/timing metadata",
    )
    parser.add_argument(
        "--game-only",
        action="store_true",
        help="update an existing PMFW using only --game-recoil metadata",
    )
    parser.add_argument(
        "--module-compatibility",
        type=Path,
        default=DEFAULT_MODULE_COMPATIBILITY,
        help="Rust ItemContainer.CanAcceptItem compatibility export",
    )
    parser.add_argument(
        "--package",
        type=Path,
        default=Path("firmware/profile_packages/rust_universal_modules.pmfw"),
    )
    parser.add_argument("--check", action="store_true", help="fail instead of updating a stale package")
    args = parser.parse_args()
    module_capabilities = load_module_capabilities(args.module_compatibility)

    if args.game_only:
        if args.lua is not None or args.json or args.modifiers:
            parser.error("--game-only cannot be combined with lua, --json or --modifiers")
        if args.game_recoil is None:
            parser.error("--game-only requires --game-recoil")
        profiles = parse_pmfw(args.package)
        game_metadata = load_game_metadata(args.game_recoil)
        for profile in profiles:
            metadata = game_metadata.get(profile.profile_id)
            if metadata is None:
                continue
            profile.shots, profile.period_ms = metadata
            profile.points = resize_points(profile.points, profile.shots)
        apply_module_capabilities(profiles, module_capabilities)
        updated = encode_pmfw(profiles)
        current = args.package.read_bytes()
        if updated == current:
            print(f"PMFW already matches {args.game_recoil}")
            return
        if args.check:
            raise SystemExit(f"PMFW does not match {args.game_recoil}")
        args.package.write_bytes(updated)
        print(f"Updated {args.package} from {args.game_recoil}: {len(current)} -> {len(updated)} bytes")
        return

    if args.lua is None:
        parser.error("lua source is required unless --game-only is used")
    sara_tables, sara_metadata = parse_lua(args.lua)

    # Start with the SARA source where it has a profile, then let an explicit
    # JSON argument override those profiles. Profiles absent from SARA are not
    # synthesized: their current PMFW vectors remain the fallback source.
    source_points: dict[str, list[tuple[float, float]]] = {}
    source_metadata: dict[str, tuple[int, float, float]] = {}
    for profile_id, (table_index, _prefix) in PROFILE_SOURCE.items():
        if profile_id not in sara_metadata or table_index not in sara_tables:
            continue
        source_points[profile_id] = calibrated_points(
            profile_id,
            sara_standing_points(profile_id, sara_tables[table_index]),
        )
        source_metadata[profile_id] = sara_metadata[profile_id]

    if args.json:
        json_data = json.loads(args.json.read_text(encoding="utf-8-sig"))
        for profile_id, json_key in JSON_WEAPONS.items():
            weapon = json_data.get(json_key)
            if not isinstance(weapon, dict):
                raise ValueError(f"{args.json}: weapon {json_key} is missing")
            points = [(float(point["x"]), float(point["y"])) for point in weapon["Pattern"]]
            shots = int(weapon["MaxAmmo"])
            period_ms = float(weapon["RepeatDelay"]) * 1000.0
            if not points or period_ms <= 0.0 or (
                args.game_recoil is None and shots != len(points)
            ):
                raise ValueError(
                    f"{profile_id}: invalid JSON metadata "
                    f"(shots={shots}, points={len(points)}, period_ms={period_ms})"
                )
            table_index, _ = PROFILE_SOURCE[profile_id]
            del table_index  # The explicit JSON key is addressed by profile ID.
            source_points[profile_id] = calibrated_points(profile_id, points)
            _, _, attack_ms = source_metadata.get(
                profile_id,
                (shots, period_ms, 1.0),
            )
            source_metadata[profile_id] = (shots, period_ms, attack_ms)

    if args.modifiers:
        validate_modifiers(args.modifiers)

    profiles = parse_pmfw(args.package)
    if set(profile.profile_id for profile in profiles) != set(PROFILE_SOURCE):
        raise ValueError("PMFW profile identifiers do not match the canonical mapping")
    updated_from_sara: list[str] = []
    retained_from_package: list[str] = []
    for profile in profiles:
        if profile.profile_id in source_points:
            shots, period_ms, attack_ms = source_metadata[profile.profile_id]
            points = source_points[profile.profile_id]
            if shots != len(points) and args.game_recoil is None:
                raise ValueError(f"{profile.profile_id}: {shots} shots but {len(points)} source vectors")
            profile.shots = shots
            profile.period_ms = period_ms
            profile.attack_ms = attack_ms
            profile.points = points
            profile.reserved_tail = CALIBRATION_REVISION
            updated_from_sara.append(profile.profile_id)
        else:
            # Keep the checked-in profile verbatim for weapons which SARA does
            # not contain. This is intentional and is the fallback requested
            # by the profile migration workflow.
            if profile.reserved_tail != CALIBRATION_REVISION:
                profile.points = calibrated_points(profile.profile_id, profile.points)
                profile.reserved_tail = CALIBRATION_REVISION
            retained_from_package.append(profile.profile_id)

    if args.game_recoil:
        game_metadata = load_game_metadata(args.game_recoil)
        for profile in profiles:
            game_values = game_metadata.get(profile.profile_id)
            if game_values is None:
                continue
            profile.shots, profile.period_ms = game_values
            profile.points = resize_points(profile.points, profile.shots)

    apply_module_capabilities(profiles, module_capabilities)

    updated = encode_pmfw(profiles)
    current = args.package.read_bytes()
    if updated == current:
        sources = [str(args.lua)]
        if args.json:
            sources.append(str(args.json))
        if args.modifiers:
            sources.append(str(args.modifiers))
        print(f"PMFW already matches {', '.join(sources)}")
        print(f"SARA profiles: {', '.join(updated_from_sara) or 'none'}")
        print(f"Package fallback profiles: {', '.join(retained_from_package) or 'none'}")
        return
    if args.check:
        raise SystemExit(f"PMFW does not match {args.lua}")
    args.package.write_bytes(updated)
    print(f"Updated {args.package}: {len(current)} -> {len(updated)} bytes")
    print(f"SARA profiles: {', '.join(updated_from_sara) or 'none'}")
    print(f"Package fallback profiles: {', '.join(retained_from_package) or 'none'}")


if __name__ == "__main__":
    main()
