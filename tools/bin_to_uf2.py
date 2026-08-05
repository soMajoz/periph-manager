#!/usr/bin/env python3
"""
Converts a raw Raspberry Pi Pico / RP2040 binary (.bin) into a bootloader Flash file (.uf2).
"""

import sys
import struct
import os

UF2_MAGIC_START0 = 0x0A324655
UF2_MAGIC_START1 = 0x9E5D5157
UF2_MAGIC_END = 0x0AB16F30
UF2_FLAG_FAMILY_ID = 0x00002000
RP2040_FAMILY_ID = 0xE48BFF56
FLASH_START_ADDRESS = 0x10000000
BLOCK_PAYLOAD_SIZE = 256

def convert_bin_to_uf2(bin_path: str, uf2_path: str) -> None:
    with open(bin_path, "rb") as f:
        data = f.read()

    total_blocks = (len(data) + BLOCK_PAYLOAD_SIZE - 1) // BLOCK_PAYLOAD_SIZE

    blocks = []
    for block_no in range(total_blocks):
        chunk = data[block_no * BLOCK_PAYLOAD_SIZE : (block_no + 1) * BLOCK_PAYLOAD_SIZE]
        if len(chunk) < BLOCK_PAYLOAD_SIZE:
            chunk += b'\x00' * (BLOCK_PAYLOAD_SIZE - len(chunk))

        target_addr = FLASH_START_ADDRESS + block_no * BLOCK_PAYLOAD_SIZE

        header = struct.pack(
            "<8I",
            UF2_MAGIC_START0,
            UF2_MAGIC_START1,
            UF2_FLAG_FAMILY_ID,
            target_addr,
            BLOCK_PAYLOAD_SIZE,
            block_no,
            total_blocks,
            RP2040_FAMILY_ID,
        )

        payload = chunk + b'\x00' * (476 - BLOCK_PAYLOAD_SIZE)
        footer = struct.pack("<I", UF2_MAGIC_END)

        block_data = header + payload + footer
        assert len(block_data) == 512
        blocks.append(block_data)

    with open(uf2_path, "wb") as f:
        for b in blocks:
            f.write(b)

    print(f"Successfully generated UF2 image: {uf2_path} ({total_blocks} blocks, {len(blocks) * 512} bytes)")

if __name__ == "__main__":
    if len(sys.argv) < 3:
        print("Usage: bin_to_uf2.py <input.bin> <output.uf2>")
        sys.exit(1)
    convert_bin_to_uf2(sys.argv[1], sys.argv[2])
