#!/usr/bin/env python3
"""Run a direct Windows mouse test that mirrors the AK47 part of SARA's Lua.

The normal device/controller path is deliberately not used here.  In live mode
the script sends relative mouse motion through user32.SendInput while the user
holds RMB + LMB.  By default it is a dry-run and only prints/writes the planned
trajectory, so an accidental invocation cannot move the mouse.

Source of the recoil values and timing model:
    F:\\real\\New Rust Logitech - SARA SCRIPTS .lua

The implementation follows the Lua semantics, including its 100 ms smoothing
window, fractional overflow accumulation, and the 33 ms remainder after the
100 ms attack portion of SARA's 133.3 ms AK47 shot interval.  (The Lua variable
is unfortunately named ``AK47_RPM`` although it is used as a millisecond
interval.)
"""

from __future__ import annotations

import argparse
import ctypes
import json
import math
import os
import re
import sys
import time
from dataclasses import dataclass, asdict
from datetime import datetime
from pathlib import Path
from typing import Callable, Iterable, Optional


DEFAULT_LUA = Path(r"F:\real\New Rust Logitech - SARA SCRIPTS .lua")
DEFAULT_LOG_DIR = Path(__file__).resolve().parent / "generated"


def sara_round(value: float) -> int:
    """Lua's round() from SARA (half away from zero)."""
    return math.floor(value + 0.5) if value >= 0 else math.ceil(value - 0.5)


def lua_mod_one(value: float) -> float:
    """Lua's value % 1 (unlike Python %, this is stated explicitly)."""
    return value - math.floor(value)


def parse_ak_arrays(lua_path: Path) -> tuple[list[float], list[float]]:
    """Extract the first weapon's X/Y arrays from qwnvnw473 in the Lua file."""
    text = lua_path.read_text(encoding="utf-8-sig")
    # The source is minified, but the brackets around the first weapon are
    # stable.  Limit the match to the first [1] entry so another weapon cannot
    # silently be selected if the script is reformatted later.
    pattern = re.compile(
        r"qwnvnw473\s*=\s*\{\s*\[1\]\s*=\s*\{\s*"
        r"\[1\]\s*=\s*\{([^}]*)\}\s*,\s*"
        r"\[2\]\s*=\s*\{([^}]*)\}",
        re.DOTALL,
    )
    match = pattern.search(text)
    if not match:
        raise ValueError(f"не найден блок qwnvnw473[1] в {lua_path}")

    def values(raw: str) -> list[float]:
        tokens = re.findall(r'"([^"\\]*(?:\\.[^"\\]*)*)"', raw)
        if not tokens:
            raise ValueError("массив recoil пуст или имеет неожиданный формат")
        try:
            return [float(token) for token in tokens]
        except ValueError as exc:
            raise ValueError(f"в массиве recoil есть нечисловое значение: {exc}") from exc

    x_values = values(match.group(1))
    y_values = values(match.group(2))
    if len(x_values) != len(y_values):
        raise ValueError(f"длины X/Y не совпадают: {len(x_values)} != {len(y_values)}")
    return x_values, y_values


@dataclass
class ShotPlan:
    shot: int
    raw_x: float
    raw_y: float
    scaled_x: float
    scaled_y: float
    target_x: int
    target_y: int
    overflow_x: float
    overflow_y: float


