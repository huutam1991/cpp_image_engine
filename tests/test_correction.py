#!/usr/bin/env python3
"""Native C++ smoke test: artificial drift, protected originals, recheck.
Uses only Python standard library; synthetic PNGs, no GPU/FLUX calls.
"""
import hashlib
import json
import pathlib
import random
import struct
import subprocess
import sys
import tempfile
import zlib


def png(path, width, height, pixels):
    def chunk(kind, data):
        return (
            struct.pack(">I", len(data))
            + kind
            + data
            + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
        )

    raw = b"".join(
        b"\0" + pixels[y * width * 3 : (y + 1) * width * 3] for y in range(height)
    )
    path.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(raw))
        + chunk(b"IEND", b"")
    )


def digest(folder):
    return {
        p.name: hashlib.sha256(p.read_bytes()).hexdigest()
        for p in folder.glob("frame_*.png")
    }


def main():
    executable = pathlib.Path(
        sys.argv[1] if len(sys.argv) > 1 else "build/image_generation_cpp"
    ).resolve()
    width, height = 320, 192
    random.seed(42)
    # Moderate-contrast textured image: optical flow has observable features,
    # while the true repair remains within the conservative image-change guard.
    coarse = [
        [random.randrange(85, 165) for _ in range(width // 4)]
        for _ in range(height // 4)
    ]

    def image(shift):
        result = bytearray()
        for y in range(height):
            for x in range(width):
                value = coarse[y // 4][((x - shift) % width) // 4]
                result.extend((value, value, value))
        return bytes(result)

    with tempfile.TemporaryDirectory(prefix="image-engine-correction-") as temp:
        root = pathlib.Path(temp)
        source = root / "original"
        baseline = root / "baseline"
        corrected = root / "corrected"
        source.mkdir()
        baseline.mkdir()
        for i, shift in enumerate([0, 2, 4, 6]):
            png(source / f"frame_{i:08d}.png", width, height, image(shift))
        for i, shift in enumerate([0, 2, 12, 6]):
            png(baseline / f"frame_{i:08d}.png", width, height, image(shift))
        (source / "scenes.csv").write_text(
            "scene_id,start_frame,end_frame,frame_count,cut_score\n0,0,3,4,0.0\n"
        )
        initial_source = digest(source)
        initial_baseline = digest(baseline)
        subprocess.run(
            [str(executable), "consistency", str(source), str(baseline),
             "0", "320", "80", "0"],
            check=True,
        )
        baseline_report = json.loads(
            (baseline / ".consistency/original/report.json").read_text()
        )
        assert baseline_report["complete"]
        assert baseline_report["rows"][1]["status"] == "review", baseline_report["rows"][1]
        command = [
            str(executable), "correction", str(source), str(baseline),
            str(corrected), "frame_00000002.png", "1", "0"
        ]
        subprocess.run(command, check=True)
        report = json.loads((corrected / ".correction/report.json").read_text())
        after_report = json.loads(
            (corrected / ".consistency/original/report.json").read_text()
        )
        assert report["complete"] and report["phase"] == "complete"
        assert report["flux_calls"] == 0 and report["total_targets"] == 1
        assert report["processed_targets"] == 1 and report["accepted"] == 1, report
        row = report["rows"][0]
        assert row["method"].startswith("warp_"), row
        assert row["after_score"] > row["before_score"], row
        assert after_report["complete"] and after_report["total_pairs"] == 3
        assert after_report["mean_score"] > baseline_report["mean_score"]
        assert after_report["review"] <= baseline_report["review"]
        assert digest(source) == initial_source and digest(baseline) == initial_baseline
        after = digest(corrected)
        assert after.keys() == initial_baseline.keys()
        assert after["frame_00000002.png"] != initial_baseline["frame_00000002.png"]
        for name in after:
            if name != "frame_00000002.png":
                assert after[name] == initial_baseline[name]
        # Existing output may not be overwritten; repeat must fail without changes.
        assert subprocess.run(command).returncode != 0
        assert digest(corrected) == after
        print("PASS: artificial drift repair, no FLUX, preserved source/baseline,"
              " untouched non-targets, full recheck, no overwrite")


if __name__ == "__main__":
    main()
