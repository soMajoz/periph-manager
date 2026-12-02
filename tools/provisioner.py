#!/usr/bin/env python3
"""Portable Windows provisioner for the Periph Manager hardware bundle.

This tool intentionally provides convenience and integrity checks only. It does
not claim to provide anti-extraction protection until ESP32 Secure Boot and
Flash Encryption are enabled on production hardware.
"""

from __future__ import annotations

import argparse
import contextlib
import ctypes
import hashlib
import io
import json
import os
import re
import shutil
import sys
import threading
import time
from pathlib import Path
from tkinter import END, BOTH, LEFT, StringVar, Tk, filedialog, messagebox
from tkinter import ttk

import esptool
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from serial.tools import list_ports


APP_NAME = "Periph Manager Provisioner"
ESP_BAUD = 460800
ESP_FLASH_ARGS = [
    "0x0",
    "bootloader.bin",
    "0x8000",
    "partition-table.bin",
    "0xe000",
    "ota_data_initial.bin",
    "0x10000",
    "esp32s3_controller.bin",
    "0x110000",
    "spiffs.bin",
]


def resource_root() -> Path:
    if getattr(sys, "frozen", False):
        return Path(sys._MEIPASS)  # type: ignore[attr-defined]
    return Path(__file__).resolve().parent.parent


def payload_root() -> Path:
    bundled = resource_root() / "payload"
    return bundled if bundled.is_dir() else resource_root() / "tools" / "provisioner_payload"


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def load_manifest() -> dict:
    path = payload_root() / "manifest.json"
    if not path.is_file():
        raise RuntimeError(f"Не найден manifest: {path}")
    return json.loads(path.read_text(encoding="utf-8"))


def verify_payload(manifest: dict, log) -> None:
    root = payload_root()
    for name, expected in manifest["files"].items():
        path = root / name
        if not path.is_file():
            raise RuntimeError(f"Не найден файл комплекта: {name}")
        actual = sha256(path)
        if actual != expected:
            raise RuntimeError(f"Хэш не совпал: {name}")
        log(f"OK: {name} · {path.stat().st_size} bytes")


def encrypt_report(report: dict, chip_id: str) -> Path:
    public_key = serialization.load_pem_public_key(
        (payload_root() / "report_public_key.pem").read_bytes(),
    )
    key = AESGCM.generate_key(bit_length=256)
    nonce = os.urandom(12)
    plaintext = json.dumps(report, ensure_ascii=False, indent=2).encode("utf-8")
    ciphertext = AESGCM(key).encrypt(nonce, plaintext, None)
    wrapped_key = public_key.encrypt(
        key,
        padding.OAEP(
            mgf=padding.MGF1(algorithm=hashes.SHA256()),
            algorithm=hashes.SHA256(),
            label=None,
        ),
    )
    safe_chip = re.sub(r"[^0-9A-Fa-f_-]", "_", chip_id)
    output = Path.cwd() / f"device-report-{safe_chip}-{int(time.time())}.penc"
    output.write_text(
        json.dumps(
            {
                "format": "periph-manager-report-v1",
                "algorithm": "RSA-OAEP-SHA256 + AES-256-GCM",
                "nonce_hex": nonce.hex(),
                "wrapped_key_hex": wrapped_key.hex(),
                "ciphertext_hex": ciphertext.hex(),
            },
            indent=2,
        ),
        encoding="utf-8",
    )
    return output


def candidate_ports() -> list[str]:
    ports = list(list_ports.comports())
    preferred = [
        p.device
        for p in ports
        if any(token in f"{p.description} {p.manufacturer}".upper()
               for token in ("CH340", "CH343", "WCH", "USB SERIAL"))
    ]
    return preferred or [p.device for p in ports]


def run_esptool(args: list[str]) -> str:
    output = io.StringIO()
    with contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
        try:
            result = esptool.main(args)
        except SystemExit as error:
            if error.code not in (None, 0):
                raise RuntimeError(output.getvalue() or f"esptool завершился с кодом {error.code}") from error
            result = 0
    if result not in (None, 0):
        raise RuntimeError(output.getvalue() or f"esptool завершился с кодом {result}")
    return output.getvalue()


def detect_chip(port: str) -> tuple[str, str]:
    text = run_esptool([
        "--chip", "esp32s3",
        "--port", port,
        "--baud", str(ESP_BAUD),
        "--before", "default-reset",
        "--after", "no-reset",
        "chip-id",
    ])
    if "ESP32-S3" not in text.upper():
        raise RuntimeError(f"Порт {port} не сообщил ESP32-S3:\n{text}")
    mac = re.search(r"MAC:\s*([0-9A-Fa-f:]{17})", text)
    chip_id = mac.group(1).upper() if mac else "unknown"
    return chip_id, text


