#pragma once

#include <algorithm>
#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>

struct BatchFrameRange
{
    std::size_t first = 0;
    std::size_t last = 0; // inclusive, matching frame_XXXXXXXX.png

    std::size_t count() const
    {
        return last - first + 1;
    }
};

inline void validate_batch_frame_range(const BatchFrameRange& range)
{
    if (range.first > range.last || range.last > 99999999)
    {
        throw std::invalid_argument("Expected 0 <= first_frame <= last_frame <= 99999999.");
    }
}

inline BatchFrameRange resolve_batch_frame_range(
    std::size_t frame_count, std::size_t legacy_max_frames,
    const std::optional<BatchFrameRange>& requested)
{
    if (frame_count == 0)
    {
        throw std::invalid_argument("No source frames to generate.");
    }

    if (requested)
    {
        validate_batch_frame_range(*requested);
        if (requested->last >= frame_count)
        {
            throw std::invalid_argument("Last frame is outside the source project (last available: " +
                                        std::to_string(frame_count - 1) + ").");
        }
        return *requested;
    }

    const auto limit = legacy_max_frames == 0 ? frame_count : std::min(legacy_max_frames, frame_count);
    return {0, limit - 1};
}

inline std::optional<BatchFrameRange> intersect_batch_frame_ranges(
    const BatchFrameRange& a, const BatchFrameRange& b)
{
    const auto first = std::max(a.first, b.first);
    const auto last = std::min(a.last, b.last);
    if (first > last)
    {
        return std::nullopt;
    }
    return BatchFrameRange{first, last};
}
