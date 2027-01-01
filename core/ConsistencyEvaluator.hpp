#pragma once

#include "OpticalFlowEngine.hpp"

#include <opencv2/core.hpp>

#include <optional>
#include <string>

struct ConsistencyResult
{
    double warp_coverage = 0.0;
    double motion_coverage = 0.0;
    std::optional<double> source_motion_px;
    std::optional<double> generated_motion_px;
    std::optional<double> motion_error_px;
    std::optional<double> horizontal_drift_px;
    std::optional<double> vertical_drift_px;
    std::optional<double> source_residual;
    std::optional<double> generated_residual;
    std::optional<double> excess_residual;
    std::optional<double> score;
    std::string status = "uncertain";
    cv::Mat prediction;
    cv::Mat heatmap;
};

class ConsistencyEvaluator
{
public:
    static ConsistencyResult evaluate(const cv::Mat& source_previous,
                                      const cv::Mat& source_current,
                                      const cv::Mat& generated_previous,
                                      const cv::Mat& generated_current,
                                      const MotionField& source_motion,
                                      const MotionField& generated_motion,
                                      double min_score);
};
