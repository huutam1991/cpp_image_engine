#!/usr/bin/env python3
"""Persistent binary-protocol adapter for official torchvision RAFT-Small.
Only the flow fields are computed in Python; image rendering stays in C++.
"""
import argparse
import os
import struct
import sys

def read_exact(stream, size, allow_eof=False):
    chunks = bytearray()
    while len(chunks) < size:
        part = stream.read(size - len(chunks))
        if not part:
            if allow_eof and not chunks:
                return None
            raise EOFError("Truncated RAFT request")
        chunks.extend(part)
    return chunks

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--device", choices=("cuda", "cpu"), default="cuda")
    parser.add_argument("--cache", required=True)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    os.environ.setdefault("TORCH_HOME", args.cache)
    # Reserve original stdout exclusively for the binary protocol.
    wire = sys.stdout.buffer
    sys.stdout = sys.stderr
    import numpy as np
    import torch
    import torch.nn.functional as F
    from torchvision.models.optical_flow import raft_small, Raft_Small_Weights

    if args.device == "cuda" and not torch.cuda.is_available():
        raise RuntimeError("CUDA is not available in the RAFT environment. "
                           "Use IMAGE_ENGINE_RAFT_DEVICE=cpu or install CUDA PyTorch.")
    if args.device == "cpu":
        torch.set_num_threads(min(4, os.cpu_count() or 1))
    weights = Raft_Small_Weights.DEFAULT
    model = raft_small(weights=weights, progress=False).to(args.device).eval()
    transform = weights.transforms()

    def tensor(buf, width, height):
        # BGR from OpenCV -> contiguous RGB uint8 NCHW.
        array = np.frombuffer(buf, dtype=np.uint8).reshape(height, width, 3)
        rgb = np.ascontiguousarray(array[:, :, ::-1])
        return torch.from_numpy(rgb).permute(2, 0, 1)[None].to(args.device)

    def flow(a, b, width, height):
        padded_w = max(128, ((width + 7) // 8) * 8)
        padded_h = max(128, ((height + 7) // 8) * 8)
        # Torchvision preprocessing normalizes uint8 to [-1, 1].
        a, b = transform(a, b)
        padding = (0, padded_w - width, 0, padded_h - height)
        a = F.pad(a, padding, mode="replicate")
        b = F.pad(b, padding, mode="replicate")
        with torch.inference_mode():
            pred = model(a, b, num_flow_updates=12)[-1][0, :, :height, :width]
            arr = pred.permute(1, 2, 0).contiguous().float().cpu().numpy()
        if not np.isfinite(arr).all():
            raise RuntimeError("RAFT returned non-finite flow")
        return arr.astype("<f4", copy=False).tobytes()

    if args.check:
        # Verify the actual model executes, not just its imports.
        a = torch.zeros((1, 3, 128, 128), dtype=torch.uint8, device=args.device)
        assert len(flow(a, a, 128, 128)) == 128 * 128 * 8
        print(f"RAFT-Small {args.device}: model and inference OK")
        return
    wire.write(b"RF01")
    wire.flush()
    while True:
        header = read_exact(sys.stdin.buffer, 8, allow_eof=True)
        if header is None:
            return
        width, height = struct.unpack("<II", header)
        if not (8 <= width <= 768 and 8 <= height <= 768):
            raise ValueError("Invalid RAFT request dimensions")
        n = width * height * 3
        a = tensor(read_exact(sys.stdin.buffer, n), width, height)
        b = tensor(read_exact(sys.stdin.buffer, n), width, height)
        try:
            forward = flow(a, b, width, height)
            backward = flow(b, a, width, height)
            wire.write(struct.pack("<II", 0, len(forward) + len(backward)))
            wire.write(forward)
            wire.write(backward)
            wire.flush()
        except Exception as e:
            error = str(e).encode("utf-8", "replace")[:65536]
            wire.write(struct.pack("<II", 1, len(error)))
            wire.write(error)
            wire.flush()
            raise

if __name__ == "__main__":
    main()
