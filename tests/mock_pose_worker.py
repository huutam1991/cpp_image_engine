#!/usr/bin/env python3
"""Test-only binary transport endpoint; no AI inference."""
import struct
import sys

stream = sys.stdin.buffer
wire = sys.stdout.buffer
wire.write(b"KP01")
wire.flush()
while True:
    header = stream.read(8)
    if not header:
        break
    w, h = struct.unpack("<II", header)
    data = stream.read(w*h*3)
    assert len(data) == w*h*3
    if data[0] == 255:
        error = b"intentional error"
        wire.write(struct.pack("<II", 1, len(error)) + error)
        wire.flush()
        break
    if data[0] == 0:
        wire.write(struct.pack("<II", 0, 0))
    else:
        result = struct.pack("<56f", 5, 5, w-5, h-5, .95, *([w/2, h/2, 8]*17))
        wire.write(struct.pack("<II", 0, len(result)) + result)
    wire.flush()
