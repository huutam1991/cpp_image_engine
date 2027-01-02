#pragma once

#include "BatchFrameRange.hpp"

#include <charconv>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string_view>
#include <thread>

namespace GenerationWorkSettings
{
inline constexpr char FIRST_ENV[] = "SD_FIRST_FRAME";
inline constexpr char LAST_ENV[] = "SD_LAST_FRAME";
inline constexpr char COOLDOWN_FRAMES_ENV[] = "SD_COOLDOWN_EVERY_FRAMES";
inline constexpr char COOLDOWN_SECONDS_ENV[] = "SD_COOLDOWN_SECONDS";
inline constexpr std::size_t MAX_COOLDOWN_FRAMES = 1000000;
inline constexpr std::size_t MAX_COOLDOWN_SECONDS = 86400;

inline std::optional<std::size_t> read_env(const char* name, std::size_t maximum)
{
    const char* raw = std::getenv(name);
    if (!raw || !*raw)
    {
        return std::nullopt;
    }
    const std::string_view value(raw);
    std::size_t number = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), number);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || number > maximum)
    {
        throw std::invalid_argument(std::string("Invalid ") + name);
    }
    return number;
}

inline std::optional<BatchFrameRange> range_from_environment()
{
    const auto first = read_env(FIRST_ENV, 99999999);
    const auto last = read_env(LAST_ENV, 99999999);
    if (first.has_value() != last.has_value())
    {
        throw std::invalid_argument("Both SD_FIRST_FRAME and SD_LAST_FRAME are required.");
    }
    if (!first)
    {
        return std::nullopt;
    }
    const BatchFrameRange range{*first, *last};
    validate_batch_frame_range(range);
    return range;
}

inline bool contains(const std::optional<BatchFrameRange>& range, std::size_t frame)
{
    return !range || (frame >= range->first && frame <= range->last);
}

struct CooldownSettings
{
    std::size_t every_frames = 0;
    std::size_t seconds = 0;

    void validate() const
    {
        if (every_frames > MAX_COOLDOWN_FRAMES || seconds > MAX_COOLDOWN_SECONDS ||
            (every_frames != 0 && seconds == 0))
        {
            throw std::invalid_argument("Cooldown requires 1..1000000 frames and 1..86400 seconds; 0 frames disables it.");
        }
    }

    static CooldownSettings from_environment()
    {
        CooldownSettings settings{
            read_env(COOLDOWN_FRAMES_ENV, MAX_COOLDOWN_FRAMES).value_or(0),
            read_env(COOLDOWN_SECONDS_ENV, MAX_COOLDOWN_SECONDS).value_or(0)};
        settings.validate();
        return settings;
    }

    bool due(std::size_t completed, bool more_work) const
    {
        return every_frames != 0 && completed != 0 && more_work && completed % every_frames == 0;
    }

    // Only call at a completed frame boundary. All queued jobs remain blocked
    // until this worker resumes; the normal process-group cancellation still
    // terminates the sleep. Use a steady clock for the actual duration.
    template <typename Release>
    void after_frame(std::size_t completed, bool more_work, Release release) const
    {
        if (!due(completed, more_work))
        {
            return;
        }
        release();
        const auto duration = std::chrono::seconds(seconds);
        const auto deadline = std::chrono::steady_clock::now() + duration;
        const auto wall_deadline = std::chrono::duration_cast<std::chrono::milliseconds>(
            (std::chrono::system_clock::now() + duration).time_since_epoch()).count();
        std::cout << "Cooling down after " << completed << " frames for " << seconds
                  << " seconds.\nCooldown deadline: " << wall_deadline << " ms\n" << std::flush;
        std::this_thread::sleep_until(deadline);
        std::cout << "Cooldown deadline: 0 ms\nCooldown complete; resuming.\n" << std::flush;
    }

    void after_frame(std::size_t completed, bool more_work) const
    {
        after_frame(completed, more_work, [] {});
    }
};
}
