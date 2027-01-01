#include "ConsistencyEvaluator.hpp"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <stdexcept>

namespace
{
double length(const cv::Vec2f& vector)
{
    return std::hypot(vector[0], vector[1]);
}

double color_difference(const cv::Vec3b& a, const cv::Vec3b& b)
{
    return (std::abs(static_cast<int>(a[0]) - b[0]) +
            std::abs(static_cast<int>(a[1]) - b[1]) +
            std::abs(static_cast<int>(a[2]) - b[2])) / 765.0;
}
}

ConsistencyResult ConsistencyEvaluator::evaluate(
    const cv::Mat& source_previous,
    const cv::Mat& source_current,
    const cv::Mat& generated_previous,
    const cv::Mat& generated_current,
    const MotionField& source_motion,
    const MotionField& generated_motion,
    double min_score)
{
    if (!std::isfinite(min_score) || min_score < 0.0 || min_score > 100.0)
    {
        throw std::invalid_argument("Consistency score threshold must be 0..100.");
    }

    ConsistencyResult result;
    const cv::Mat source_prediction = OpticalFlowEngine::warp_previous(source_previous, source_motion);

    // Crucially, predict the cartoon with ORIGINAL motion, not cartoon motion.
    // This exposes temporal differences such as extra movement introduced by AI.
    result.prediction = OpticalFlowEngine::warp_previous(generated_previous, source_motion);
    cv::Mat heat = cv::Mat::zeros(source_current.size(), CV_8UC1);

    std::size_t valid_count = 0;
    std::size_t motion_count = 0;
    double original_sum = 0.0;
    double generated_sum = 0.0;
    double flow_error_sum = 0.0;
    double drift_x = 0.0;
    double drift_y = 0.0;
    double source_residual_sum = 0.0;
    double generated_residual_sum = 0.0;

    for (int y = 0; y < source_current.rows; ++y)
    {
        const auto* source = source_current.ptr<cv::Vec3b>(y);
        const auto* generated = generated_current.ptr<cv::Vec3b>(y);
        const auto* source_warp = source_prediction.ptr<cv::Vec3b>(y);
        const auto* generated_warp = result.prediction.ptr<cv::Vec3b>(y);
        const auto* source_flow = source_motion.backward.ptr<cv::Vec2f>(y);
        const auto* gen_flow = generated_motion.backward.ptr<cv::Vec2f>(y);
        const auto* source_valid = source_motion.valid_mask.ptr<unsigned char>(y);
        const auto* gen_valid = generated_motion.valid_mask.ptr<unsigned char>(y);
        const auto* source_texture = source_motion.texture_mask.ptr<unsigned char>(y);
        const auto* gen_texture = generated_motion.texture_mask.ptr<unsigned char>(y);
        auto* heat_row = heat.ptr<unsigned char>(y);

        for (int x = 0; x < source_current.cols; ++x)
        {
            if (source_valid[x] == 0)
            {
                continue;
            }

            ++valid_count;
            const double source_error = color_difference(source[x], source_warp[x]);
            const double gen_error = color_difference(generated[x], generated_warp[x]);
            source_residual_sum += source_error;
            generated_residual_sum += gen_error;

            // Red indicates relatively large prediction residual.
            // Saturation at normalized residual 0.25 is for visualization only.
            heat_row[x] = cv::saturate_cast<unsigned char>(gen_error * 1020.0);

            if (gen_valid[x] == 0 || source_texture[x] == 0 || gen_texture[x] == 0)
            {
                continue;
            }

            const cv::Vec2f delta = gen_flow[x] - source_flow[x];
            ++motion_count;
            original_sum += length(source_flow[x]);
            generated_sum += length(gen_flow[x]);
            flow_error_sum += length(delta);

            // Convert backward-flow delta to previous->current direction.
            drift_x -= delta[0];
            drift_y -= delta[1];
        }
    }

    const double pixels = static_cast<double>(source_current.total());
    result.warp_coverage = valid_count / pixels;
    result.motion_coverage = motion_count / pixels;

    // Normalize displacement to pixels at long edge 640 for comparability.
    const double scale = 640.0 / std::max(source_current.cols, source_current.rows);

    if (valid_count > 0)
    {
        result.source_residual = source_residual_sum / valid_count;
        result.generated_residual = generated_residual_sum / valid_count;
        result.excess_residual = std::max(0.0, *result.generated_residual - *result.source_residual);
    }

    if (motion_count > 0)
    {
        result.source_motion_px = original_sum * scale / motion_count;
        result.generated_motion_px = generated_sum * scale / motion_count;
        result.motion_error_px = flow_error_sum * scale / motion_count;
        result.horizontal_drift_px = drift_x * scale / motion_count;
        result.vertical_drift_px = drift_y * scale / motion_count;
    }

    cv::applyColorMap(heat, result.heatmap, cv::COLORMAP_JET);
    result.heatmap.setTo(cv::Scalar(0, 0, 0), source_motion.valid_mask == 0);

    // V1 heuristic: not model accuracy, and not a perceptual-quality guarantee.
    // Low support means insufficient evidence, so do not assign a score.
    if (result.warp_coverage >= 0.35 && result.motion_coverage >= 0.03 &&
        result.motion_error_px && result.excess_residual)
    {
        const double motion_score = std::exp(-*result.motion_error_px / 2.0);
        const double residual_score = std::exp(-*result.excess_residual / 0.06);
        result.score = 100.0 * (0.55 * motion_score + 0.45 * residual_score);
        result.status = *result.score >= min_score ? "pass" : "review";
    }

    return result;
}
