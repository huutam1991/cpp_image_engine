#!/usr/bin/env python3
"""CPU pose estimation; only --install may download weights."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import struct
import sys
import tempfile


def exact(stream, size, eof=False):
    data = bytearray()
    while len(data) < size:
        block = stream.read(size - len(data))
        if not block:
            if eof and not data:
                return None
            raise EOFError("Truncated pose request")
        data.extend(block)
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
    from torchvision.models.detection import (
        keypointrcnn_resnet50_fpn, KeypointRCNN_ResNet50_FPN_Weights,
    )
    torch.set_num_threads(min(4, os.cpu_count() or 1))
    weights = KeypointRCNN_ResNet50_FPN_Weights.COCO_V1
    path = Path(args.cache) / "hub" / "checkpoints" / weights.url.rsplit("/", 1)[-1]
    match = re.search(r"-([0-9a-f]{8,64})\.pth$", path.name)
    if not match:
        raise RuntimeError("Unexpected pose checkpoint name")
    prefix = match.group(1)

    def valid():
        if not path.is_file():
            return False
        digest = hashlib.sha256()
        with path.open("rb") as f:
            for block in iter(lambda: f.read(1024 * 1024), b""):
                digest.update(block)
        return digest.hexdigest().startswith(prefix)

    if not valid():
        if not args.install:
            raise RuntimeError("Pose checkpoint missing or invalid. Run bash install_library.sh.")
        path.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=path.parent, suffix=".download", delete=False) as f:
            temp = Path(f.name)
        try:
            torch.hub.download_url_to_file(weights.url, str(temp), hash_prefix=prefix, progress=True)
            os.replace(temp, path)
        finally:
            temp.unlink(missing_ok=True)
    model = keypointrcnn_resnet50_fpn(weights=None, weights_backbone=None, num_classes=2,
                                     num_keypoints=17, min_size=480, max_size=896,
                                     box_score_thresh=0.45, box_detections_per_img=32).eval()
    model.load_state_dict(torch.load(path, map_location="cpu", weights_only=True))

    def infer(data, width, height):
        rgb = np.frombuffer(data, dtype=np.uint8).reshape(height, width, 3)[:, :, ::-1].copy()
        image = torch.from_numpy(rgb).permute(2, 0, 1).float() / 255.0
        with torch.inference_mode():
            pred = model([image])[0]
            boxes, scores = pred["boxes"], pred["scores"]
            points = pred["keypoints"][:, :, :2]
            # Torchvision keypoints_scores are raw heatmap scores, not probabilities.
            joint_scores = pred["keypoints_scores"].unsqueeze(-1)
            rows = torch.cat((boxes, scores[:, None],
                              torch.cat((points, joint_scores), dim=-1).flatten(1)), dim=1)
            if rows.shape[1] != 56 or not torch.isfinite(rows).all():
                raise RuntimeError("Invalid pose output")
            return rows.contiguous().numpy().astype("<f4", copy=False).tobytes()

    if args.check or args.install:
        infer(bytes(160 * 96 * 3), 160, 96)
        print("Keypoint R-CNN CPU: checkpoint and inference OK")
        return

    wire.write(b"KP01")
    wire.flush()
    while True:
        header = exact(sys.stdin.buffer, 8, eof=True)
        if header is None:
            return
        width, height = struct.unpack("<II", header)
        if not (8 <= width <= 768 and 8 <= height <= 768):
            raise ValueError("Invalid pose dimensions")
        data = exact(sys.stdin.buffer, width * height * 3)
        try:
            result = infer(data, width, height)
            wire.write(struct.pack("<II", 0, len(result)) + result)
            wire.flush()
        except Exception as exc:
            message = str(exc).encode("utf-8", "replace")[:65536]
            wire.write(struct.pack("<II", 1, len(message)) + message)
            wire.flush()
            raise


if __name__ == "__main__":
    main()
