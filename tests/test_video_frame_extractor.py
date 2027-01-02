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
            return VideoFrameExtractor::extract(argv[2], argv[3], std::stod(argv[4]));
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
        variable = fixture("variable", "30", 30, variable=True)
        count = int(run("ffprobe", "-v", "error", "-select_streams", "V:0", "-count_frames",
                        "-show_entries", "stream=nb_read_frames", "-of", "csv=p=0", str(variable)))
        assert count == 30
        detected = probe(variable)
        extract(variable, "native_vfr", 0, count, tuple(detected[1:]))
        assert run(str(driver), "metadata", str(root)) == ""
        print("PASS: exact source FPS, native CFR/VFR counts, fractional/custom FPS, metadata, invalid rates, overwrite protection")


if __name__ == "__main__":
    main()
