# Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
"""two_partitions.py VOLUME IMAGE: a disk with an MBR that holds VOLUME twice."""
import struct
import sys

volume = open(sys.argv[1], "rb").read()
sectors = len(volume) // 512
starts = (2048, 2048 + sectors)
entries = b"".join(struct.pack("<B3sB3sII", 0, b"", 0x0C, b"", at, sectors) for at in starts)
with open(sys.argv[2], "wb") as disk:
    disk.write(b"\0" * 446 + entries + b"\0" * 32 + b"\x55\xaa")
    for at in starts:
        disk.seek(at * 512)
        disk.write(volume)
