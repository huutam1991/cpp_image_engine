#pragma once

#include "BatchFrameRange.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>

namespace PropagationOutputPolicy
{
namespace fs = std::filesystem;

inline void require_regular_or_missing(const fs::path& path)
{
    const auto status = fs::symlink_status(path);
    if (status.type() != fs::file_type::not_found && !fs::is_regular_file(status))
    {
        throw std::invalid_argument("Invalid output file: " + path.string());
    }
}

inline void require_directory_or_missing(const fs::path& path)
{
    const auto status = fs::symlink_status(path);
    if (status.type() != fs::file_type::not_found && !fs::is_directory(status))
    {
        throw std::invalid_argument("Invalid output directory: " + path.string());
    }
}

inline bool overlaps(const fs::path& a, const fs::path& b)
{
    const auto left = fs::weakly_canonical(a).generic_string() + "/";
    const auto right = fs::weakly_canonical(b).generic_string() + "/";
    return left.starts_with(right) || right.starts_with(left);
}

inline void validate_target(const fs::path& input, const fs::path& baseline,
                            const fs::path& output, bool explicit_range)
{
    if (!fs::is_directory(input) || (baseline != "-" && !fs::is_directory(baseline)))
    {
        throw std::invalid_argument("Choose existing source and keyframe projects.");
    }
    require_directory_or_missing(output);
    if (overlaps(input, output) || (baseline != "-" && overlaps(baseline, output)))
    {
        throw std::invalid_argument("Output must be separate from source and donor projects.");
    }
    if (fs::is_directory(output) && !fs::is_empty(output) && !explicit_range)
    {
        throw std::invalid_argument("Select an explicit first/last frame range to continue an existing output.");
    }
}

inline std::optional<std::size_t> frame_index(const fs::path& path)
{
    const auto name = path.filename().string();
    if (name.size() != 18 || !name.starts_with("frame_") || !name.ends_with(".png") ||
        !std::all_of(name.begin() + 6, name.begin() + 14, [](char ch)
        {
            return ch >= '0' && ch <= '9';
        }))
    {
        return std::nullopt;
    }
    return static_cast<std::size_t>(std::stoul(name.substr(6, 8)));
}

struct Dimensions
{
    int width;
    int height;
    bool operator==(const Dimensions&) const = default;
};

// Read only the PNG signature and IHDR, not thousands of decoded HD images.
inline Dimensions png_dimensions(const fs::path& path)
{
    require_regular_or_missing(path);
    std::ifstream in(path, std::ios::binary);
    std::array<unsigned char, 24> header{};
    constexpr std::array<unsigned char, 16> signature{
        137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82};
    if (!in.read(reinterpret_cast<char*>(header.data()), header.size()) ||
        !std::equal(signature.begin(), signature.end(), header.begin()))
    {
        throw std::runtime_error("Invalid existing PNG: " + path.string());
    }
    const auto read32 = [&](std::size_t i)
    {
        return (std::uint32_t(header[i]) << 24) | (std::uint32_t(header[i + 1]) << 16) |
               (std::uint32_t(header[i + 2]) << 8) | std::uint32_t(header[i + 3]);
    };
    const auto width = read32(16);
    const auto height = read32(20);
    if (width == 0 || height == 0 || width > 16384 || height > 16384)
    {
        throw std::runtime_error("Invalid existing PNG dimensions: " + path.string());
    }
    return {static_cast<int>(width), static_cast<int>(height)};
}

// Verify every existing output frame belongs to the source inventory and all
// frames share one resolution. No frames or metadata are modified here.
inline std::optional<Dimensions> inspect_frames(const fs::path& output, std::size_t source_count)
{
    if (!fs::is_directory(output))
    {
        return std::nullopt;
    }
    std::optional<Dimensions> dimensions;
    for (const auto& entry : fs::directory_iterator(output))
    {
        const auto index = frame_index(entry.path());
        if (!index)
        {
            continue;
        }
        if (*index >= source_count)
        {
            throw std::invalid_argument("Existing output contains frames outside the source project.");
        }
        const auto current = png_dimensions(entry.path());
        if (dimensions && *dimensions != current)
        {
            throw std::invalid_argument("Existing output has mixed frame resolutions; choose a new output folder.");
        }
        dimensions = current;
    }
    return dimensions;
}
}
