#include "SamplingSettings.hpp"
#include "PipelineManager.hpp"

#include <cassert>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

namespace fs = std::filesystem;

template<typename Func>
static void rejects(Func func)
{
    bool rejected = false;
    try
    {
        func();
    }
    catch (const std::invalid_argument&)
    {
        rejected = true;
    }
    assert(rejected);
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    unsetenv(SamplingSettings::ENV_NAME);
    assert(SamplingSettings::from_environment() == 16);
    setenv(SamplingSettings::ENV_NAME, "8", 1);
    assert(SamplingSettings::from_environment() == 8);
    for (const auto* invalid : {"0", "-1", "101", "8.5", "8x", "", "9999999999999999"})
    {
        setenv(SamplingSettings::ENV_NAME, invalid, 1);
        rejects([] { SamplingSettings::from_environment(); });
    }

    // The server's own environment must not override explicitly queued values.
    setenv(SamplingSettings::ENV_NAME, "99", 1);
    const auto root = fs::absolute(argv[1]);
    fs::create_directories(root / "input_image" / "input");
    fs::create_directories(root / "output_image" / "baseline");
    const auto worker = root / "worker.sh";
    {
        std::ofstream out(worker);
        out << "#!/bin/bash\nset -eu\nprintf 'Sampling steps: %s\\n' \"$SD_SAMPLING_STEPS\"\n";
    }
    fs::permissions(worker, fs::perms::owner_all);

    PipelineManager manager(worker, root);
    JobRequest batch;
    batch.stage = "batch";
    batch.project = "input";
    batch.output = "output";
    batch.batch_range = BatchFrameRange{0, 1};

    batch.sampling_steps = 0;
    rejects([&] { manager.submit(batch); });
    batch.sampling_steps = 101;
    rejects([&] { manager.submit(batch); });

    batch.sampling_steps = 8;
    const auto batch_id = manager.submit(batch);
    JobRequest adaptive;
    adaptive.stage = "adaptive";
    adaptive.project = "input";
    adaptive.output = "adaptive_output";
    adaptive.motion_mode = "raft";
    adaptive.max_flux_calls = 8;
    adaptive.sampling_steps = 12;
    const auto adaptive_id = manager.submit(adaptive);
    JobRequest legacy;
    legacy.stage = "batch";
    legacy.project = "input";
    legacy.output = "default";
    const auto legacy_id = manager.submit(legacy);

    for (const auto [id, expected] : {std::pair{batch_id, 8},
        std::pair{adaptive_id, 12}, std::pair{legacy_id, 16}})
    {
        bool complete = false;
        for (int i = 0; i < 100; ++i)
        {
            const auto state = manager.get(id).value();
            assert(state.state != "failed");
            if (state.state == "completed")
            {
                assert(state.log.find("Sampling steps: " + std::to_string(expected) + "\n") != std::string::npos);
                complete = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        assert(complete);
    }

    assert(SamplingSettings::from_environment() == 99);
    std::cout << "PASS: strict validation, 16 defaults, isolated worker settings (8/12/16), unchanged parent environment\n";
}
