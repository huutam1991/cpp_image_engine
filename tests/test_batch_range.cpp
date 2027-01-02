#include "BatchFrameRange.hpp"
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

static std::string read(const fs::path& path)
{
    std::ifstream in(path);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

static void write(const fs::path& path, const std::string& value)
{
    std::ofstream out(path);
    out << value;
    assert(out.good());
}

template<typename Func>
static void rejects(Func func)
{
    bool rejected = false;
    try
    {
        func();
    }
    catch (const std::exception&)
    {
        rejected = true;
    }
    assert(rejected);
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    const fs::path root = fs::absolute(argv[1]);
    const auto source = root / "input_image" / "source";
    const auto output = root / "output_image" / "output";
    fs::create_directories(source);

    const auto range = resolve_batch_frame_range(100, 24, BatchFrameRange{10, 20});
    assert(range.first == 10 && range.last == 20 && range.count() == 11);
    assert(resolve_batch_frame_range(100, 24, std::nullopt).count() == 24);
    assert(resolve_batch_frame_range(100, 0, std::nullopt).count() == 100);
    assert(resolve_batch_frame_range(100, 24, BatchFrameRange{0, 0}).count() == 1);
    rejects([] { resolve_batch_frame_range(100, 24, BatchFrameRange{20, 10}); });
    rejects([] { resolve_batch_frame_range(100, 24, BatchFrameRange{99, 100}); });
    assert(!intersect_batch_frame_ranges(range, {0, 9}));
    assert(!intersect_batch_frame_ranges(range, {21, 99}));
    const auto left = intersect_batch_frame_ranges(range, {8, 13});
    const auto right = intersect_batch_frame_ranges(range, {14, 29});
    assert(left->first == 10 && left->last == 13);
    assert(right->first == 14 && right->last == 20);

    const std::string original = "batch_format=1\nprompt=old\n";
    const std::string changed = "batch_format=1\nprompt=new\n";
    const auto config = output / ".batch_config.txt";
    assert(BatchOutputPolicy::prepare(source, output, original, range, false));
    assert(read(config) == original);
    const auto before = output / "frame_00000009.png";
    const auto target = output / "frame_00000010.png";
    const auto after = output / "frame_00000021.png";
    write(before, "before");
    write(target, "old");
    write(after, "after");
    rejects([&] { BatchOutputPolicy::prepare(source, output, changed, range, false); });
    assert(!BatchOutputPolicy::prepare(source, output, changed, range, true));
    assert(read(config) == "batch_format=mixed\n");
    BatchOutputPolicy::replace_frame(target, [&](const fs::path& temporary)
    {
        assert(read(target) == "old");
        write(temporary, "new");
    });
    assert(read(target) == "new");
    rejects([&]
    {
        BatchOutputPolicy::replace_frame(target, [&](const fs::path& temporary)
        {
            write(temporary, "incomplete");
            throw std::runtime_error("encode failed");
        });
    });
    assert(read(target) == "new");
    assert(read(before) == "before" && read(after) == "after");
    assert(BatchOutputPolicy::prepare(source, output, changed, {0, 99}, true));
    BatchOutputPolicy::record_settings(output, changed);
    assert(read(config) == changed);
    rejects([&] { BatchOutputPolicy::prepare(source, source, changed, range, true); });
    const auto unknown = root / "output_image" / "unknown";
    fs::create_directories(unknown);
    write(unknown / "frame_00000010.png", "old");
    assert(BatchOutputPolicy::prepare(source, unknown, changed, range, true));

    // The real queue must forward inclusive indices and arbitrary prompt as one
    // argument, not convert them into a prefix max-frame limit.
    const auto worker = root / "worker.sh";
    write(worker, R"SH(#!/bin/bash
set -eu
[[ "$1" == batch_range && "$4" == 10 && "$5" == 20 && "$6" == 1024 && "$7" == "new prompt" ]]
printf 'Batch: 11/100 frames\n'
printf 'Batch progress: 3/11 frames\n'
sleep 0.6
printf 'Batch progress: 11/11 frames\n'
)SH");
    fs::permissions(worker, fs::perms::owner_all);
    PipelineManager manager(worker, root);
    JobRequest job;
    job.stage = "batch";
    job.project = "source";
    job.output = "output";
    job.prompt = "new prompt";
    job.batch_range = BatchFrameRange{20, 10};
    rejects([&] { manager.submit(job); });
    job.batch_range = range;
    const auto id = manager.submit(job);
    bool progress = false;
    for (int i = 0; i < 100; ++i)
    {
        const auto snapshot = manager.get(id).value();
        if (snapshot.progress_current == 3 && snapshot.progress_total == 11)
        {
            progress = true;
        }
        if (snapshot.state == "completed")
        {
            assert(progress && snapshot.progress_current == 11 && snapshot.progress_total == 11);
            std::cout << "PASS: ranges, scene intersection, overwrite and failure safety, mixed configuration, queue and progress\n";
            return 0;
        }
        assert(snapshot.state != "failed");
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return 1;
}
