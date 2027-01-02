#include "AdaptiveKeyframeDefaults.hpp"
#include "AdaptiveKeyframePolicy.hpp"
#include "PipelineManager.hpp"

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

namespace fs = std::filesystem;
namespace Defaults = AdaptiveKeyframeDefaults;

int main(int argc, char** argv)
{
    assert(argc == 2);
    assert(Defaults::valid_flux_budget(Defaults::UNLIMITED_FLUX_CALLS, true));
    assert(!Defaults::valid_flux_budget(Defaults::UNLIMITED_FLUX_CALLS, false));
    assert(Defaults::valid_flux_budget(72, true));
    assert(!Defaults::valid_flux_budget(72, false));
    assert(!Defaults::valid_flux_budget(50001, true));
    assert(Defaults::effective_flux_budget(Defaults::UNLIMITED_FLUX_CALLS, 72) == 72);
    assert(Defaults::effective_flux_budget(0, 72) == 0);

    AdaptiveKeyframeSettings settings;
    settings.min_gap = Defaults::MIN_GAP;
    settings.max_gap = Defaults::MAX_GAP;
    AdaptiveKeyframeMetrics metrics;
    assert(!AdaptiveKeyframePolicy::decide(settings, metrics, 3, 0.93, 51, 72, 1).generate);
    assert(AdaptiveKeyframePolicy::decide(settings, metrics, 4, 0.93, 51, 72, 1).generate);
    assert(AdaptiveKeyframePolicy::decide(settings, metrics, 4, 0.93, 51, 50, 1).budget_limited);
    metrics.unchanged = true;
    assert(!AdaptiveKeyframePolicy::decide(settings, metrics, 4, 0.93, 51, 72, 1).generate);

    const auto root = fs::absolute(argv[1]);
    fs::create_directories(root / "input_image" / "input");
    const auto worker = root / "worker.sh";
    {
        std::ofstream out(worker);
        out << "#!/bin/bash\nset -eu\nprintf '%s/%s/%s/%s/%s\\n' \"$1\" \"$7\" \"$9\" \"${12}\" \"${13}\"\n";
    }
    fs::permissions(worker, fs::perms::owner_all);
    PipelineManager manager(worker, root);

    JobRequest adaptive;
    adaptive.stage = "adaptive";
    adaptive.project = "input";
    adaptive.output = "unlimited";
    adaptive.analysis_edge = Defaults::ANALYSIS_EDGE;
    adaptive.min_anchor_gap = Defaults::MIN_GAP;
    adaptive.max_anchor_gap = Defaults::MAX_GAP;
    adaptive.max_flux_calls = Defaults::UNLIMITED_FLUX_CALLS;
    adaptive.motion_mode = "raft";
    const auto unlimited_id = manager.submit(adaptive);

    adaptive.output = "limited";
    adaptive.max_flux_calls = 72;
    const auto limited_id = manager.submit(adaptive);

    adaptive.stage = "segmentation";
    adaptive.output = "segmentation";
    bool rejected = false;
    try
    {
        manager.submit(adaptive);
    }
    catch (const std::invalid_argument&)
    {
        rejected = true;
    }
    assert(rejected);

    for (const auto [id, expected] : {std::pair{unlimited_id, "adaptive/768/unlimited/1/4"},
        std::pair{limited_id, "adaptive/768/72/1/4"}})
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
    std::cout << "PASS: unlimited and finite budgets, adaptive gap policy, isolated command arguments\n";
}
