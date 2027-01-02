#pragma once

#include "BatchFrameRange.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

class BatchImageGenerator
{
public:
    static const char* default_prompt();

    static int generate_single(
        const std::filesystem::path& input,
        const std::filesystem::path& output,
        const std::string& prompt,
        int long_edge = 512,
        int runs = 1,
        std::int64_t seed = 42);

    static int generate_batch(
        const std::filesystem::path& input_dir,
        const std::filesystem::path& output_dir,
        std::size_t max_frames,
        int long_edge,
        const std::string& prompt);

    static int generate_range(
        const std::filesystem::path& input_dir,
        const std::filesystem::path& output_dir,
        const BatchFrameRange& range,
        int long_edge,
        const std::string& prompt);
};
