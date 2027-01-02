#pragma once

#include "MotionPropagationEngine.hpp"

#include <filesystem>

class EbSynthEngine
{
public:
    // Reconstruct only risky moving regions using the actual upstream
    // patch-based EbSynth executable. Fixed-anchor background stays intact.
    static void repair(const cv::Mat& anchor_source, const cv::Mat& anchor_cartoon,
                       const cv::Mat& current_source, PropagationResult& result,
                       const std::filesystem::path& work_directory);
};
