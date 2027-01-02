"""Integration test of the actual C++ extractor using small synthetic videos."""
import pathlib
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
DRIVER = r'''
#include "VideoFrameExtractor.hpp"
#include <iostream>
#include <iomanip>
#include <string>
int main(int argc, char** argv)
{
    try
    {
        const std::string operation = argv[1];
        if (operation == "extract")
        {
            return VideoFrameExtractor::extract(argv[2], argv[3], std::stod(argv[4]),
                argc > 5 ? parse_video_ranges(argv[5]) : std::vector<VideoTimeRange>{});
        }
        const auto result = operation == "probe" ? VideoFrameExtractor::probe(argv[2])
                                                 : VideoFrameExtractor::extracted_rate(argv[2]);
        if (result)
        {
            std::cout << std::setprecision(17) << result->fps << " " << result->rate << " " << result->kind;
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what();
        return 1;
    }
}
'''


def run(*args):
    return subprocess.run(args, capture_output=True, text=True, check=True).stdout.strip()


def main():
    with tempfile.TemporaryDirectory(prefix="frame extraction ") as temp:
        root = pathlib.Path(temp)
        source = root / "driver.cpp"
        source.write_text(DRIVER)
        driver = root / "extractor"
        run("g++", "-std=c++23", "-pthread", "-I" + str(ROOT / "core"), str(source),
            str(ROOT / "core/VideoFrameExtractor.cpp"), "-o", str(driver))

        def fixture(name, rate, count, variable=False):
            video = root / (name + ".mp4")
            options = ["-vf", "setpts='if(lt(N,15),N,15+2*(N-15))'", "-vsync", "vfr"] if variable else []
            run("ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc2=size=64x48:rate=" + rate,
                "-frames:v", str(count), *options, "-c:v", "mpeg4", "-q:v", "4", "-y", str(video))
            return video

        def probe(video):
            return run(str(driver), "probe", str(video)).split()

        def extract(video, name, fps, expected, rate=None):
            output = root / name
            run(str(driver), "extract", str(video), str(output), str(fps))
            frames = sorted(output.glob("frame_*.png"))
            assert len(frames) == expected, (name, len(frames), expected)
            assert frames[0].name == "frame_00000000.png"
            assert frames[-1].name == f"frame_{expected - 1:08}.png"
            if rate:
                assert run(str(driver), "metadata", str(output)).split()[1:] == list(rate)
            return output

        for rate, count in [("24000/1001", 48), ("30000/1001", 60), ("25/1", 50)]:
            video = fixture("source_" + rate.replace("/", "_"), rate, count)
            detected = probe(video)
            numerator, denominator = map(int, rate.split("/"))
            assert abs(float(detected[0]) - numerator / denominator) < 1e-10
            assert detected[1:] == [rate, "average"]
            output = extract(video, "native_" + str(count), 0, count, (rate, "average"))
            # Existing sequences must not be overwritten.
            assert subprocess.run([str(driver), "extract", str(video), str(output), "0"],
                                  capture_output=True).returncode != 0
            if count == 48:
                extract(video, "half", 12, 24, ("12", "requested"))
                extract(video, "double", 48, 96, ("48", "requested"))
                extract(video, "fractional", 29.97, 60, ("29.97", "requested"))
                assert subprocess.run([str(driver), "extract", str(video), str(root / "invalid"), "-1"],
                                      capture_output=True).returncode != 0
        # Several disjoint intervals, entered out of order with overlaps.
        # Pixel identity against full extraction proves no extra resampling.
        selected_video = fixture("selected", "10", 30)
        whole = extract(selected_video, "full_10", 0, 30)
        selected = root / "selected_10"
        run(str(driver), "extract", str(selected_video), str(selected), "0", "1200:1500,200:400,350:500")
        expected_indices = [2, 3, 4, 12, 13, 14]
        actual = sorted(selected.glob("frame_*.png"))
        assert [p.name for p in actual] == [f"frame_{i:08}.png" for i in range(len(expected_indices))]
        assert [p.read_bytes() for p in actual] == [(whole / f"frame_{i:08}.png").read_bytes() for i in expected_indices]
        assert (selected / ".frame_cuts").read_text() == "3\n"
        assert not (selected / ".selected_frame_segments.tmp").exists()
        assert run(str(driver), "metadata", str(selected)).split()[1:] == ["10/1", "average"]

        # Custom FPS uses the identical sampling grid as the full video, then
        # selects intervals rather than restarting the sampling at each cut.
        whole_20 = extract(selected_video, "full_20", 20, 60)
        selected_20 = root / "selected_20"
        run(str(driver), "extract", str(selected_video), str(selected_20), "20", "200:500,1200:1500")
        indices_20 = [*range(4, 10), *range(24, 30)]
        assert [p.read_bytes() for p in sorted(selected_20.glob("frame_*.png"))] == [
            (whole_20 / f"frame_{i:08}.png").read_bytes() for i in indices_20]
        assert (selected_20 / ".frame_cuts").read_text() == "6\n"
        for invalid in ["500:200", "100:100", "-1:10", "0:50,", "0:604800001", "0:10;20:30"]:
            assert subprocess.run([str(driver), "extract", str(selected_video), str(root / "invalid_range"),
                                   "0", invalid], capture_output=True).returncode != 0
        assert not (root / "invalid_range").exists()
        assert subprocess.run([str(driver), "extract", str(selected_video), str(root / "outside"),
                               "0", "5000:6000"], capture_output=True).returncode != 0

        variable = fixture("variable", "30", 30, variable=True)
        count = int(run("ffprobe", "-v", "error", "-select_streams", "V:0", "-count_frames",
                        "-show_entries", "stream=nb_read_frames", "-of", "csv=p=0", str(variable)))
        assert count == 30
        detected = probe(variable)
        full_vfr = extract(variable, "native_vfr", 0, count, tuple(detected[1:]))
        timestamps = [float(line) for line in run("ffprobe", "-v", "error", "-select_streams", "V:0",
                     "-show_entries", "frame=best_effort_timestamp_time", "-of", "csv=p=0", str(variable)).splitlines()]
        selected_vfr = root / "selected_vfr"
        run(str(driver), "extract", str(variable), str(selected_vfr), "0", "100:300,700:1000")
        expected = [i for i, t in enumerate(timestamps) if 0.1 <= t - timestamps[0] < 0.3 or 0.7 <= t - timestamps[0] < 1.0]
        assert [p.read_bytes() for p in sorted(selected_vfr.glob("frame_*.png"))] == [
            (full_vfr / f"frame_{i:08}.png").read_bytes() for i in expected]
        assert (selected_vfr / ".frame_cuts").read_text() == str(sum(0.1 <= t - timestamps[0] < 0.3 for t in timestamps)) + "\n"
        # Regression: VP9/MP4 with a millisecond timebase, matching the
        # reported 30-fps extraction failure on FFmpeg 4.2. Metadata-free
        # frames must not rely on the metadata=add filter.
        vp9 = root / "vp9.mp4"
        run("ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc2=size=32x32:rate=30",
            "-frames:v", "5431", "-c:v", "libvpx-vp9", "-deadline", "realtime",
            "-cpu-used", "8", "-video_track_timescale", "1000", "-y", str(vp9))
        single = root / "vp9_single"
        run(str(driver), "extract", str(vp9), str(single), "0", "63195:123479")
        single_frames = sorted(single.glob("frame_*.png"))
        assert [p.name for p in single_frames] == [f"frame_{i:08}.png" for i in range(1809)]
        assert (single / ".frame_cuts").read_text() == ""
        assert not (single / ".selected_frame_segments.tmp").exists()
        assert run(str(driver), "metadata", str(single)).split()[1:] == probe(vp9)[1:]

        multiple = root / "vp9_multiple"
        # First interval has no frame, and the last uses a precise
        # millisecond boundary at a large timestamp.
        run(str(driver), "extract", str(vp9), str(multiple), "0",
            "1:2,63195:123479,170033:170100")
        multi_frames = sorted(multiple.glob("frame_*.png"))
        assert [p.name for p in multi_frames] == [f"frame_{i:08}.png" for i in range(1811)]
        assert (multiple / ".frame_cuts").read_text() == "1809\n"
        assert all(a.read_bytes() == b.read_bytes() for a, b in zip(single_frames, multi_frames))
        assert not (multiple / ".selected_frame_segments.tmp").exists()
        assert run(str(driver), "metadata", str(multiple)).split()[1:] == probe(vp9)[1:]
        print("PASS: VP9 selected range produced 1809 frames; multiple intervals preserved exact cut indices")
        assert run(str(driver), "metadata", str(root)) == ""
        print("PASS: exact source FPS, native CFR/VFR counts, fractional/custom FPS, metadata, invalid rates, overwrite protection, disjoint CFR/VFR selection and cut indices")


if __name__ == "__main__":
    main()
