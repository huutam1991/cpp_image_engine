#include "MotionPropagationEngine.hpp"
#include "OpticalFlowEngine.hpp"

#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace
{
struct Candidate
{
    cv::Mat flow;
    cv::Mat reliable;
    cv::Mat locked;
    cv::Mat risky;
    cv::Mat active;
    cv::Mat conflict;
    cv::Vec2f camera{0, 0};
    bool supported = false;
};

float median(std::vector<float>& values)
{
    auto middle = values.begin() + values.size() / 2;
    std::nth_element(values.begin(), middle, values.end());
    return *middle;
}

cv::Mat map_from_flow(const cv::Mat& flow)
{
    cv::Mat map(flow.size(), CV_32FC2);
    for (int y = 0; y < flow.rows; ++y)
    {
        for (int x = 0; x < flow.cols; ++x)
        {
            const auto v = flow.at<cv::Vec2f>(y, x);
            map.at<cv::Vec2f>(y, x) = cv::Vec2f(x + v[0], y + v[1]);
        }
    }
    return map;
}

cv::Mat render(const cv::Mat& image, const cv::Mat& flow)
{
    cv::Mat scaled;
    cv::resize(flow, scaled, image.size(), 0, 0, cv::INTER_LINEAR);
    for (int y = 0; y < scaled.rows; ++y)
    {
        for (int x = 0; x < scaled.cols; ++x)
        {
            auto& v = scaled.at<cv::Vec2f>(y, x);
            v[0] *= static_cast<float>(image.cols) / flow.cols;
            v[1] *= static_cast<float>(image.rows) / flow.rows;
        }
    }
    cv::Mat warped;
    cv::remap(image, warped, map_from_flow(scaled), cv::Mat(),
              cv::INTER_LINEAR, cv::BORDER_REPLICATE);
    return warped;
}

cv::Mat residual(const cv::Mat& source, const cv::Mat& current, const cv::Mat& flow)
{
    cv::Mat warped, difference, averaged;
    cv::remap(source, warped, map_from_flow(flow), cv::Mat(),
              cv::INTER_LINEAR, cv::BORDER_REPLICATE);
    cv::absdiff(warped, current, difference);
    cv::blur(difference, averaged, cv::Size(5, 5));
    return averaged;
}

float error(const cv::Vec3b& pixel)
{
    return (static_cast<float>(pixel[0]) + pixel[1] + pixel[2]) / 765.0f;
}

bool in_bounds(int x, int y, const cv::Vec2f& v, cv::Size size)
{
    return std::isfinite(v[0]) && std::isfinite(v[1]) &&
           x + v[0] >= 0 && x + v[0] <= size.width - 1 &&
           y + v[1] >= 0 && y + v[1] <= size.height - 1;
}

bool mask_at(const cv::Mat& mask, int x, int y, const cv::Vec2f& flow)
{
    return !mask.empty() && in_bounds(x, y, flow, mask.size()) &&
        mask.at<unsigned char>(cvRound(y + flow[1]), cvRound(x + flow[0])) != 0;
}

bool background_match(const MotionLayerFrame* from, const MotionLayerFrame* to,
    int x, int y, const cv::Vec2f& flow)
{
    if (!from || !to)
    {
        return true;
    }
    return in_bounds(x, y, flow, to->guard.size()) &&
        !to->guard.at<unsigned char>(y, x) && !mask_at(from->guard, x, y, flow);
}

bool layer_match(const MotionLayerFrame* from, const MotionLayerFrame* to,
    int x, int y, const cv::Vec2f& flow)
{
    if (!from || !to)
    {
        return true;
    }
    if (!in_bounds(x, y, flow, to->foreground.size()))
    {
        return false;
    }
    const bool current_foreground = to->foreground.at<unsigned char>(y, x) != 0;
    if (current_foreground != mask_at(from->foreground, x, y, flow))
    {
        return false; // Occlusion/disocclusion. Do not trust pixels from a different layer.
    }
    // A cartoon contour can extend outside the actual person's silhouette.
    // Avoid treating those sampled pixels as a clean revealed background.
    return current_foreground || to->guard.at<unsigned char>(y, x) ||
        !mask_at(from->cartoon, x, y, flow);
}

Candidate candidate(const cv::Mat& source, const cv::Mat& current,
                    const MotionPropagationEngine::FlowAnalyzer& analyzer, bool collect_risk = false,
                    const MotionLayerFrame* from = nullptr, const MotionLayerFrame* to = nullptr)
{
    Candidate result;
    const auto motion = analyzer ? analyzer(source, current) : OpticalFlowEngine::analyze(source, current);
    result.flow = motion.backward.clone();
    result.reliable = cv::Mat::zeros(current.size(), CV_8UC1);
    result.locked = cv::Mat::zeros(current.size(), CV_8UC1);
    if (from && to)
    {
        result.conflict = cv::Mat::zeros(current.size(), CV_8UC1);
    }
    if (collect_risk)
    {
        result.risky = cv::Mat::zeros(current.size(), CV_8UC1);
        result.active = cv::Mat::zeros(current.size(), CV_8UC1);
    }

    // Estimate a dominant SOURCE translation, never from independent AI frames.
    std::vector<float> xs, ys;
    for (int y = 0; y < current.rows; y += 4)
    {
        for (int x = 0; x < current.cols; x += 4)
        {
            if (motion.valid_mask.at<unsigned char>(y, x) &&
                motion.texture_mask.at<unsigned char>(y, x) &&
                background_match(from, to, x, y, result.flow.at<cv::Vec2f>(y, x)))
            {
                const auto v = result.flow.at<cv::Vec2f>(y, x);
                xs.push_back(v[0]);
                ys.push_back(v[1]);
            }
        }
    }

    if (xs.size() >= 30)
    {
        result.camera = cv::Vec2f(median(xs), median(ys));
        std::size_t samples = 0, inliers = 0;
        for (int y = 0; y < current.rows; y += 4)
        {
            for (int x = 0; x < current.cols; x += 4)
            {
                if (motion.valid_mask.at<unsigned char>(y, x) &&
                    motion.texture_mask.at<unsigned char>(y, x) &&
                    background_match(from, to, x, y, result.flow.at<cv::Vec2f>(y, x)))
                {
                    ++samples;
                    const auto d = result.flow.at<cv::Vec2f>(y, x) - result.camera;
                    if (std::hypot(d[0], d[1]) <= 0.8f)
                    {
                        ++inliers;
                    }
                }
            }
        }
        result.supported = samples && inliers >= 0.55 * samples;
        if (result.supported && std::hypot(result.camera[0], result.camera[1]) < 0.10f)
        {
            result.camera = cv::Vec2f(0, 0);
        }
    }

    const auto dense_error = residual(source, current, result.flow);
    cv::Mat camera_error;
    if (result.supported)
    {
        const cv::Mat uniform(current.size(), CV_32FC2,
                              cv::Scalar(result.camera[0], result.camera[1]));
        camera_error = residual(source, current, uniform);
    }

    for (int y = 0; y < current.rows; ++y)
    {
        for (int x = 0; x < current.cols; ++x)
        {
            auto& v = result.flow.at<cv::Vec2f>(y, x);
            auto& valid = result.reliable.at<unsigned char>(y, x);
            const auto d = v - result.camera;
            const bool layer_ok = layer_match(from, to, x, y, v);
            const bool dense_valid = motion.valid_mask.at<unsigned char>(y, x) != 0 && layer_ok;
            if (!layer_ok && !result.conflict.empty())
            {
                result.conflict.at<unsigned char>(y, x) = 255;
            }
            if (collect_risk)
            {
                const auto original_change = result.supported ?
                    error(camera_error.at<cv::Vec3b>(y, x)) :
                    error(dense_error.at<cv::Vec3b>(y, x));
                const bool active = !layer_ok || original_change > 0.025f || std::hypot(d[0], d[1]) > 0.8f;
                if (active)
                {
                    result.active.at<unsigned char>(y, x) = 255;
                    if (!dense_valid || error(dense_error.at<cv::Vec3b>(y, x)) > 0.035f)
                    {
                        result.risky.at<unsigned char>(y, x) = 255;
                    }
                }
            }

            // Lock background only when source color and local motion agree.
            if (result.supported && in_bounds(x, y, result.camera, current.size()) &&
                background_match(from, to, x, y, result.camera) &&
                error(camera_error.at<cv::Vec3b>(y, x)) <= 0.025f &&
                (std::hypot(d[0], d[1]) <= 0.7f ||
                 !motion.texture_mask.at<unsigned char>(y, x)))
            {
                v = result.camera;
                valid = 255;
                result.locked.at<unsigned char>(y, x) = 255;
                if (!result.conflict.empty())
                {
                    result.conflict.at<unsigned char>(y, x) = 0;
                }
            }
            else if (dense_valid && error(dense_error.at<cv::Vec3b>(y, x)) <= 0.08f)
            {
                valid = 255;
            }
            else if (!in_bounds(x, y, v, current.size()))
            {
                // A bounded approximation, NOT reliable or newly visible content.
                v = result.supported ? result.camera : cv::Vec2f(0, 0);
            }
        }
    }
    return result;
}

cv::Mat render_candidate(const cv::Mat& image, const Candidate& candidate, bool layered)
{
    auto result = render(image, candidate.flow);
    if (layered && candidate.supported && cv::countNonZero(candidate.locked) > 0)
    {
        // A distinct camera-only background layer prevents interpolated
        // dense foreground flow from stretching the locked background.
        const cv::Mat camera(candidate.flow.size(), CV_32FC2,
            cv::Scalar(candidate.camera[0], candidate.camera[1]));
        const auto background = candidate.camera[0] == 0.0f && candidate.camera[1] == 0.0f ?
            image : render(image, camera);
        cv::Mat mask;
        cv::resize(candidate.locked, mask, image.size(), 0, 0, cv::INTER_NEAREST);
        background.copyTo(result, mask);
    }
    return result;
}

void validate_layer(const MotionLayerFrame& layer, cv::Size size)
{
    if (layer.foreground.type() != CV_8UC1 || layer.foreground.size() != size ||
        layer.guard.type() != CV_8UC1 || layer.guard.size() != size ||
        (!layer.cartoon.empty() && (layer.cartoon.type() != CV_8UC1 || layer.cartoon.size() != size)))
    {
        throw std::invalid_argument("Inconsistent semantic layer dimensions.");
    }
}

double fraction(const cv::Mat& mask)
{
    return static_cast<double>(cv::countNonZero(mask)) / mask.total();
}
}

