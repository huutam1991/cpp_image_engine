#!/usr/bin/env python3
"""CLI smoke test — Python stdlib only, uses the built native C++ engine."""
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
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xffffffff)
    raw = b"".join(b"\0" + bytes(pixels[y * width * 3:(y + 1) * width * 3]) for y in range(height))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
                     chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))

def main():
    executable = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "build/image_generation_cpp").resolve()
    width, height = 320, 192
    random.seed(42)
    # Large random patches give Farneback repeatable texture and known translation.
    coarse = [[random.randrange(25, 230) for _ in range(width // 4)] for _ in range(height // 4)]

    def image(shift, flat=False):
        result = bytearray()
        for y in range(height):
            for x in range(width):
                v = 120 if flat else coarse[y // 4][((x - shift) % width) // 4]
                result.extend((v, v, v))
        return result

    with tempfile.TemporaryDirectory(prefix="image-engine-consistency-") as root:
        root = pathlib.Path(root)
        original = root / "original"
        generated = root / "generated"
        original.mkdir()
        generated.mkdir()

        # Scene 0: exact movement, then an artificial additional shift.
        # Scene 1: static flat frames, then missing output.
        for frame, shift in enumerate([0, 3, 6, 0, 0, 0]):
            png(original / f"frame_{frame:08d}.png", width, height, image(shift, frame >= 3))
        for frame, shift in enumerate([0, 3, 16, 0, 0]):
            png(generated / f"frame_{frame:08d}.png", width, height, image(shift, frame >= 3))
        (original / "scenes.csv").write_text(
            "scene_id,start_frame,end_frame,frame_count,cut_score\n0,0,2,3,0.0\n1,3,5,3,0.6\n"
        )
        subprocess.run([str(executable), "consistency", str(original), str(generated), "0", "320", "80", "1"], check=True)
        folder = generated / ".consistency" / original.name
        report = json.loads((folder / "report.json").read_text())
        assert report["complete"] and report["total_pairs"] == 3
        assert report["skipped_scene_cuts"] == 1 and report["missing_pairs"] == 1
        first, second, third = report["rows"]
        assert first["status"] == "pass" and first["score"] >= 95, first
        assert second["status"] == "review" and second["score"] < first["score"], second
        assert third["status"] == "uncertain" and third["score"] is None, third
        for row in report["rows"]:
            assert (folder / report["run_id"] / row["name"]).is_file(), row
        print("PASS: matching motion, artificial drift, uncertain flat texture, scene cut, missing output, and diagnostic files")

if __name__ == "__main__":
    main()