def logical_drives() -> list[str]:
    buffer = ctypes.create_unicode_buffer(512)
    length = ctypes.windll.kernel32.GetLogicalDriveStringsW(len(buffer), buffer)
    raw = buffer[:length]
    return [drive for drive in raw.split("\x00") if drive]


def volume_label(root: str) -> str:
    label = ctypes.create_unicode_buffer(261)
    fs_name = ctypes.create_unicode_buffer(261)
    ctypes.windll.kernel32.GetVolumeInformationW(
        ctypes.c_wchar_p(root),
        label,
        len(label),
        None,
        None,
        None,
        fs_name,
        len(fs_name),
    )
    return label.value


def find_rpi_volume() -> str | None:
    for drive in logical_drives():
        if volume_label(drive).upper() == "RPI-RP2":
            return drive
    return None


def copy_uf2(log, timeout: int = 120) -> None:
    source = payload_root() / "rp2040_mouse_bridge.uf2"
    if not source.is_file():
        raise RuntimeError("В комплекте отсутствует rp2040_mouse_bridge.uf2")
    log("Зажмите BOOTSEL на RP2040 и подключите USB...")
    deadline = time.time() + timeout
    drive = None
    while time.time() < deadline:
        drive = find_rpi_volume()
        if drive:
            break
        time.sleep(0.5)
    if not drive:
        raise RuntimeError("Диск RPI-RP2 не появился за отведённое время")
    destination = Path(drive) / source.name
    shutil.copyfile(source, destination)
    log(f"UF2 скопирован на {drive}")
    deadline = time.time() + 30
    while time.time() < deadline and find_rpi_volume() == drive:
        time.sleep(0.5)
    log("RP2040 завершил приём UF2")


