#include "PropagationOutputPolicy.hpp"
#include "BatchOutputPolicy.hpp"
#include "PipelineManager.hpp"

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <thread>

namespace fs = std::filesystem;
namespace Policy = PropagationOutputPolicy;
using namespace std::chrono_literals;

template<class F>
static void rejects(F function)
{
    bool rejected = false;
    try
    {
        function();
    }
    catch (const std::exception&)
    {
        rejected = true;
    }
    assert(rejected);
}

static void png_header(const fs::path& path, std::uint32_t width, std::uint32_t height, char marker)
{
    const unsigned char signature[] = {137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82};
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(signature), sizeof(signature));
    for (const auto value : {width, height})
    {
        for (int shift = 24; shift >= 0; shift -= 8)
        {
            out.put(static_cast<char>((value >> shift) & 255));
        }
    }
    out.put(marker);
    assert(out.good());
}

static std::string bytes(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    const auto root = fs::absolute(argv[1]);
    const auto source = root / "input_image" / "source";
    const auto donor = root / "output_image" / "donor";
    const auto output = root / "output_image" / "existing";
    fs::create_directories(source);
    fs::create_directories(donor);
    fs::create_directories(output);
    Policy::validate_target(source, donor, output, false);
    const auto first = output / "frame_00000000.png";
    const auto middle = output / "frame_00000001.png";
    const auto last = output / "frame_00000002.png";
    png_header(first, 1920, 1088, 'a');
    png_header(middle, 1920, 1088, 'b');
    const auto original = bytes(first);
    const auto old_middle = bytes(middle);
    rejects([&] { Policy::validate_target(source, donor, output, false); });
    Policy::validate_target(source, donor, output, true);
    rejects([&] { Policy::validate_target(source, donor, donor, true); });
    rejects([&] { Policy::validate_target(source, donor, source / "new", true); });
    rejects([&] { Policy::validate_target(source, donor, root / "input_image", true); });
    assert((Policy::inspect_frames(output, 3).value() == Policy::Dimensions{1920, 1088}));
    rejects([&] { Policy::inspect_frames(output, 1); });
    png_header(last, 1024, 576, 'c');
    rejects([&] { Policy::inspect_frames(output, 3); });
    fs::remove(last);
    fs::create_symlink(first, last);
    rejects([&] { Policy::inspect_frames(output, 3); });
    fs::remove(last);
    BatchOutputPolicy::replace_frame(last, [&](const auto& temp) { png_header(temp, 1920, 1088, 'c'); });
    const auto original_last = bytes(last);
    rejects([&] { BatchOutputPolicy::replace_frame(middle, [&](const auto& temp)
    {
        png_header(temp, 1920, 1088, 'x');
        throw std::runtime_error("simulated failure");
    }); });
    assert(bytes(middle) == old_middle);
    BatchOutputPolicy::replace_frame(middle, [&](const auto& temp) { png_header(temp, 1920, 1088, 'd'); });
    assert(bytes(middle) != old_middle && bytes(first) == original && bytes(last) == original_last);

    // Exercise the real server-side queue rather than merely enabling its UI.
    const auto worker = root / "worker.sh";
    {
        std::ofstream script(worker);
        script << R"SH(#!/bin/bash
set -eu
printf '%s|%s|%s:%s\n' "$1" "$4" "$SD_FIRST_FRAME" "$SD_LAST_FRAME"
)SH";
    }
    fs::permissions(worker, fs::perms::owner_all);
    PipelineManager manager(worker, root);
    JobRequest req;
    req.project = "source";
    req.baseline = "donor";
    req.output = "existing";
    req.motion_mode = "farneback";
    for (const auto* stage : {"propagate", "adaptive", "segmentation"})
    {
        req.stage = stage;
        req.batch_range.reset();
        rejects([&] { manager.submit(req); });
        req.batch_range = BatchFrameRange{1, 2};
        const auto id = manager.submit(req);
        bool completed = false;
        for (int i = 0; i < 200; ++i)
        {
            const auto job = manager.get(id).value();
            assert(job.state != "failed");
            if (job.state == "completed")
            {
                assert(job.log.find(std::string(stage) + "|" + output.string() + "|1:2") != std::string::npos);
                completed = true;
                break;
            }
            std::this_thread::sleep_for(25ms);
        }
        assert(completed);
    }
    assert(bytes(first) == original && bytes(last) == original_last);
    std::cout << "PASS: explicit range required for existing output; safe source/donor separation, PNG size validation, atomic selected-frame replacement, all three real queue stages accept same folder\n";
}
