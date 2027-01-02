#!/usr/bin/env python3
# Test-only protocol endpoint. This is NOT an AI model.
import struct
import sys

wire = sys.stdout.buffer
wire.write(b"RF01")
wire.flush()
while True:
    head = sys.stdin.buffer.read(8)
    if not head:
        break
    w, h = struct.unpack("<II", head)
    n = w*h*3
    a = sys.stdin.buffer.read(n)
    b = sys.stdin.buffer.read(n)
    assert len(a) == len(b) == n
    if a[0] == 255:
        error = b"intentional protocol test error"
        wire.write(struct.pack("<II", 1, len(error)))
        wire.write(error)
        wire.flush()
        break
    f = struct.pack("<ff", 2.0, -1.0) * (w*h)
    r = struct.pack("<ff", -2.0, 1.0) * (w*h)
    wire.write(struct.pack("<II", 0, len(f)+len(r)))
    wire.write(f)
    wire.write(r)
    wire.flush()
