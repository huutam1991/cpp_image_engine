#pragma once

#include "AdaptiveKeyframePolicy.hpp"

#include <filesystem>
#include <string>

namespace cv
{
class Mat;
}

struct PropagationResult;

class AdaptiveKeyframeEngine
{
public:
    static int run(const std::filesystem::path& input, const std::filesystem::path& baseline,
        const std::filesystem::path& output, std::size_t max_frames, int long_edge,
        int analysis_edge, double min_coverage, std::size_t max_flux_calls,
        const std::string& prompt, const std::string& motion_mode,
        const AdaptiveKeyframeSettings& settings);

    static AdaptiveKeyframeMetrics measure(const PropagationResult& candidate,
        const cv::Mat& previous_source, const cv::Mat& current_source,
        const AdaptiveKeyframeSettings& settings);

    // A newly generated anchor supplies motion/occlusion pixels. Only conservative,
    // eroded static regions come from the old warp. Never crossfade moving contours.
    static double preserve_static_background(const PropagationResult& candidate,
        cv::Mat& fresh_anchor);

    static std::filesystem::path report_path(const std::filesystem::path& output);
};
