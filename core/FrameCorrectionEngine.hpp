#pragma once

#include <cstddef>
#include <filesystem>
#include <string>

class FrameCorrectionEngine
{
public:
    // Reads an existing completed consistency report. Copies frames into a
    // NEW directory. Original frames and the baseline are read-only.
    // selected_frame is "all" or frame_XXXXXXXX.png.
    static int run(const std::filesystem::path& input_dir,
                   const std::filesystem::path& baseline_dir,
                   const std::filesystem::path& output_dir,
                   const std::string& selected_frame = "all",
                   std::size_t max_repairs = 24,
                   std::size_t max_flux_calls = 0,
                   const std::string& prompt_override = "");

    static std::filesystem::path report_path(const std::filesystem::path& output_dir);
};
