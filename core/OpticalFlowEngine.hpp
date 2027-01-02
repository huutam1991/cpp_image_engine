#pragma once

#include <opencv2/core.hpp>

struct MotionField
{
    cv::Mat backward;       // Current pixel -> previous pixel, CV_32FC2.
    cv::Mat sample_map;     // Previous-image sampling coordinates, CV_32FC2.
    cv::Mat valid_mask;     // In bounds and forward/backward consistent, CV_8UC1.
    cv::Mat texture_mask;   // Textured current pixels, CV_8UC1.
};

class OpticalFlowEngine
{
public:
    static MotionField analyze(const cv::Mat& previous, const cv::Mat& current);
    // Shared validation for a learned or classical bidirectional flow.
    static MotionField from_flows(const cv::Mat& previous, const cv::Mat& current,
                                  const cv::Mat& forward, const cv::Mat& backward);
    static cv::Mat warp_previous(const cv::Mat& previous, const MotionField& motion);
    static cv::Mat draw_motion(const cv::Mat& current, const MotionField& motion);
};
