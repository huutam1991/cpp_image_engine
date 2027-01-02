#pragma once

#include <charconv>
#include <cstdlib>
#include <stdexcept>
#include <string_view>

namespace SamplingSettings
{
inline constexpr int DEFAULT_STEPS = 16;
inline constexpr int MAX_STEPS = 100;
inline constexpr char ENV_NAME[] = "SD_SAMPLING_STEPS";

inline int validate(int steps)
{
    if (steps < 1 || steps > MAX_STEPS)
    {
        throw std::invalid_argument("Sampling steps must be an integer from 1 to 100.");
    }
    return steps;
}

inline int from_environment()
{
    const char* value = std::getenv(ENV_NAME);
    if (!value)
    {
        return DEFAULT_STEPS;
    }

    const std::string_view text(value);
    int steps = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), steps);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
    {
        throw std::invalid_argument("SD_SAMPLING_STEPS must be an integer from 1 to 100.");
    }
    return validate(steps);
}
}
