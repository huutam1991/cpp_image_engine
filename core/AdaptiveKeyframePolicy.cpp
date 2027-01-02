#include "AdaptiveKeyframePolicy.hpp"

#include <cmath>
#include <stdexcept>

void AdaptiveKeyframePolicy::validate(const AdaptiveKeyframeSettings& s)
{
    if (s.min_gap < 1 || s.max_gap < s.min_gap || s.max_gap > 240 ||
        !std::isfinite(s.local_risk_threshold) || s.local_risk_threshold < 0.01 ||
        s.local_risk_threshold > 1.0 || !std::isfinite(s.motion_threshold_px) ||
        s.motion_threshold_px < 0.5 || s.motion_threshold_px > 100.0)
    {
        throw std::invalid_argument("Invalid adaptive anchor settings.");
    }
}

AdaptiveKeyframeDecision AdaptiveKeyframePolicy::decide(const AdaptiveKeyframeSettings& s,
    const AdaptiveKeyframeMetrics& m, std::size_t age, double min_coverage,
    std::size_t calls, std::size_t budget, std::size_t reserved)
{
    AdaptiveKeyframeDecision result;
    // Exact repeated source frames add no new information. Do not redraw them.
    if (m.unchanged)
    {
        return result;
    }
    if (m.local_risk >= s.local_risk_threshold)
    {
        result.reason = "local_warp_risk";
    }
    else if (m.local_motion >= s.local_risk_threshold)
    {
        result.reason = "local_displacement";
    }
    else if (m.anchor_coverage < min_coverage)
    {
        result.reason = "low_anchor_coverage";
    }
    else if (age >= s.max_gap)
    {
        result.reason = "max_anchor_gap";
    }
    else
    {
        return result;
    }
    result.requested = true;
    if (age < s.min_gap)
    {
        return result;
    }
    // Never spend the budget reserved for mandatory future scene starts.
    if (calls >= budget || reserved >= budget - calls)
    {
        result.budget_limited = true;
        return result;
    }
    result.generate = true;
    return result;
}
