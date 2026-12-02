#!/usr/bin/env python3
"""Decrypt a PeriphProvisioner .penc report using the seller's private key."""

from __future__ import annotations

import argparse
import base64
import json
from pathlib import Path

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding
from cryptography.hazmat.primitives.ciphers.aead import AESGCM


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("report", type=Path)
    parser.add_argument(
        "--private-key",
        type=Path,
        default=Path.home() / ".periph-manager" / "report_private_key.pem",
    )
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()

    envelope = json.loads(args.report.read_text(encoding="utf-8"))
    private_key = serialization.load_pem_private_key(
        args.private_key.read_bytes(),
        password=None,
    )
    key = private_key.decrypt(
        bytes.fromhex(envelope["wrapped_key_hex"]),
        padding.OAEP(
            mgf=padding.MGF1(algorithm=hashes.SHA256()),
            algorithm=hashes.SHA256(),
            label=None,
        ),
    )
    report = AESGCM(key).decrypt(
        bytes.fromhex(envelope["nonce_hex"]),
        bytes.fromhex(envelope["ciphertext_hex"]),
        None,
    )
    output = args.output or args.report.with_suffix(".json")
    output.write_bytes(report)
    print(output)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
