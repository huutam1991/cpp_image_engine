#pragma once

#include <cstddef>
#include <limits>

namespace AdaptiveKeyframeDefaults
{
inline constexpr int ANALYSIS_EDGE = 768;
inline constexpr std::size_t MIN_GAP = 1;
inline constexpr std::size_t MAX_GAP = 4;
inline constexpr std::size_t MAX_EXPLICIT_FLUX_CALLS = 50000;
inline constexpr std::size_t UNLIMITED_FLUX_CALLS = std::numeric_limits<std::size_t>::max();

inline constexpr bool valid_flux_budget(std::size_t budget, bool adaptive_only)
{
    return adaptive_only
        ? budget == UNLIMITED_FLUX_CALLS || budget <= MAX_EXPLICIT_FLUX_CALLS
        : budget <= 50;
}

inline constexpr std::size_t effective_flux_budget(std::size_t budget, std::size_t frame_count)
{
    // A propagation run can request at most one new FLUX anchor per frame.
    return budget == UNLIMITED_FLUX_CALLS ? frame_count : budget;
}
}