def build_plans(
    raw_x: Iterable[float],
    raw_y: Iterable[float],
    *,
    sensitivity: float,
    ads_sensitivity: float,
    fov: float,
    shots: int,
    module_multiplier: float = 1.0,
    silencer: float = 1.0,
) -> list[ShotPlan]:
    """Apply SARA's o/X/Y/overflow calculation for a no-module AK."""
    x_values = list(raw_x)
    y_values = list(raw_y)
    shots = min(shots, len(x_values), len(y_values))
    if shots <= 0:
        return []
    if sensitivity <= 0 or ads_sensitivity <= 0 or fov <= 0:
        raise ValueError("sens, ads и fov должны быть больше нуля")

    # Exact expression from the Lua script.
    o = -0.03 * sensitivity * ads_sensitivity * 3.6 * fov / 100.0
    factor = module_multiplier * silencer
    overflow_x = 0.0
    overflow_y = 0.0
    plans: list[ShotPlan] = []

    for index in range(shots):
        scaled_x = x_values[index] / o * factor
        scaled_y = y_values[index] / o * factor

        # Lua source:
        # OverFlowX=round(X)-X+OverFlowX; if OverFlowX>1 ...
        overflow_x = sara_round(scaled_x) - scaled_x + overflow_x
        if overflow_x > 1:
            overflow_x -= 1
            target_x = sara_round(scaled_x) + 1
        else:
            target_x = sara_round(scaled_x)

        # Lua's % is non-negative for a positive divisor.
        overflow_y = lua_mod_one(scaled_y) + overflow_y
        if overflow_y > 1:
            overflow_y -= 1
            target_y = sara_round(scaled_y) + 1
        else:
            target_y = sara_round(scaled_y)

        plans.append(
            ShotPlan(
                shot=index,
                raw_x=x_values[index],
                raw_y=y_values[index],
                scaled_x=scaled_x,
                scaled_y=scaled_y,
                target_x=target_x,
                target_y=target_y,
                overflow_x=overflow_x,
                overflow_y=overflow_y,
            )
        )
    return plans


def sleep_until(deadline: float, *, should_continue: Optional[Callable[[], bool]] = None) -> bool:
    """Sleep in short slices, allowing a live button-release abort."""
    while True:
        if should_continue is not None and not should_continue():
            return False
        remaining = deadline - time.perf_counter()
        if remaining <= 0:
            return True
        time.sleep(min(remaining, 0.001))


def sara_smoothing(
    duration_ms: int,
    target_x: int,
    target_y: int,
    emit: Callable[[int, int], bool],
    *,
    should_continue: Optional[Callable[[], bool]] = None,
) -> tuple[int, int, int, bool]:
    """Mirror Smoothing(c,d,e): emit rounded per-ms relative deltas."""
    previous_x = 0
    previous_y = 0
    sent_events = 0
    start = time.perf_counter()
    for k in range(duration_ms + 1):
        current_x = sara_round(k * target_x / duration_ms) if duration_ms else target_x
        current_y = sara_round(k * target_y / duration_ms) if duration_ms else target_y
        dx = current_x - previous_x
        dy = current_y - previous_y
        if dx or dy:
            if not emit(dx, dy):
                return previous_x, previous_y, sent_events, False
            sent_events += 1
        previous_x = current_x
        previous_y = current_y
        if not sleep_until(start + k / 1000.0, should_continue=should_continue):
            return previous_x, previous_y, sent_events, False
    return previous_x, previous_y, sent_events, True


if os.name == "nt":
    _DWORD = ctypes.c_ulong
    _ULONG_PTR = ctypes.c_ulonglong if ctypes.sizeof(ctypes.c_void_p) == 8 else ctypes.c_ulong

    class _MOUSEINPUT(ctypes.Structure):
        _fields_ = [
            ("dx", ctypes.c_long),
            ("dy", ctypes.c_long),
            ("mouseData", _DWORD),
            ("dwFlags", _DWORD),
            ("time", _DWORD),
            ("dwExtraInfo", _ULONG_PTR),
        ]

    class _INPUT(ctypes.Structure):
        _fields_ = [("type", _DWORD), ("mi", _MOUSEINPUT)]

    _INPUT_MOUSE = 0
    _MOUSEEVENTF_MOVE = 0x0001
    _VK_LBUTTON = 0x01
    _VK_RBUTTON = 0x02
    _VK_F12 = 0x7B
else:
    _INPUT = None  # type: ignore[assignment]


