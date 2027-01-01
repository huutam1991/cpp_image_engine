#pragma once

#include <opencv2/core.hpp>

struct PropagationResult
{
    cv::Mat image;
    cv::Mat confidence; // Low-resolution reliable-pixel mask.
    double coverage = 0.0;
    double anchor_coverage = 0.0;
    double history_coverage = 0.0;
    double background_lock = 0.0;
    double camera_dx = 0.0;
    double camera_dy = 0.0;
    bool camera_supported = false;
};

class MotionPropagationEngine
{
public:
    // Source images share one analysis size; cartoons retain their render size.
    static PropagationResult propagate(const cv::Mat& anchor_source,
                                       const cv::Mat& anchor_cartoon,
                                       const cv::Mat& current_source,
                                       const cv::Mat& previous_source,
                                       const cv::Mat& previous_cartoon,
                                       const cv::Mat& previous_confidence);
};
