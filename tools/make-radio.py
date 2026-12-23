#!/usr/bin/env python3
"""Packs a linked radio module into the format the kernel loads from flash (net/radioModule.cpp).

  tools/make-radio.py radio.elf OBJCOPY radio.mrf

The Bluetooth module also has constants and code that run from flash: they go 64 and 128 KB after the start.

@author Érick Radmann
"""
import struct
import subprocess
import sys
import zlib


PAGE = 0x10000


def section(elf_path, objcopy, name, raw):
    """Extracts one section.

    @param elf_path linked module
    @param objcopy objcopy program of the toolchain
    @param name section
    @param raw temporary file
    @return its bytes; none if the module does not have it
    @author Érick Radmann
    """
    subprocess.run([objcopy, "-O", "binary", "-j", name, elf_path, raw], check=True)
    with open(raw, "rb") as f:
        data = f.read()
    assert len(data) % 4 == 0
    return data


def main(elf_path, objcopy, output_path):
    """Writes header (magic, CRC-32, code size, data size), code and data, and the part that runs from flash.

    @param elf_path linked module
    @param objcopy objcopy program of the toolchain
    @param output_path file to write
    @author Érick Radmann
    """
    code, data, constants, programs = [section(elf_path, objcopy, name, output_path + ".raw")
                                       for name in (".text", ".data", ".flash.rodata", ".flash.text")]
    body = struct.pack("<2I", len(code), len(data)) + code + data
    image = b"MRF2" + struct.pack("<I", zlib.crc32(body)) + body
    if programs:
        in_flash = constants.ljust(PAGE, b"\xff") + programs
        assert len(image) <= PAGE - 8 and len(constants) <= PAGE and len(programs) <= 2 * PAGE
        image = image.ljust(PAGE - 8, b"\xff") + struct.pack("<2I", len(in_flash), zlib.crc32(in_flash)) + in_flash
    with open(output_path, "wb") as f:
        f.write(image)
    print(f"{output_path}: code {len(code)}, data {len(data)}, in flash {len(constants) + len(programs)} bytes")


if len(sys.argv) != 4:
    raise SystemExit(__doc__)
main(*sys.argv[1:])
