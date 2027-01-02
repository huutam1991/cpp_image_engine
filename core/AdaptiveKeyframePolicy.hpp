#pragma once

#include <cstddef>
#include <string>

struct AdaptiveKeyframeSettings
{
    std::size_t min_gap = 3;
    std::size_t max_gap = 8;
    double local_risk_threshold = 0.12;
    double motion_threshold_px = 6.0; // normalized to 640-pixel long edge
    bool preserve_background = true;
};

struct AdaptiveKeyframeMetrics
{
    double anchor_coverage = 1.0;
    double risk_fraction = 0.0;
    double local_risk = 0.0;
    double local_motion = 0.0; // peak local fraction moving beyond threshold
    bool unchanged = false;
};

struct AdaptiveKeyframeDecision
{
    std::string reason;
    bool requested = false;
    bool generate = false;
    bool budget_limited = false;
};

class AdaptiveKeyframePolicy
{
public:
    static void validate(const AdaptiveKeyframeSettings& settings);

    static AdaptiveKeyframeDecision decide(const AdaptiveKeyframeSettings& settings,
        const AdaptiveKeyframeMetrics& metrics, std::size_t age, double min_coverage,
        std::size_t flux_calls, std::size_t max_flux_calls, std::size_t reserved_scene_calls);
};
