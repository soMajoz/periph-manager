"""Summarise a CAPTURE_RUST_RECOIL_DEBUG.ps1 session.

The controller trace is the movement that the ESP32 attempted to put on the
HID UART.  The CSV is what Windows Raw Input delivered, grouped by HID path so
the physical mouse and the virtual G502 can be compared independently.
"""

from __future__ import annotations

import argparse
import csv
import re
from collections import defaultdict
from pathlib import Path


FIELD_RE = re.compile(r"(?P<key>[a-z_]+)=(?P<value>[^ ]+)")


def parse_trace(path: Path) -> tuple[dict[str, str], list[dict[str, str]]]:
    summary: dict[str, str] = {}
    shots: list[dict[str, str]] = []
    for line in path.read_text(encoding="utf-8-sig", errors="replace").splitlines():
        if line.startswith("PM1 TRACE BEGIN "):
            summary = {m.group("key"): m.group("value") for m in FIELD_RE.finditer(line)}
        elif line.startswith("PM1 TRACE SHOT "):
            shots.append({m.group("key"): m.group("value") for m in FIELD_RE.finditer(line)})
    return summary, shots


def parse_windows(path: Path) -> dict[str, dict[str, int]]:
    devices: dict[str, dict[str, int]] = defaultdict(lambda: {"events": 0, "dx": 0, "dy": 0})
    with path.open(newline="", encoding="utf-8-sig", errors="replace") as source:
        for row in csv.DictReader(source):
            device = row.get("device_path", "")
            if not device:
                continue
            item = devices[device]
            item["events"] += 1
            item["dx"] += int(row.get("dx", "0"))
            item["dy"] += int(row.get("dy", "0"))
    return devices


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("session", type=Path)
    args = parser.parse_args()
    trace_summary, shots = parse_trace(args.session / "controller-trace.log")
    windows = parse_windows(args.session / "windows-raw-input.csv")

    print("controller:", " ".join(f"{key}={value}" for key, value in trace_summary.items()))
    print(f"controller_shot_records={len(shots)}")
    if shots:
        first = shots[0]
        last = shots[-1]
        print(
            "controller_first_last="
            f"shot {first.get('shot')}->{last.get('shot')} "
            f"target ({first.get('target_x')},{first.get('target_y')})"
            f"->({last.get('target_x')},{last.get('target_y')})"
        )
    controller_x = int(trace_summary.get("sum_x", "0"))
    controller_y = int(trace_summary.get("sum_y", "0"))
    physical_x = int(trace_summary.get("physical_x", "0"))
    physical_y = int(trace_summary.get("physical_y", "0"))
    print(
        f"controller_plus_physical=({controller_x + physical_x},{controller_y + physical_y}) "
        f"physical_reports={trace_summary.get('physical', '0')}"
    )
    for device, values in sorted(windows.items()):
        dx = values["dx"] - (controller_x + physical_x)
        dy = values["dy"] - (controller_y + physical_y)
        print(
            f"windows device={device} events={values['events']} "
            f"sum=({values['dx']},{values['dy']}) "
            f"vs_controller_plus_physical_delta=({dx},{dy})"
        )


if __name__ == "__main__":
    main()
