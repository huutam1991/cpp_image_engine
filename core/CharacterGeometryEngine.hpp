#pragma once

#include "CharacterGeometryPolicy.hpp"

#include <cstddef>
#include <filesystem>

class CharacterGeometryEngine
{
public:
    static std::filesystem::path report_path(const std::filesystem::path& output);
    static int run(const std::filesystem::path& input, const std::filesystem::path& baseline,
        const std::filesystem::path& output, std::size_t max_frames, int analysis_edge,
        const GeometrySettings& settings);
};
