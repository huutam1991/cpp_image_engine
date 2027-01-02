#!/usr/bin/env python3
"""CPU-only native integration test. Uses existing PNG helpers; no FLUX."""
import json
import pathlib
import random
import subprocess
import sys
import tempfile

from test_correction import digest, png


def main():
    binary = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "build/image_generation_cpp").resolve()
    width, height = 320, 192
    random.seed(42)
    coarse = [[random.randrange(70, 180) for _ in range(width // 4)] for _ in range(height // 4)]
    clean = bytearray()
    for y in range(height):
        for x in range(width):
            value = coarse[y // 4][x // 4]
            clean.extend((value, value, value))

    damaged = bytearray(clean)
    for y in range(65, 105):
        for x in range(110, 164):
            start = (y * width + x) * 3
            damaged[start:start + 3] = bytes([250, 20, 20])

    with tempfile.TemporaryDirectory(prefix="local-region-test-") as temp:
        root = pathlib.Path(temp)
        original, baseline, donor, preview = [root / n for n in ("original", "baseline", "donor", "preview")]
        for folder in (original, baseline, donor):
            folder.mkdir()
        for i in range(4):
            name = f"frame_{i:08d}.png"
            png(original / name, width, height, clean)
            png(donor / name, width, height, clean)
            png(baseline / name, width, height, damaged if i == 2 else clean)
        (original / "scenes.csv").write_text(
            "scene_id,start_frame,end_frame,frame_count,cut_score\n0,0,3,4,0.0\n"
        )
        baseline_before, donor_before, source_before = digest(baseline), digest(donor), digest(original)

        subprocess.run([str(binary), "local_scan", str(original), str(baseline), "0", "320", "0.1"], check=True)
        scan = json.loads((baseline / ".local_regions/original/report.json").read_text())
        assert scan["complete"] and scan["total_frames"] == 4
        target = next(r for r in scan["rows"] if r["name"] == "frame_00000002.png")
        assert target["regions"], target

        command = [str(binary), "local_repair", str(original), str(baseline), str(donor), str(preview),
                   "320", "0", "", "frame_00000002.png", "100", "55", "74", "60"]
        subprocess.run(command, check=True)
        result = json.loads((preview / ".local_correction/report.json").read_text())
        assert result["complete"] and result["flux_calls"] == 0 and result["patched_frames"] == 1
        assert result["rows"][0]["after"] < result["rows"][0]["before"], result
        after = digest(preview)
        assert after.keys() == baseline_before.keys()
        assert all(after[n] == v for n, v in baseline_before.items() if n != "frame_00000002.png")
        assert digest(baseline) == baseline_before and digest(donor) == donor_before and digest(original) == source_before
        # Existing previews and out-of-bounds rectangles must be refused.
        assert subprocess.run(command).returncode != 0
        bad = command.copy()
        bad[5] = str(root / "bad")
        bad[10] = "319"
        assert subprocess.run(bad).returncode != 0
        assert not (root / "bad").exists()
        print("PASS: scan, reuse-only correction, local improvement, intact originals, invalid requests")


if __name__ == "__main__":
    main()
