#pragma once

#include <cstddef>
#include <filesystem>
#include <string>

struct AdaptiveKeyframeSettings;
struct SegmentationSettings;

class AdaptiveImageGenerator
{
public:
    static std::filesystem::path report_path(const std::filesystem::path& output, bool adaptive = false,
                                                 bool segmentation = false);

    // baseline "-" generates a new scene anchor; other paths reuse available scene starts.
    static int run(const std::filesystem::path& input,
                   const std::filesystem::path& baseline,
                   const std::filesystem::path& output,
                   std::size_t max_frames = 24,
                   int long_edge = 1024,
                   int analysis_edge = 640,
                   double min_coverage = 0.93,
                   std::size_t max_flux_calls = 0,
                   const std::string& prompt = "",
                   const std::string& motion_mode = "farneback",
                   const AdaptiveKeyframeSettings* adaptive = nullptr,
                   const SegmentationSettings* segmentation = nullptr);
};
