#pragma once

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <utility>

struct VideoTimeRange
{
    std::uint64_t start_ms;
    std::uint64_t end_ms;
};

inline constexpr std::size_t MAX_VIDEO_RANGES = 128;
inline constexpr std::uint64_t MAX_VIDEO_TIME_MS = 604800000; // one week

// Half-open time intervals, in chronological order. Merge overlap and adjacency
// so a frame is never extracted twice and only real skipped gaps become cuts.
inline std::vector<VideoTimeRange> normalize_video_ranges(std::vector<VideoTimeRange> ranges)
{
    if (ranges.size() > MAX_VIDEO_RANGES)
    {
        throw std::invalid_argument("Select at most 128 video intervals.");
    }
    for (const auto& range : ranges)
    {
        if (range.start_ms >= range.end_ms || range.end_ms > MAX_VIDEO_TIME_MS)
        {
            throw std::invalid_argument("Expected 0 <= start_ms < end_ms <= 604800000.");
        }
    }
    std::sort(ranges.begin(), ranges.end(), [](const auto& a, const auto& b)
    {
        return a.start_ms < b.start_ms;
    });
    std::vector<VideoTimeRange> result;
    for (const auto& range : ranges)
    {
        if (!result.empty() && range.start_ms <= result.back().end_ms)
        {
            result.back().end_ms = std::max(result.back().end_ms, range.end_ms);
        }
        else
        {
            result.push_back(range);
        }
    }
    return result;
}

inline std::string encode_video_ranges(const std::vector<VideoTimeRange>& ranges)
{
    std::string value;
    for (const auto& range : normalize_video_ranges(ranges))
    {
        if (!value.empty())
        {
            value += ',';
        }
        value += std::to_string(range.start_ms) + ':' + std::to_string(range.end_ms);
    }
    return value;
}

inline std::vector<VideoTimeRange> parse_video_ranges(std::string_view value)
{
    const auto number = [](std::string_view token)
    {
        std::uint64_t result = 0;
        const auto parsed = std::from_chars(token.data(), token.data() + token.size(), result);
        if (parsed.ec != std::errc{} || parsed.ptr != token.data() + token.size())
        {
            throw std::invalid_argument("Expected video intervals START_MS:END_MS.");
        }
        return result;
    };

    std::vector<VideoTimeRange> ranges;
    if (value.empty())
    {
        throw std::invalid_argument("Empty video interval list.");
    }
    for (;;)
    {
        const auto comma = value.find(',');
        const auto interval = value.substr(0, comma);
        const auto colon = interval.find(':');
        if (colon == std::string_view::npos || ranges.size() >= MAX_VIDEO_RANGES)
        {
            throw std::invalid_argument("Expected up to 128 video intervals START_MS:END_MS.");
        }
        ranges.push_back({number(interval.substr(0, colon)), number(interval.substr(colon + 1))});
        if (comma == std::string_view::npos)
        {
            break;
        }
        value.remove_prefix(comma + 1);
    }
    return normalize_video_ranges(std::move(ranges));
}