class Provisioner(Tk):
    def __init__(self):
        super().__init__()
        self.title(APP_NAME)
        self.geometry("780x560")
        self.minsize(680, 460)
        self.port = StringVar()
        self.status = StringVar(value="Готово к проверке комплекта")
        self._build_ui()
        self.refresh_ports()

    def _build_ui(self):
        root = ttk.Frame(self, padding=18)
        root.pack(fill=BOTH, expand=True)
        ttk.Label(root, text=APP_NAME, font=("Segoe UI", 18, "bold")).pack(anchor="w")
        ttk.Label(
            root,
            text="Безопасный режим: проверка файлов, ESP32-S3 и RP2040 без Secure Boot/eFuse.",
        ).pack(anchor="w", pady=(3, 14))

        top = ttk.Frame(root)
        top.pack(fill="x")
        ttk.Label(top, text="ESP32 COM:").pack(side=LEFT)
        self.port_box = ttk.Combobox(top, textvariable=self.port, state="readonly", width=22)
        self.port_box.pack(side=LEFT, padx=8)
        ttk.Button(top, text="Обновить", command=self.refresh_ports).pack(side=LEFT)
        ttk.Button(top, text="Проверить комплект", command=self.run_verify).pack(side=LEFT, padx=8)
        ttk.Button(top, text="Отчёт для продавца", command=self.run_report).pack(side=LEFT)

        actions = ttk.Frame(root)
        actions.pack(fill="x", pady=14)
        ttk.Button(actions, text="Проверить ESP32", command=self.run_detect).pack(side=LEFT)
        ttk.Button(actions, text="Прошить ESP32", command=self.run_flash).pack(side=LEFT, padx=8)
        ttk.Button(actions, text="Прошить RP2040", command=self.run_uf2).pack(side=LEFT)
        ttk.Button(actions, text="Полная установка", command=self.run_full).pack(side=LEFT, padx=8)

        ttk.Label(root, textvariable=self.status, foreground="#2563eb").pack(anchor="w", pady=(0, 6))
        self.log_box = ttk.Treeview(root, columns=("log",), show="", height=22)
        self.log_box.pack(fill=BOTH, expand=True)
        self.log_box.column("log", width=720)

    def write_log(self, text: str):
        self.after(0, lambda: self.log_box.insert("", END, values=(text,)))

    def set_status(self, text: str):
        self.after(0, lambda: self.status.set(text))

    def run_async(self, title: str, operation):
        def worker():
            try:
                self.set_status(title)
                operation(self.write_log)
                self.set_status("Готово")
            except Exception as error:
                self.write_log(f"ОШИБКА: {error}")
                self.set_status("Операция завершилась с ошибкой")
                self.after(0, lambda: messagebox.showerror(APP_NAME, str(error)))

        threading.Thread(target=worker, daemon=True).start()

    def refresh_ports(self):
        ports = candidate_ports()
        self.port_box["values"] = ports
        if ports and self.port.get() not in ports:
            self.port.set(ports[0])
        self.write_log(f"Найдено COM-портов: {len(ports)}")

    def run_verify(self):
        self.run_async("Проверка файлов", lambda log: verify_payload(load_manifest(), log))

    def run_detect(self):
        port = self.port.get().strip()
        if not port:
            messagebox.showwarning(APP_NAME, "Выберите COM-порт ESP32-S3")
            return

        def operation(log):
            verify_payload(load_manifest(), log)
            chip_id, output = detect_chip(port)
            log(f"ESP32-S3 обнаружен: {chip_id}")
            log(output.strip())

        self.run_async("Проверка ESP32-S3", operation)

    def run_report(self):
        port = self.port.get().strip()
        if not port:
            messagebox.showwarning(APP_NAME, "Выберите COM-порт ESP32-S3")
            return

        def operation(log):
            manifest = load_manifest()
            verify_payload(manifest, log)
            chip_id, esptool_output = detect_chip(port)
            report = {
                "format": "periph-manager-assembly-report-v1",
                "created_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                "tool": APP_NAME,
                "tool_version": manifest.get("tool_version", "1"),
                "port": port,
                "esp32_chip_id": chip_id,
                "esp32_esptool_output": esptool_output,
                "payload_manifest": manifest,
                "checks": {
                    "payload_hashes": True,
                    "esp32_detected": True,
                    "secure_boot": "not_checked",
                    "flash_encryption": "not_checked",
                },
            }
            output = encrypt_report(report, chip_id)
            log(f"Зашифрованный отчёт создан: {output}")

        self.run_async("Формирование отчёта", operation)

    def run_flash(self):
        port = self.port.get().strip()
        if not port:
            messagebox.showwarning(APP_NAME, "Выберите COM-порт ESP32-S3")
            return

        def operation(log):
            manifest = load_manifest()
            verify_payload(manifest, log)
            expected = manifest.get("expected_chip_id")
            chip_id, output = detect_chip(port)
            log(f"ESP32-S3: {chip_id}")
            if expected and expected.upper() != chip_id.upper():
                raise RuntimeError(f"Этот комплект предназначен для {expected}, обнаружен {chip_id}")
            root = payload_root()
            args = [
                "--chip", "esp32s3", "--port", port, "--baud", str(ESP_BAUD),
                "--before", "default-reset", "--after", "hard-reset",
                "write-flash", "--flash-mode", "dio", "--flash-freq", "80m",
                "--flash-size", "4MB",
            ]
            for item in ESP_FLASH_ARGS:
                args.append(str(root / item) if not item.startswith("0x") else item)
            log(run_esptool(args).strip())
            log("ESP32-S3 прошит")

        self.run_async("Прошивка ESP32-S3", operation)

    def run_uf2(self):
        self.run_async("Прошивка RP2040", copy_uf2)

    def run_full(self):
        def operation(log):
            verify_payload(load_manifest(), log)
            copy_uf2(log)
            port = self.port.get().strip()
            if not port:
                raise RuntimeError("Выберите COM-порт ESP32-S3")
            chip_id, _ = detect_chip(port)
            expected = load_manifest().get("expected_chip_id")
            if expected and expected.upper() != chip_id.upper():
                raise RuntimeError(f"Этот комплект предназначен для {expected}, обнаружен {chip_id}")
            self._flash_sync(port, log)

        self.run_async("Полная установка", operation)

    def _flash_sync(self, port: str, log):
        root = payload_root()
        args = [
            "--chip", "esp32s3", "--port", port, "--baud", str(ESP_BAUD),
            "--before", "default-reset", "--after", "hard-reset",
            "write-flash", "--flash-mode", "dio", "--flash-freq", "80m",
            "--flash-size", "4MB",
        ]
        for item in ESP_FLASH_ARGS:
            args.append(str(root / item) if not item.startswith("0x") else item)
        log(run_esptool(args).strip())


def write_manifest(payload: Path, expected_chip_id: str | None = None) -> None:
    names = [
        "bootloader.bin",
        "partition-table.bin",
        "ota_data_initial.bin",
        "esp32s3_controller.bin",
        "spiffs.bin",
        "rp2040_mouse_bridge.uf2",
        "report_public_key.pem",
    ]
    missing = [name for name in names if not (payload / name).is_file()]
    if missing:
        raise SystemExit("Отсутствуют файлы: " + ", ".join(missing))
    document = {
        "format": 1,
        "mode": "unlocked-development-provisioner",
        "tool_version": "0.1.0",
        "expected_chip_id": expected_chip_id.upper() if expected_chip_id else None,
        "files": {name: sha256(payload / name) for name in names},
    }
    (payload / "manifest.json").write_text(
        json.dumps(document, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    print(f"manifest created: {payload / 'manifest.json'}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--generate-manifest", type=Path)
    parser.add_argument("--expected-chip-id")
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.generate_manifest:
        write_manifest(args.generate_manifest, args.expected_chip_id)
        return 0
    if args.self_test:
        messages: list[str] = []
        verify_payload(load_manifest(), messages.append)
        print("\n".join(messages))
        return 0
    app = Provisioner()
    app.mainloop()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
