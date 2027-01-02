#!/usr/bin/env python3
"""CPU-only torchvision semantic segmentation. Binary BGR -> foreground probability.
All downloads are restricted to the explicit --install mode (install_library.sh).
"""
import argparse
import hashlib
import os
from pathlib import Path
import re
import struct
import sys
import tempfile


def read_exact(stream, size, allow_eof=False):
    data = bytearray()
    while len(data) < size:
        part = stream.read(size - len(data))
        if not part:
            if allow_eof and not data:
                return None
            raise EOFError("Truncated segmentation request")
        data.extend(part)
    return data


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--device", choices=("cpu",), default="cpu")
    parser.add_argument("--cache", required=True)
    action = parser.add_mutually_exclusive_group()
    action.add_argument("--check", action="store_true")
    action.add_argument("--install", action="store_true")
    args = parser.parse_args()
    wire = sys.stdout.buffer
    sys.stdout = sys.stderr
    import numpy as np
    import torch
    from torchvision.models.segmentation import (
        lraspp_mobilenet_v3_large, LRASPP_MobileNet_V3_Large_Weights,
    )

    torch.set_num_threads(min(4, os.cpu_count() or 1))
    weights = LRASPP_MobileNet_V3_Large_Weights.COCO_WITH_VOC_LABELS_V1
    model_file = Path(args.cache) / "hub" / "checkpoints" / weights.url.rsplit("/", 1)[-1]
    match = re.search(r"-([0-9a-f]{8,64})\.pth$", model_file.name)
    if not match:
        raise RuntimeError("Unexpected torchvision segmentation checkpoint name")
    prefix = match.group(1)

    def valid_checkpoint():
        if not model_file.is_file():
            return False
        digest = hashlib.sha256()
        with model_file.open("rb") as f:
            for part in iter(lambda: f.read(1024 * 1024), b""):
                digest.update(part)
        return digest.hexdigest().startswith(prefix)

    if not valid_checkpoint():
        if not args.install:
            raise RuntimeError("LR-ASPP checkpoint missing or incompatible. Run bash install_library.sh.")
        model_file.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=model_file.parent, suffix=".download", delete=False) as f:
            temp = Path(f.name)
        try:
            torch.hub.download_url_to_file(weights.url, str(temp), hash_prefix=prefix, progress=True)
            os.replace(temp, model_file)
        finally:
            temp.unlink(missing_ok=True)

    categories = weights.meta["categories"]
    # Person and common movable VOC objects. Tables, sofas, chairs, plants
    # and TVs are NOT presumed moving; source motion still checks them.
    foreground = {"person", "aeroplane", "bicycle", "bird", "boat", "bottle",
                  "bus", "car", "cat", "cow", "dog", "horse", "motorbike",
                  "sheep", "train"}
    indices = [i for i, category in enumerate(categories) if category in foreground]
    if "person" not in categories or not indices:
        raise RuntimeError("Unexpected torchvision segmentation classes")
    model = lraspp_mobilenet_v3_large(weights=None, weights_backbone=None,
                                      num_classes=len(categories)).eval()
    model.load_state_dict(torch.load(model_file, map_location="cpu", weights_only=True))
    mean = torch.tensor([0.485, 0.456, 0.406])[None, :, None, None]
    std = torch.tensor([0.229, 0.224, 0.225])[None, :, None, None]

    def probability(buf, width, height):
        rgb = np.frombuffer(buf, dtype=np.uint8).reshape(height, width, 3)[:, :, ::-1].copy()
        image = torch.from_numpy(rgb).permute(2, 0, 1)[None].float() / 255.0
        # The C++ caller provides the chosen analysis dimensions. Do not
        # upscale with the default preprocessing (unnecessary on a laptop).
        image = (image - mean) / std
        with torch.inference_mode():
            scores = model(image)["out"].softmax(dim=1)[0, indices].sum(dim=0)
            if scores.shape != (height, width) or not torch.isfinite(scores).all():
                raise RuntimeError("Invalid segmentation output")
            return (scores.clamp(0, 1) * 255).round().to(torch.uint8).contiguous().numpy().tobytes()

    if args.check or args.install:
        assert len(probability(bytes(160 * 96 * 3), 160, 96)) == 160 * 96
        print("LR-ASPP MobileNetV3 CPU: checkpoint and inference OK")
        return

    wire.write(b"SG01")
    wire.flush()
    while True:
        header = read_exact(sys.stdin.buffer, 8, allow_eof=True)
        if header is None:
            return
        width, height = struct.unpack("<II", header)
        if not (8 <= width <= 768 and 8 <= height <= 768):
            raise ValueError("Invalid segmentation dimensions")
        data = read_exact(sys.stdin.buffer, width * height * 3)
        try:
            result = probability(data, width, height)
            wire.write(struct.pack("<II", 0, len(result)))
            wire.write(result)
            wire.flush()
        except Exception as error:
            message = str(error).encode("utf-8", "replace")[:65536]
            wire.write(struct.pack("<II", 1, len(message)))
            wire.write(message)
            wire.flush()
            raise


if __name__ == "__main__":
    main()