class WindowsMouse:
    def __init__(self) -> None:
        if os.name != "nt":
            raise RuntimeError("живой режим доступен только в Windows")
        self.user32 = ctypes.windll.user32

    def gate_down(self) -> bool:
        return bool(self.user32.GetAsyncKeyState(_VK_LBUTTON) & 0x8000) and bool(
            self.user32.GetAsyncKeyState(_VK_RBUTTON) & 0x8000
        )

    def abort_down(self) -> bool:
        return bool(self.user32.GetAsyncKeyState(_VK_F12) & 0x8000)

    def move_relative(self, dx: int, dy: int) -> bool:
        inp = _INPUT(type=_INPUT_MOUSE, mi=_MOUSEINPUT(dx, dy, 0, _MOUSEEVENTF_MOVE, 0, 0))
        sent = self.user32.SendInput(1, ctypes.byref(inp), ctypes.sizeof(_INPUT))
        return sent == 1


def wait_for_gate(mouse: WindowsMouse, timeout_s: float) -> str:
    deadline = time.perf_counter() + timeout_s
    while time.perf_counter() < deadline:
        if mouse.abort_down():
            return "f12"
        if mouse.gate_down():
            return "ready"
        time.sleep(0.01)
    return "timeout"


def default_log_path() -> Path:
    DEFAULT_LOG_DIR.mkdir(parents=True, exist_ok=True)
    stamp = datetime.now().strftime("%Y%m%d-%H%M%S")
    return DEFAULT_LOG_DIR / f"windows-sara-ak-{stamp}.json"


