#!/usr/bin/env python3
"""Build an experimental AK PMFW package from RecoilSampler server data.

The server hook records the eye-rotation delta visible at each subsequent
shot.  The first row is therefore a baseline (zero), so this tool shifts the
observed rows left by one and repeats the final observed delta for the last
point.  The original package is never modified: a candidate package and a
JSON sidecar are written to the requested output paths.
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path

from sync_rust_pmfw import encode_pmfw, parse_pmfw


def load_points(export_path: Path, minimum_patterns: int) -> tuple[list[tuple[float, float]], dict]:
    document = json.loads(export_path.read_text(encoding="utf-8-sig"))
    if document.get("Weapon") != "rifle.ak":
        raise ValueError(f"{export_path}: expected rifle.ak export")
    patterns = int(document.get("Patterns", 0))
    if patterns < minimum_patterns:
        raise ValueError(f"{export_path}: only {patterns} patterns, need at least {minimum_patterns}")

    rows = document.get("MostProbableTable")
    if not isinstance(rows, list) or not rows:
        raise ValueError(f"{export_path}: MostProbableTable is missing")
    rows = sorted(rows, key=lambda row: int(row["Shot"]))
    shots = int(document.get("ShotsPerPattern", len(rows)))
    if len(rows) != shots:
        raise ValueError(f"{export_path}: expected {shots} table rows, received {len(rows)}")

    observed = [(float(row["Yaw"]), float(row["Pitch"])) for row in rows]
    if observed[0] != (0.0, 0.0):
        raise ValueError("the first row is not the expected zero baseline")

    # Shot N's recoil is visible in the eye delta before shot N+1.  Shift the
    # table and conservatively reuse the last observed delta for shot N-1.
    corrected = observed[1:] + [observed[-1]]
    metadata = {
        "format": "rust-ak-server-observed-corrected-v1",
        "weapon": "rifle.ak",
        "conditions": document.get("Conditions"),
        "table_method": "median eye-rotation delta, baseline shifted by one shot",
        "units": document.get("TableUnits", "degrees"),
        "source_patterns": patterns,
        "source_shots_per_pattern": shots,
        "baseline_policy": "drop zero baseline; repeat last observed delta for final point",
        "pattern": [{"x": x, "y": y} for x, y in corrected],
        "MaxAmmo": shots,
    }
    return corrected, metadata


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("export", type=Path, help="RecoilSampler_<SteamID>.json")
    parser.add_argument("--package", type=Path, default=Path("firmware/profile_packages/rust_universal_modules.pmfw"))
    parser.add_argument("--output-package", type=Path, required=True)
    parser.add_argument("--output-json", type=Path, required=True)
    parser.add_argument("--minimum-patterns", type=int, default=100)
    args = parser.parse_args()

    corrected, metadata = load_points(args.export, args.minimum_patterns)
    profiles = parse_pmfw(args.package)
    ak = next((profile for profile in profiles if profile.profile_id == "AK47"), None)
    if ak is None:
        raise ValueError(f"{args.package}: AK47 profile is missing")
    if ak.shots != len(corrected):
        raise ValueError(f"AK47 package expects {ak.shots} points, export has {len(corrected)}")
    metadata["package_source"] = str(args.package)
    metadata["package_original_points"] = [{"x": x, "y": y} for x, y in ak.points]
    metadata["RepeatDelay"] = float(ak.period_ms) / 1000.0
    ak.points = corrected

    args.output_package.parent.mkdir(parents=True, exist_ok=True)
    args.output_json.parent.mkdir(parents=True, exist_ok=True)
    args.output_package.write_bytes(encode_pmfw(profiles))
    json_document = {
        "rifle.ak": {
            "Pattern": metadata["pattern"],
            "MaxAmmo": metadata["MaxAmmo"],
            "RepeatDelay": metadata["RepeatDelay"],
        },
        "_metadata": metadata,
    }
    args.output_json.write_text(json.dumps(json_document, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"wrote {args.output_package}")
    print(f"wrote {args.output_json}")
    print(f"patterns={metadata['source_patterns']} points={len(corrected)}")


if __name__ == "__main__":
    main()
