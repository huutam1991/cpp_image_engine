#include "PipelineManager.hpp"

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

namespace fs = std::filesystem;

int main(int argc, char** argv)
{
    assert(argc == 2);
    const auto root = fs::absolute(argv[1]);
    fs::create_directories(root / "input_video");
    const auto worker = root / "worker.sh";
    {
        std::ofstream out(worker);
        out << R"SH(#!/bin/bash
set -eu
[[ "$1" == extract ]]
printf 'FPS=%s ranges=%s argc=%s\n' "$4" "${5:-all}" "$#"
)SH";
    }
    fs::permissions(worker, fs::perms::owner_all);

    assert(encode_video_ranges(parse_video_ranges("900:1100,100:300,300:500,150:250")) == "100:500,900:1100");
    PipelineManager manager(worker, root);
    JobRequest job;
    job.stage = "extract";
    job.video = "source.mp4";
    job.project = "selected";
    job.video_ranges = {{900, 1100}, {100, 300}, {300, 500}};
    const auto selected = manager.submit(job);
    job.project = "custom";
    job.fps = 12.5;
    const auto custom = manager.submit(job);
    job.project = "full";
    job.video_ranges.clear();
    job.fps = 0;
    const auto full = manager.submit(job);

    job.video_ranges = {{50, 10}};
    bool rejected = false;
    try
    {
        manager.submit(job);
    }
    catch (const std::invalid_argument&)
    {
        rejected = true;
    }
    assert(rejected);
    for (const auto [id, expected] : {std::pair{selected, "FPS=source ranges=100:500,900:1100 argc=5"},
        std::pair{custom, "FPS=12.5 ranges=100:500,900:1100 argc=5"},
        std::pair{full, "FPS=source ranges=all argc=4"}})
    {
        bool complete = false;
        for (int i = 0; i < 100; ++i)
        {
            const auto state = manager.get(id).value();
            assert(state.state != "failed");
            if (state.state == "completed")
            {
                assert(state.log.find(expected) != std::string::npos);
                complete = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        assert(complete);
    }
    std::cout << "PASS: normalized intervals through real C++ queue, custom/native FPS, full extraction compatibility\n";
}
