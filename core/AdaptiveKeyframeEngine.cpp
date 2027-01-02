#include "AdaptiveKeyframeEngine.hpp"
#include "AdaptiveImageGenerator.hpp"
#include "MotionPropagationEngine.hpp"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace
{
double peak_local_fraction(const cv::Mat& mask)
{
    if (mask.empty())
    {
        return 0.0;
    }
    // Overlapping tiles scale with the analysis size, not the rendered resolution.
    // A small moving face must not be diluted by a large stationary background.
    const int tile = std::max(8, cvRound(std::max(mask.cols, mask.rows) * 0.10));
    const int stride = std::max(1, tile / 2);
    double peak = 0.0;
    const int width = std::min(tile, mask.cols);
    const int height = std::min(tile, mask.rows);
    for (int y = 0;; y = std::min(y + stride, mask.rows - height))
    {
        for (int x = 0;; x = std::min(x + stride, mask.cols - width))
        {
            const auto part = mask(cv::Rect(x, y, width, height));
            peak = std::max(peak, static_cast<double>(cv::countNonZero(part)) / part.total());
            if (x == mask.cols - width)
            {
                break;
            }
        }
        if (y == mask.rows - height)
        {
            break;
        }
    }
    return peak;
}
}

int AdaptiveKeyframeEngine::run(const std::filesystem::path& input,
    const std::filesystem::path& baseline, const std::filesystem::path& output,
    std::size_t max_frames, int long_edge, int analysis_edge, double min_coverage,
    std::size_t max_flux_calls, const std::string& prompt, const std::string& motion_mode,
    const AdaptiveKeyframeSettings& settings)
{
    AdaptiveKeyframePolicy::validate(settings);
    if (motion_mode != "farneback" && motion_mode != "raft")
    {
        throw std::invalid_argument("Adaptive keyframes support Farneback or RAFT.");
    }
    return AdaptiveImageGenerator::run(input, baseline, output, max_frames, long_edge,
        analysis_edge, min_coverage, max_flux_calls, prompt, motion_mode, &settings);
}

std::filesystem::path AdaptiveKeyframeEngine::report_path(const std::filesystem::path& output)
{
    return AdaptiveImageGenerator::report_path(output, true);
}

AdaptiveKeyframeMetrics AdaptiveKeyframeEngine::measure(const PropagationResult& candidate,
    const cv::Mat& previous_source, const cv::Mat& current_source,
    const AdaptiveKeyframeSettings& settings)
{
    AdaptiveKeyframeMetrics result;
    result.anchor_coverage = candidate.anchor_coverage;
    result.unchanged = cv::norm(previous_source, current_source, cv::NORM_INF) == 0.0;
    if (result.unchanged)
    {
        return result;
    }
    if (!candidate.repair_mask.empty())
    {
        result.risk_fraction = static_cast<double>(cv::countNonZero(candidate.repair_mask)) /
            candidate.repair_mask.total();
        result.local_risk = peak_local_fraction(candidate.repair_mask);
    }
    if (!candidate.anchor_flow.empty())
    {
        cv::Mat moving = cv::Mat::zeros(candidate.anchor_flow.size(), CV_8UC1);
        const double scale = 640.0 / std::max(moving.cols, moving.rows);
        for (int y = 0; y < moving.rows; ++y)
        {
            for (int x = 0; x < moving.cols; ++x)
            {
                if (!candidate.background_mask.empty() &&
                    candidate.background_mask.at<unsigned char>(y, x))
                {
                    continue;
                }
                const auto flow = candidate.anchor_flow.at<cv::Vec2f>(y, x);
                const double dx = flow[0] + (candidate.camera_supported ? candidate.camera_dx : 0.0);
                const double dy = flow[1] + (candidate.camera_supported ? candidate.camera_dy : 0.0);
                if (std::isfinite(dx) && std::isfinite(dy) &&
                    std::hypot(dx, dy) * scale >= settings.motion_threshold_px)
                {
                    moving.at<unsigned char>(y, x) = 255;
                }
            }
        }
        result.local_motion = peak_local_fraction(moving);
    }
    return result;
}

double AdaptiveKeyframeEngine::preserve_static_background(const PropagationResult& candidate,
    cv::Mat& fresh_anchor)
{
    // Without a reliable camera estimate, prefer a full fresh anchor.
    if (!candidate.camera_supported || candidate.background_mask.empty())
    {
        return 0.0;
    }
    if (fresh_anchor.size() != candidate.image.size() || fresh_anchor.type() != candidate.image.type())
    {
        throw std::invalid_argument("New adaptive anchor resolution/type differs from previous anchor.");
    }
    cv::Mat safe = candidate.background_mask.clone();
    if (!candidate.repair_mask.empty())
    {
        safe.setTo(cv::Scalar(0), candidate.repair_mask);
    }
    // The illustrated contour may be offset from the real image. Leave
    // a conservative guard band so old face/hand contours aren't copied.
    const int radius = std::max(4, cvRound(12.0 *
        std::max(safe.cols, safe.rows) / 640.0));
    cv::erode(safe, safe, cv::getStructuringElement(cv::MORPH_ELLIPSE,
        cv::Size(radius * 2 + 1, radius * 2 + 1)));
    cv::Mat full;
    cv::resize(safe, full, fresh_anchor.size(), 0, 0, cv::INTER_NEAREST);
    candidate.image.copyTo(fresh_anchor, full);
    return static_cast<double>(cv::countNonZero(full)) / full.total();
}
