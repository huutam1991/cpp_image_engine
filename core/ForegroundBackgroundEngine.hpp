#pragma once

#include "AdaptiveKeyframePolicy.hpp"
#include "SegmentationWorker.hpp"

#include <cstddef>
#include <filesystem>
#include <string>

namespace cv
{
class Mat;
}

struct SegmentationSettings
{
    double threshold = 0.35;
    int guard_px = 8; // Normalized to analysis long edge 640.
    bool reuse_refresh = true;
};

class ForegroundBackgroundEngine
{
public:
    explicit ForegroundBackgroundEngine(const SegmentationSettings& settings);
    static void validate(const SegmentationSettings& settings);

    static int run(const std::filesystem::path& input, const std::filesystem::path& baseline,
        const std::filesystem::path& output, std::size_t max_frames, int long_edge,
        int analysis_edge, double min_coverage, std::size_t max_flux_calls,
        const std::string& prompt, const std::string& motion_mode,
        const AdaptiveKeyframeSettings& adaptive, const SegmentationSettings& segmentation);

    static std::filesystem::path report_path(const std::filesystem::path& output);
    static std::filesystem::path mask_path(const std::filesystem::path& output,
        const std::string& frame);

    cv::Mat foreground(const cv::Mat& image);
    cv::Mat guard(const cv::Mat& source, const cv::Mat& cartoon) const;
    static double fraction(const cv::Mat& mask);

    // Overlay stored at analysis size. Green = semantic foreground,
    // amber = conservative protection margin, blue = locked background.
    static void write_preview(const std::filesystem::path& file, const cv::Mat& source,
        const cv::Mat& foreground, const cv::Mat& guard, const cv::Mat& locked);
    std::size_t calls() const noexcept { return calls_; }
    void stop() noexcept { worker_.stop(); }

private:
    SegmentationSettings settings_;
    SegmentationWorker worker_;
    std::size_t calls_ = 0;
};
