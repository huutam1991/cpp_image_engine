#include "AdaptiveKeyframePolicy.hpp"

#include <cassert>
#include <iostream>
#include <stdexcept>

int main()
{
    AdaptiveKeyframeSettings settings;
    AdaptiveKeyframePolicy::validate(settings);
    AdaptiveKeyframeMetrics metrics;
    const auto decide = [&](std::size_t age, std::size_t spent = 1,
                            std::size_t reserved = 0)
    {
        return AdaptiveKeyframePolicy::decide(settings, metrics, age, 0.93, spent, 8, reserved);
    };

    assert(!decide(2).requested);
    assert(!decide(7).requested);
    assert(decide(8).generate && decide(8).reason == "max_anchor_gap");

    metrics.unchanged = true;
    assert(!decide(12).requested);
    metrics.unchanged = false;

    // A small face or hand can trigger even if the full frame looks reliable.
    metrics.risk_fraction = 0.005;
    metrics.local_risk = 0.30;
    assert(decide(1).requested && !decide(1).generate);
    assert(decide(3).generate && decide(3).reason == "local_warp_risk");

    metrics.local_risk = 0.0;
    metrics.local_motion = 0.25;
    assert(decide(4).generate && decide(4).reason == "local_displacement");

    metrics.local_motion = 0.0;
    metrics.anchor_coverage = 0.8;
    assert(decide(3).generate && decide(3).reason == "low_anchor_coverage");

    assert(!decide(5, 6, 2).generate && decide(5, 6, 2).budget_limited);
    assert(decide(5, 5, 2).generate);
    assert(!decide(5, 8, 0).generate && decide(5, 8, 0).budget_limited);

    // Simulate a full scene with persistent motion; every remaining new scene
    // must retain its reserved FLUX budget.
    std::size_t calls = 1;
    std::size_t anchor = 0;
    for (std::size_t frame = 1; frame < 24; ++frame)
    {
        const auto d = decide(frame - anchor, calls, 2);
        if (d.generate)
        {
            ++calls;
            anchor = frame;
        }
    }
    assert(calls == 6);
    assert(calls + 2 == 8);

    settings.min_gap = 9;
    bool rejected = false;
    try
    {
        AdaptiveKeyframePolicy::validate(settings);
    }
    catch (const std::invalid_argument&)
    {
        rejected = true;
    }
    assert(rejected);
    std::cout << "PASS: local risk, displacement, gaps, duplicates, global coverage, scene budget, invalid settings\n";
}
