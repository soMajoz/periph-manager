#!/usr/bin/env python3
"""Validate and stage the immutable Rust PMFW for release LittleFS images."""

from __future__ import annotations

import argparse
import shutil
import struct
import zlib
from pathlib import Path


def validate_pmfw(path: Path) -> None:
    raw = path.read_bytes()
    if len(raw) < 16 or raw[:4] != b"PMFW":
        raise SystemExit(f"{path}: not a PMFW package")
    version, profile_count, payload_length, expected_crc = struct.unpack_from("<HHII", raw, 4)
    payload = raw[16:]
    if version != 2:
        raise SystemExit(f"{path}: expected PMFW v2, got v{version}")
    if profile_count == 0 or payload_length != len(payload):
        raise SystemExit(f"{path}: invalid profile count or payload length")
    if zlib.crc32(payload) != expected_crc:
        raise SystemExit(f"{path}: payload CRC mismatch")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("package", type=Path)
    parser.add_argument("output_dir", type=Path)
    args = parser.parse_args()

    validate_pmfw(args.package)
    args.output_dir.mkdir(parents=True, exist_ok=True)
    destination = args.output_dir / "profile-fw-rust-a.pmfw"
    shutil.copyfile(args.package, destination)
    print(f"staged validated Rust PMFW: {destination} ({destination.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
