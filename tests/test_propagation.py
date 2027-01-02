#!/usr/bin/env python3
"""Local synthetic regression (requires compiled engine and installed FFmpeg).
No AI inference or external files are needed."""
import csv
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

def project_report(target, feature):
    folder = target / f".{feature}"
    report = json.loads((folder / "report.json").read_text())
    csv_path = folder / "report.csv"
    assert report["project_report_version"] == 3
    assert "rows" not in report and "retained_rows" not in report
    assert csv_path.stat().st_size == (report["source_frames"] + 1) * report["record_bytes"]
    text_fields = {"name", "method", "status", "motion_mode", "trigger", "worker_id"}
    rows = []
    with csv_path.open(newline="") as stream:
        for record in csv.DictReader(stream):
            if not record["method"]:
                continue
            row = {key: (value if key in text_fields else json.loads(value))
                   for key, value in record.items() if key and value.strip()
                   and key != "checksum" and not key.startswith("padding")}
            rows.append(row)
    report["rows"] = rows
    report["first_frame"] = rows[0]["frame"] if rows else None
    report["last_frame"] = rows[-1]["frame"] if rows else None
    report["processed_frames"] = report["total_frames"] = len(rows)
    report["flux_calls"] = sum(r["method"] in ("new_keyframe", "adaptive_keyframe") for r in rows)
    report["reused_keyframes"] = sum(r["method"] in ("reused_keyframe", "segmented_reused_anchor") for r in rows)
    report["propagated_frames"] = len(rows) - report["flux_calls"] - report["reused_keyframes"]
    return report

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
    report = project_report(output, "propagation")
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
    report = project_report(ranged, "propagation")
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
        return project_report(target, feature)

    for command, feature in ((cmd, "propagation"),
                             ([str(binary), "adaptive", str(source), str(baseline), str(output),
                               "24", "320", "320", "0.93", "0", "", "farneback"], "adaptive")):
        target = root / f"continue_{feature}"
        # Six launches into one folder, including a true source scene cut.
        for first, last in ((0, 2), (3, 5), (6, 8), (9, 11), (12, 13), (14, 15)):
            earlier = snapshot(target)
            report = run_range(command, target, first, last, feature)
            assert report["processed_frames"] == last + 1 and report["complete"]
            assert report["total_frames"] == last + 1
            assert [r["frame"] for r in report["rows"]] == list(range(last + 1))
            assert "retained_rows" not in report
            assert all(snapshot(target)[p] == digest for p, digest in earlier.items())
            assert report["consistency"]["matched_frames"] == last + 1
        assert report["reused_keyframes"] == 6
        assert report["propagated_frames"] == 10
        before_repair = snapshot(target)
        old_rows = {r["frame"]: r for r in report["rows"]}
        report = run_range(command, target, 4, 10, feature)
        assert [r["frame"] for r in report["rows"]] == list(range(16))
        assert report["processed_frames"] == 16 and "retained_rows" not in report
        assert report["reused_keyframes"] == 5 and report["propagated_frames"] == 11
        assert all(r == old_rows[r["frame"]] for r in report["rows"] if not 4 <= r["frame"] <= 10)
        assert report["consistency"]["matched_frames"] == 16
        assert decode(target / filename(4)) == decode(baseline / filename(4))
        assert snapshot(target)[str(target / filename(4))] != before_repair[str(target / filename(4))]
        assert all(snapshot(target)[p] == digest for p, digest in before_repair.items()
                   if not 4 <= int(Path(p).stem[6:]) <= 10)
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

    shared = root / "shared_result"
    shared_cmd = cmd.copy()
    shared_cmd[4] = str(shared)
    processes = []
    for first, last in ((0, 11), (12, 23)):
        env = dict(os.environ, SD_FIRST_FRAME=str(first), SD_LAST_FRAME=str(last),
                   SD_COOLDOWN_EVERY_FRAMES="3", SD_COOLDOWN_SECONDS="1")
        processes.append(subprocess.Popen(shared_cmd, env=env))
    for process in processes:
        assert process.wait(timeout=120) == 0
    report = project_report(shared, "propagation")
    assert report["complete"] and report["processed_frames"] == 24
    assert report["consistency"]["matched_frames"] == 24
    assert len({r["worker_id"] for r in report["rows"]}) == 2
    assert not list((shared / ".workers").glob("*.json"))
    print("PASS: two actual propagation workers, merged fixed CSV and one complete consistency recheck")
