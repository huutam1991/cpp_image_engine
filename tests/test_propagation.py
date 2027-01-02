#!/usr/bin/env python3
"""Local synthetic regression (requires compiled engine and installed FFmpeg).
No AI inference or external files are needed."""
import hashlib
import json
import os
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

W, H = 320, 180
binary = Path(sys.argv[1] if len(sys.argv) > 1 else "build/image_generation_cpp").resolve()

def png(path, pixels):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))
    data = b"".join(b"\x00" + pixels[y * W * 3:(y + 1) * W * 3] for y in range(H))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" +
                     chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0)) +
                     chunk(b"IDAT", zlib.compress(data)) + chunk(b"IEND", b""))

def image(scene, shift=0, styled=False):
    out = bytearray()
    for y in range(H):
        for x in range(W):
            h = ((x // 8 + y // 8) % 2) * 45
            color = ((60+h, 85+h, 115+h) if scene == 0 else (100+h, 130+h, 65+h))
            if 80 + shift <= x < 140 + shift and 55 <= y < 120:
                c = ((x-shift)//5 + y//5) % 2 * 55
                color = (200-c, 65+c, 40+c)
            if styled:
                color = (min(255, color[0]+22), color[1], max(0, color[2]-18))
            out.extend(color)
    return bytes(out)

def filename(i):
    return f"frame_{i:08d}.png"

def decode(path):
    return subprocess.check_output(["ffmpeg", "-v", "error", "-i", str(path),
                                     "-f", "rawvideo", "-pix_fmt", "rgb24", "-"])

def snapshot(*dirs):
    return {str(p): hashlib.sha256(p.read_bytes()).hexdigest()
            for d in dirs for p in d.glob("*.png")}

with tempfile.TemporaryDirectory(prefix="propagation_test_") as directory:
    root = Path(directory)
    source, baseline, output = (root / name for name in ("source", "baseline", "result"))
    source.mkdir()
    baseline.mkdir()
    for i in range(24):
        scene = int(i >= 12)
        shift = 0 if not scene else i-12
        png(source / filename(i), image(scene, shift))
        independent_shift = 0 if i in (0,12) else (-4 if i % 2 else 4)
        png(baseline / filename(i), image(scene, independent_shift, True))
    (source / "scenes.csv").write_text(
        "scene_id,start_frame,end_frame,frame_count,cut_score\n"
        "0,0,11,12,0.000000\n1,12,23,12,1.000000\n")
    before = snapshot(source, baseline)
    cmd = [str(binary), "propagate", str(source), str(baseline), str(output),
           "24", "320", "320", "0.93", "0"]
    subprocess.run(cmd, check=True)
    report = json.loads((output / ".propagation/report.json").read_text())
    assert report["complete"] and report["flux_calls"] == 0
    assert report["reused_keyframes"] == 2 and report["propagated_frames"] == 22
    assert report["width"] == W and report["height"] == H
    assert len(list(output.glob("frame_*.png"))) == 24
    assert snapshot(source, baseline) == before
    a = decode(baseline / filename(0))
    assert all(decode(output / filename(i)) == a for i in range(12))
    assert decode(output / filename(12)) == decode(baseline / filename(12))
    assert decode(output / filename(23)) != decode(output / filename(12))
    assert all(row["anchor_frame"] == (0 if i < 12 else 12)
               for i, row in enumerate(report["rows"]))
    assert subprocess.run(cmd).returncode != 0, "Must reject existing output"
    print("PASS: duplicate-frame lock, source motion, scene cuts, zero FLUX, resolution, immutable baseline")

    # A range starts at its original index, with a new anchor at the first
    # selected frame, and must still reset at later true scene cuts.
    ranged = root / "range_result"
    ranged_cmd = cmd.copy()
    ranged_cmd[4] = str(ranged)
    env = dict(os.environ, SD_FIRST_FRAME="5", SD_LAST_FRAME="14",
               SD_COOLDOWN_EVERY_FRAMES="3", SD_COOLDOWN_SECONDS="1")
    run = subprocess.run(ranged_cmd, env=env, capture_output=True, text=True, check=True)
    report = json.loads((ranged / ".propagation/report.json").read_text())
    assert report["complete"] and report["flux_calls"] == 0
    assert report["first_frame"] == 5 and report["last_frame"] == 14
    assert report["processed_frames"] == 10 and report["reused_keyframes"] == 2
    assert sorted(p.name for p in ranged.glob("frame_*.png")) == [filename(i) for i in range(5, 15)]
    assert [r["anchor_frame"] for r in report["rows"]] == [5] * 7 + [12] * 3
    assert run.stdout.count("Cooldown complete; resuming.") == 3
    assert snapshot(source, baseline) == before
    print("PASS: nonzero inclusive range, original scene IDs and three timed breaks")

    # Continue a partially generated output, then overlap part of the earlier
    # ranges. Only the selected files and report rows may change.
    def run_range(command, target, first, last, feature):
        args = command.copy()
        args[4] = str(target)
        env = dict(os.environ, SD_FIRST_FRAME=str(first), SD_LAST_FRAME=str(last),
                   SD_COOLDOWN_EVERY_FRAMES="0", SD_COOLDOWN_SECONDS="0")
        subprocess.run(args, env=env, check=True)
        return json.loads((target / f".{feature}/report.json").read_text())

    for command, feature in ((cmd, "propagation"),
                             ([str(binary), "adaptive", str(source), str(baseline), str(output),
                               "24", "320", "320", "0.93", "0", "", "farneback"], "adaptive")):
        target = root / f"continue_{feature}"
        run_range(command, target, 0, 5, feature)
        earlier = snapshot(target)
        report = run_range(command, target, 6, 15, feature)
        assert report["processed_frames"] == 10 and report["complete"]
        assert [r["frame"] for r in report["retained_rows"]] == list(range(6))
        assert all(snapshot(target)[p] == digest for p, digest in earlier.items())
        assert report["consistency"]["matched_frames"] == 16
        before_repair = snapshot(target)
        report = run_range(command, target, 3, 8, feature)
        assert [r["frame"] for r in report["rows"]] == list(range(3, 9))
        assert [r["frame"] for r in report["retained_rows"]] == [0,1,2,9,10,11,12,13,14,15]
        assert report["consistency"]["matched_frames"] == 16
        assert decode(target / filename(3)) == decode(baseline / filename(3))
        assert snapshot(target)[str(target / filename(3))] != before_repair[str(target / filename(3))]
        assert all(snapshot(target)[p] == digest for p, digest in before_repair.items()
                   if not 3 <= int(Path(p).stem[6:]) <= 8)
        assert sorted(p.name for p in target.glob("frame_*.png")) == [filename(i) for i in range(16)]
        assert snapshot(source, baseline) == before
        wrong_size = command.copy()
        wrong_size[6] = "640"
        before_rejected = snapshot(target)
        wrong_size[4] = str(target)
        env = dict(os.environ, SD_FIRST_FRAME="16", SD_LAST_FRAME="17")
        assert subprocess.run(wrong_size, env=env).returncode != 0
        assert snapshot(target) == before_rejected
        print(f"PASS: {feature} append, overlapping overwrite, preserved hashes, merged report, complete recheck and resolution guard")
