#pragma once

#include <opencv2/core.hpp>

class LocalRegionPatch
{
public:
    // Donor and base must share coordinates. Feathering happens INSIDE the
    // approved rectangle; outside pixels are never written.
    static cv::Point align(const cv::Mat& base, const cv::Mat& donor, const cv::Rect& region);
    static void replace(cv::Mat& base, const cv::Mat& donor, const cv::Rect& region,
        cv::Point offset = {});
};
