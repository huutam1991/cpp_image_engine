#pragma once

#include "OpticalFlowEngine.hpp"

#include <opencv2/core.hpp>
#include <functional>

// All masks share the source optical-flow grid. The source foreground
// is semantic; the cartoon mask and dilated union guard against stylized
// silhouette offsets when preserving background.
struct MotionLayerFrame
{
    cv::Mat foreground;
    cv::Mat cartoon;
    cv::Mat guard;
};

struct MotionLayerInput
{
    const MotionLayerFrame& anchor;
    const MotionLayerFrame& previous;
    const MotionLayerFrame& current;
};

struct PropagationResult
{
    cv::Mat image;
    cv::Mat confidence; // Low-resolution reliable-pixel mask.
    cv::Mat anchor_flow;     // Target -> original keyframe, analysis resolution.
    cv::Mat repair_mask;     // Risky moving regions, excludes locked background.
    cv::Mat background_mask; // Never overwrite locked regions during synthesis.
    double coverage = 0.0;
    double anchor_coverage = 0.0;
    double history_coverage = 0.0;
    double background_lock = 0.0;
    double layer_conflict = 0.0;
    double camera_dx = 0.0;
    double camera_dy = 0.0;
    bool camera_supported = false;
    bool ebsynth_applied = false;
    double synthesis_fraction = 0.0;
};

class MotionPropagationEngine
{
public:
    using FlowAnalyzer = std::function<MotionField(const cv::Mat&, const cv::Mat&)>;

    // Source images share one analysis size; cartoons retain their render size.
    static PropagationResult propagate(const cv::Mat& anchor_source,
                                       const cv::Mat& anchor_cartoon,
                                       const cv::Mat& current_source,
                                       const cv::Mat& previous_source,
                                       const cv::Mat& previous_cartoon,
                                       const cv::Mat& previous_confidence,
                                       const FlowAnalyzer& analyzer = {},
                                       bool collect_repair_mask = false,
                                       const MotionLayerInput* layers = nullptr);
};
