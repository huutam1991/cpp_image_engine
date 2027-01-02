#!/usr/bin/env python3
"""Test-only protocol endpoint; not an AI model."""
import struct
import sys

wire = sys.stdout.buffer
wire.write(b"SG01")
wire.flush()
while True:
    header = sys.stdin.buffer.read(8)
    if not header:
        break
    w, h = struct.unpack("<II", header)
    data = sys.stdin.buffer.read(w * h * 3)
    assert len(data) == w * h * 3
    if data[0] == 255:
        msg = b"intentional segmentation test error"
        wire.write(struct.pack("<II", 1, len(msg)) + msg)
        wire.flush()
        break
    result = data[::3]
    wire.write(struct.pack("<II", 0, len(result)) + result)
    wire.flush()
