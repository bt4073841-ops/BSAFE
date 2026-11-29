#!/usr/bin/env python3
"""Regenerate bsafe_recovery_linux/testdata/get_fixture_repo for golden `get` tests."""
from __future__ import annotations

import hashlib
import os
import struct
import sys

BASE = os.path.join(os.path.dirname(__file__), "..", "bsafe_recovery_linux", "testdata", "get_fixture_repo")


def crc32_bsafe(data: bytes) -> int:
    table: list[int] = []
    for i in range(256):
        c = i
        for _ in range(8):
            c = (0xEDB88320 ^ (c >> 1)) if (c & 1) else (c >> 1)
        table.append(c)
    crc = 0xFFFFFFFF
    for b in data:
        crc = table[(crc ^ b) & 0xFF] ^ (crc >> 8)
    return crc ^ 0xFFFFFFFF


def main() -> int:
    k_index_magic = 0x31534942
    k_index_file_magic_v2 = 0x32534942

    payload = bytes([(i * 7 + 13) & 0xFF for i in range(4096)])
    sha = hashlib.sha256(payload).digest()

    rec = bytearray(60)
    struct.pack_into("<I", rec, 0, k_index_magic)
    rec[4:36] = sha
    struct.pack_into("<I", rec, 36, 1)
    struct.pack_into("<Q", rec, 40, 0)
    struct.pack_into("<I", rec, 48, 4096)
    struct.pack_into("<I", rec, 52, 0)
    struct.pack_into("<I", rec, 56, crc32_bsafe(bytes(rec[:56])))

    idx = struct.pack("<I", k_index_file_magic_v2) + struct.pack("<I", 1) + bytes(rec)

    os.makedirs(os.path.join(BASE, "repo", "packs"), exist_ok=True)
    os.makedirs(os.path.join(BASE, "repo", "manifests", "catalogs"), exist_ok=True)

    k_pack_trailer_magic = 0x54505342
    trailer = bytearray(56)
    struct.pack_into("<I", trailer, 0, k_pack_trailer_magic)
    struct.pack_into("<I", trailer, 4, 1)
    struct.pack_into("<I", trailer, 8, 1)
    struct.pack_into("<Q", trailer, 12, len(payload))
    trailer[20:52] = sha
    struct.pack_into("<I", trailer, 52, crc32_bsafe(bytes(trailer[:52])))

    pack_path = os.path.join(BASE, "repo", "packs", "000001.bspack")
    with open(pack_path, "wb") as f:
        f.write(payload)
        f.write(trailer)

    with open(os.path.join(BASE, "expected_Readme_4096.bin"), "wb") as f:
        f.write(payload)
    with open(os.path.join(BASE, "repo", "manifests", "index.bsi"), "wb") as f:
        f.write(idx)

    lines = [
        '{"r":5,"p":5,"n":"","s":0,"d":1,"m":0}',
        '{"r":100,"p":5,"n":"Users","s":0,"d":1,"m":0}',
        '{"r":101,"p":100,"n":"Readme.txt","s":4096,"d":0,"m":0,"e":[[0,4096]]}',
    ]
    json_bytes = "\n".join(lines).encode("utf-8")
    magic16 = b"BSAFE_CATALOG\x00\x00\x00"
    header = bytearray(40)
    header[0:16] = magic16
    struct.pack_into("<I", header, 16, 1)
    struct.pack_into("<I", header, 20, 4096)
    struct.pack_into("<Q", header, 24, 3)
    struct.pack_into("<Q", header, 32, len(json_bytes))
    cat = bytes(header) + struct.pack("<Q", len(json_bytes)) + json_bytes
    with open(os.path.join(BASE, "repo", "manifests", "catalogs", "get-fixture.bscat"), "wb") as f:
        f.write(cat)

    meta = (
        '{"meta":{"ver":3,"machine":"fixture","volume":"C:","device":"\\\\.\\C:","fs":"NTFS",'
        '"mode":"full","chunk":4096,"size":4096,"pack_mib":4096,"ts":"2026-04-10T00:00:00Z"}}'
    )
    entry = '{"off":0,"len":4096,"sha":"' + sha.hex() + '"}'
    bsm_path = os.path.join(BASE, "repo", "manifests", "get-fixture.bsm")
    with open(bsm_path, "w", encoding="utf-8", newline="\n") as f:
        f.write(meta + "\n" + entry + "\n")

    bst = """<?xml version="1.0" encoding="UTF-8"?>
<bsafe>
<latest>get-fixture.bsm</latest>
<identity>
<computerName>fixture</computerName>
</identity>
</bsafe>
"""
    with open(os.path.join(BASE, "bsafe.bst"), "w", encoding="utf-8", newline="\n") as f:
        f.write(bst)

    print("Wrote", BASE)
    print("sha256", sha.hex())
    return 0


if __name__ == "__main__":
    sys.exit(main())