def main() -> int:
    parser = argparse.ArgumentParser(description="Прямой Windows-тест AK47 по логике SARA Lua")
    parser.add_argument("--lua", type=Path, default=DEFAULT_LUA, help="путь к Lua с qwnvnw473")
    parser.add_argument("--sens", type=float, default=0.7, help="SENSITIVITY (по умолчанию SARA: 0.7)")
    parser.add_argument("--ads", type=float, default=0.7, help="ADS_SENSITIVITY (по умолчанию SARA: 0.7)")
    parser.add_argument("--fov", type=float, default=90.0, help="FOV (по умолчанию 90)")
    parser.add_argument("--shots", type=int, default=30, help="число выстрелов, максимум 30")
    parser.add_argument("--attack-ms", type=int, default=100, help="окно Smoothing на выстрел")
    parser.add_argument(
        "--period-ms",
        "--rpm",
        dest="period_ms",
        type=float,
        default=133.3,
        help="интервал между выстрелами в мс; --rpm оставлен как алиас имени из Lua (по умолчанию 133.3)",
    )
    parser.add_argument("--gate-timeout", type=float, default=30.0, help="секунд ожидания RMB+LMB")
    parser.add_argument("--safety-timeout", type=float, default=10.0, help="максимальная длительность live-теста")
    parser.add_argument("--log", type=Path, default=None, help="JSON-файл отладочного лога")
    parser.add_argument("--live", action="store_true", help="реально отправлять движения через user32.SendInput")
    parser.add_argument("--dry-run", action="store_true", help="только рассчитать траекторию (режим по умолчанию)")
    args = parser.parse_args()

    if args.live and args.dry_run:
        parser.error("нельзя одновременно указывать --live и --dry-run")
    if args.shots < 1 or args.attack_ms < 1 or args.period_ms <= 0:
        parser.error("shots, attack-ms и period-ms должны быть положительными")

    try:
        raw_x, raw_y = parse_ak_arrays(args.lua)
        plans = build_plans(
            raw_x,
            raw_y,
            sensitivity=args.sens,
            ads_sensitivity=args.ads,
            fov=args.fov,
            shots=args.shots,
        )
    except (OSError, ValueError) as exc:
        print(f"Ошибка подготовки: {exc}", file=sys.stderr)
        return 2

    log_path = args.log or default_log_path()
    log_path.parent.mkdir(parents=True, exist_ok=True)
    period_ms = args.period_ms
    remainder_ms = max(0.0, period_ms - args.attack_ms)
    metadata = {
        "source_lua": str(args.lua),
        "weapon": "AK47",
        "mode": "live" if args.live else "dry-run",
        "sensitivity": args.sens,
        "ads_sensitivity": args.ads,
        "fov": args.fov,
        "shots_requested": args.shots,
        "shots_planned": len(plans),
        "attack_ms": args.attack_ms,
        "sara_ak47_rpm_variable_ms": args.period_ms,
        "period_ms": period_ms,
        "remainder_ms": remainder_ms,
        "module_multiplier": 1.0,
        "silencer": 1.0,
        "sara_semantics": "Smoothing + X/Y fractional overflow",
    }
    result = {"metadata": metadata, "shots": [asdict(plan) for plan in plans], "runtime": {}}

    print(f"Источник: {args.lua}")
    print(f"AK: {len(plans)} выстрелов, sens={args.sens:g}, ads={args.ads:g}, fov={args.fov:g}")
    print(f"План: smoothing={args.attack_ms} ms + остаток={remainder_ms:.1f} ms (интервал={args.period_ms:g} ms)")
    print("Первые 5 целей:", [(p.target_x, p.target_y) for p in plans[:5]])
    print("Сумма целей:", sum(p.target_x for p in plans), sum(p.target_y for p in plans))

    if not args.live:
        result["runtime"] = {"status": "dry-run", "sent_events": 0}
        log_path.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
        print(f"Dry-run: движения НЕ отправлялись. Лог: {log_path}")
        return 0

    mouse = WindowsMouse()
    print("LIVE: скрипт НЕ нажимает кнопки, а только двигает мышь. Зажмите RMB+LMB в игре. F12 — аварийная остановка. Ожидаю до", args.gate_timeout, "с")
    gate = wait_for_gate(mouse, args.gate_timeout)
    if gate != "ready":
        result["runtime"] = {"status": gate, "sent_events": 0}
        log_path.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
        print(f"Тест не запущен: {gate}. Лог: {log_path}")
        return 1

    run_start = time.perf_counter()
    sent_events = 0
    sent_x = 0
    sent_y = 0
    stopped = "completed"
    actual_shots: list[dict[str, object]] = []

    def should_continue() -> bool:
        if time.perf_counter() - run_start >= args.safety_timeout:
            return False
        return mouse.gate_down() and not mouse.abort_down()

    for plan in plans:
        if not should_continue():
            stopped = "released-or-f12-or-timeout"
            break

        shot_x = 0
        shot_y = 0
        shot_events = 0

        def emit(dx: int, dy: int) -> bool:
            nonlocal sent_events, sent_x, sent_y, shot_events, shot_x, shot_y
            if not should_continue():
                return False
            if not mouse.move_relative(dx, dy):
                return False
            sent_events += 1
            sent_x += dx
            sent_y += dy
            shot_events += 1
            shot_x += dx
            shot_y += dy
            return True

        _, _, _, ok = sara_smoothing(
            args.attack_ms,
            plan.target_x,
            plan.target_y,
            emit,
            should_continue=should_continue,
        )
        actual_shots.append(
            {
                "shot": plan.shot,
                "intended": [plan.target_x, plan.target_y],
                "sent": [shot_x, shot_y],
                "sendinput_events": shot_events,
                "smoothing_completed": ok,
            }
        )
        if not ok:
            stopped = "released-or-f12-or-sendinput-failure"
            break
        if not sleep_until(run_start + (plan.shot + 1) * period_ms / 1000.0, should_continue=should_continue):
            stopped = "released-or-f12-or-timeout"
            break

    result["runtime"] = {
        "status": stopped,
        "sent_events": sent_events,
        "sent_sum_x": sent_x,
        "sent_sum_y": sent_y,
        "elapsed_ms": (time.perf_counter() - run_start) * 1000.0,
        "shots": actual_shots,
    }
    log_path.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    print(f"LIVE завершён: {stopped}; SendInput events={sent_events}, sum=({sent_x},{sent_y})")
    print(f"Лог: {log_path}")
    return 0 if stopped == "completed" else 1


if __name__ == "__main__":
    raise SystemExit(main())
