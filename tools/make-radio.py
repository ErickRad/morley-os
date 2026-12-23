#!/usr/bin/env python3
"""Packs the linked radio module into the format the kernel loads from flash.

  tools/make-radio.py radio.elf OBJCOPY radio.mrf

@author Érick Radmann
"""
import struct
import subprocess
import sys
import zlib


def main(elf_path, objcopy, output_path):
    """Writes header (magic, CRC-32, code size, data size), code and data.

    @param elf_path linked module
    @param objcopy objcopy program of the toolchain
    @param output_path file to write
    @author Érick Radmann
    """
    parts = []
    for section in (".text", ".data"):
        raw = output_path + section
        subprocess.run([objcopy, "-O", "binary", "-j", section, elf_path, raw], check=True)
        with open(raw, "rb") as f:
            parts.append(f.read())
        assert len(parts[-1]) % 4 == 0
    body = struct.pack("<2I", len(parts[0]), len(parts[1])) + parts[0] + parts[1]
    with open(output_path, "wb") as f:
        f.write(b"MRF1" + struct.pack("<I", zlib.crc32(body)) + body)
    print(f"{output_path}: code {len(parts[0])}, data {len(parts[1])} bytes")


if len(sys.argv) != 4:
    raise SystemExit(__doc__)
main(*sys.argv[1:])