PropagationResult MotionPropagationEngine::propagate(
    const cv::Mat& anchor_source, const cv::Mat& anchor_cartoon,
    const cv::Mat& current_source, const cv::Mat& previous_source,
    const cv::Mat& previous_cartoon, const cv::Mat& previous_confidence,
    const FlowAnalyzer& analyzer, bool collect_repair_mask, const MotionLayerInput* layers)
{
    if (anchor_source.empty() || anchor_cartoon.empty() ||
        anchor_source.size() != current_source.size() ||
        previous_source.size() != current_source.size() ||
        previous_cartoon.size() != anchor_cartoon.size() ||
        previous_confidence.size() != current_source.size())
    {
        throw std::invalid_argument("Inconsistent propagation dimensions.");
    }

    if (layers)
    {
        validate_layer(layers->anchor, current_source.size());
        validate_layer(layers->previous, current_source.size());
        validate_layer(layers->current, current_source.size());
    }
    PropagationResult result;
    // Exact duplicates must produce identical outputs, not resampling noise.
    if (cv::norm(anchor_source, current_source, cv::NORM_INF) == 0.0)
    {
        result.image = anchor_cartoon.clone();
        result.confidence = cv::Mat(current_source.size(), CV_8UC1, cv::Scalar(255));
        result.coverage = result.anchor_coverage = result.background_lock = 1.0;
        result.camera_supported = true;
        if (layers)
        {
            cv::bitwise_not(layers->anchor.guard, result.background_mask);
            result.background_lock = fraction(result.background_mask);
        }
        return result;
    }

    if (cv::norm(previous_source, current_source, cv::NORM_INF) == 0.0)
    {
        result.image = previous_cartoon.clone();
        result.confidence = previous_confidence.clone();
        result.coverage = result.history_coverage = fraction(result.confidence);
        return result;
    }

    const auto anchor = candidate(anchor_source, current_source, analyzer, collect_repair_mask,
        layers ? &layers->anchor : nullptr, layers ? &layers->current : nullptr);
    result.image = render_candidate(anchor_cartoon, anchor, layers != nullptr);
    if (!anchor.conflict.empty())
    {
        result.layer_conflict = fraction(anchor.conflict);
    }
    result.confidence = anchor.reliable.clone();
    result.anchor_coverage = fraction(anchor.reliable);
    result.background_lock = fraction(anchor.locked);
    result.camera_dx = -anchor.camera[0];
    result.camera_dy = -anchor.camera[1];
    result.camera_supported = anchor.supported;

    // The anchor is never replaced by a warped image. History fills only holes.
    if (result.anchor_coverage < 0.999 &&
        cv::norm(anchor_source, previous_source, cv::NORM_INF) != 0.0)
    {
        const auto history = candidate(previous_source, current_source, analyzer, false,
            layers ? &layers->previous : nullptr, layers ? &layers->current : nullptr);
        cv::Mat history_mask, holes;
        cv::remap(previous_confidence, history_mask, map_from_flow(history.flow),
                  cv::Mat(), cv::INTER_NEAREST, cv::BORDER_CONSTANT, cv::Scalar(0));
        cv::bitwise_and(history_mask, history.reliable, history_mask);
        cv::bitwise_not(result.confidence, holes);
        cv::bitwise_and(history_mask, holes, history_mask);
        result.history_coverage = fraction(history_mask);
        if (result.history_coverage > 0.0)
        {
            cv::Mat full_mask;
            cv::resize(history_mask, full_mask, result.image.size(), 0, 0, cv::INTER_NEAREST);
            render_candidate(previous_cartoon, history, layers != nullptr).copyTo(result.image, full_mask);
            cv::bitwise_or(result.confidence, history_mask, result.confidence);
        }
    }
    result.coverage = fraction(result.confidence);
    if (collect_repair_mask)
    {
        // A small face can be visibly wrong even if whole-frame coverage is high.
        // Include local residuals and motion boundaries, not only frame-level score.
        cv::Mat untrusted, active_untrusted, risk;
        cv::bitwise_not(result.confidence, untrusted);
        cv::bitwise_and(untrusted, anchor.active, active_untrusted);
        cv::bitwise_or(active_untrusted, anchor.risky, risk);

        // Include adjacent contour pixels but never alter a locked static region.
        cv::dilate(risk, risk, cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(9, 9)));
        risk.setTo(cv::Scalar(0), anchor.locked);
        // Remove tiny isolated speckles before invoking patch synthesis.
        cv::Mat labels, stats, centres;
        const int components = cv::connectedComponentsWithStats(risk, labels, stats, centres, 8, CV_32S);
        result.repair_mask = cv::Mat::zeros(risk.size(), CV_8UC1);
        for (int label = 1; label < components; ++label)
        {
            if (stats.at<int>(label, cv::CC_STAT_AREA) >= 24)
            {
                result.repair_mask.setTo(cv::Scalar(255), labels == label);
            }
        }
        result.anchor_flow = anchor.flow;
        result.background_mask = anchor.locked;
    }
    return result;
}
