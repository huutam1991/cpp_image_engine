#pragma once

#include <cstddef>
#include <filesystem>

class TemporalConsistencyEngine
{
public:
    // Diagnostics are stored under OUTPUT_DIR/.consistency/INPUT_PROJECT.
    // The original and generated PNG frames are never modified.
    static std::filesystem::path report_directory(
        const std::filesystem::path& input_dir,
        const std::filesystem::path& output_dir);

    static int run(const std::filesystem::path& input_dir,
                   const std::filesystem::path& output_dir,
                   std::size_t max_pairs = 24,
                   int analysis_edge = 640,
                   double min_score = 80.0,
                   bool save_diagnostics = true,
                   bool shared_claim_held = false);
};
