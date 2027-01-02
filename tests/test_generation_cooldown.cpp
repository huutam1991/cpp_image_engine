#include "PipelineManager.hpp"
#include "GenerationWorkSettings.hpp"

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using GenerationWorkSettings::CooldownSettings;

template<class F>
static void rejects(F function)
{
    bool rejected = false;
    try
    {
        function();
    }
    catch (const std::invalid_argument&)
    {
        rejected = true;
    }
    assert(rejected);
}

static JobSnapshot until(PipelineManager& manager, std::uint64_t id, auto predicate)
{
    for (int i = 0; i < 200; ++i)
    {
        auto job = manager.get(id).value();
        assert(job.state != "failed");
        if (predicate(job))
        {
            return job;
        }
        std::this_thread::sleep_for(25ms);
    }
    throw std::runtime_error("Timed out waiting for job");
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    unsetenv(GenerationWorkSettings::FIRST_ENV);
    unsetenv(GenerationWorkSettings::LAST_ENV);
    unsetenv(GenerationWorkSettings::COOLDOWN_FRAMES_ENV);
    unsetenv(GenerationWorkSettings::COOLDOWN_SECONDS_ENV);
    assert(!GenerationWorkSettings::range_from_environment());
    assert(!CooldownSettings::from_environment().due(100, true));
    setenv(GenerationWorkSettings::FIRST_ENV, "5", 1);
    rejects([] { GenerationWorkSettings::range_from_environment(); });
    setenv(GenerationWorkSettings::LAST_ENV, "9", 1);
    const auto range = GenerationWorkSettings::range_from_environment();
    assert(range->first == 5 && range->last == 9 && range->count() == 5);
    assert(GenerationWorkSettings::contains(range, 9));
    assert(!GenerationWorkSettings::contains(range, 10));
    rejects([] { CooldownSettings{2, 0}.validate(); });
    rejects([] { CooldownSettings{1000001, 5}.validate(); });
    setenv(GenerationWorkSettings::COOLDOWN_FRAMES_ENV, "2", 1);
    setenv(GenerationWorkSettings::COOLDOWN_SECONDS_ENV, "1", 1);
    auto settings = CooldownSettings::from_environment();
    int released = 0;
    auto start = std::chrono::steady_clock::now();
    settings.after_frame(1, true, [&] { ++released; });
    settings.after_frame(2, true, [&] { ++released; });
    settings.after_frame(4, false, [&] { ++released; });
    assert(released == 1);
    assert(std::chrono::steady_clock::now() - start >= 1s);

    const auto root = fs::absolute(argv[1]);
    fs::create_directories(root / "input_image" / "input");
    const auto worker = root / "worker.sh";
    {
        std::ofstream out(worker);
        out << R"SH(#!/bin/bash
set -eu
printf 'settings=%s,%s,%s,%s,%s\n' "${SD_FIRST_FRAME:-none}" "${SD_LAST_FRAME:-none}" "$SD_SAMPLING_STEPS" "$SD_COOLDOWN_EVERY_FRAMES" "$SD_COOLDOWN_SECONDS"
if [[ "$SD_COOLDOWN_EVERY_FRAMES" != 0 ]]; then
    echo 'Propagated 1/5 frames'
    echo "Cooldown deadline: $(( $(date +%s%3N) + SD_COOLDOWN_SECONDS*1000 )) ms"
    sleep "$SD_COOLDOWN_SECONDS"
    echo 'Cooldown deadline: 0 ms'
    echo 'Propagated 5/5 frames'
fi
)SH";
    }
    fs::permissions(worker, fs::perms::owner_all);
    PipelineManager manager(worker, root);
    JobRequest adaptive;
    adaptive.stage = "adaptive";
    adaptive.project = "input";
    adaptive.output = "adaptive_output";
    adaptive.motion_mode = "raft";
    adaptive.batch_range = BatchFrameRange{5, 9};
    adaptive.sampling_steps = 8;
    adaptive.cooldown = {1, 2};
    const auto id = manager.submit(adaptive);
    JobRequest batch;
    batch.stage = "batch";
    batch.project = "input";
    batch.output = "batch_output";
    const auto next = manager.submit(batch);
    const auto paused = until(manager, id, [](const auto& job) { return job.cooldown_deadline_ms > 0; });
    assert(paused.state == "running");
    assert(paused.cooldown_duration_seconds == 2);
    assert(paused.log.find("settings=5,9,8,1,2") != std::string::npos);
    assert(manager.get(next)->state == "queued");
    assert(manager.get(next)->cooldown_duration_seconds == 0);
    assert(until(manager, id, [](const auto& job) { return job.state == "completed"; }).cooldown_deadline_ms == 0);
    assert(until(manager, next, [](const auto& job) { return job.state == "completed"; }).log.find("settings=none,none,16,0,0") != std::string::npos);
    adaptive.output = "cancelled_output";
    adaptive.cooldown.seconds = 30;
    const auto cancelled = manager.submit(adaptive);
    until(manager, cancelled, [](const auto& job) { return job.cooldown_deadline_ms > 0; });
    assert(manager.cancel(cancelled));
    assert(until(manager, cancelled, [](const auto& job) { return job.state == "cancelled"; }).cooldown_deadline_ms == 0);
    assert(CooldownSettings::from_environment().every_frames == 2);
    std::cout << "PASS: range validation, real timed cooldown, no final pause, queued settings isolation, automatic resume and cancel\n";
}
