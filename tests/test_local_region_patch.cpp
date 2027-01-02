#include "LocalRegionPatch.hpp"

#include <opencv2/core.hpp>
#include <iostream>
#include <stdexcept>

namespace
{
void require(bool condition, const char* message)
{
    if (!condition)
    {
        throw std::runtime_error(message);
    }
}
}

int main()
{
    cv::Mat baseline(100, 160, CV_8UC3, cv::Scalar(12, 64, 100));
    const cv::Mat donor(100, 160, CV_8UC3, cv::Scalar(200, 30, 20));
    auto result = baseline.clone();
    const cv::Rect region(35, 25, 62, 50);
    LocalRegionPatch::replace(result, donor, region);
    for (int y = 0; y < baseline.rows; ++y)
    {
        for (int x = 0; x < baseline.cols; ++x)
        {
            if (!region.contains(cv::Point(x, y)))
            {
                require(result.at<cv::Vec3b>(y, x) == baseline.at<cv::Vec3b>(y, x),
                    "Outside pixel changed.");
            }
        }
    }
    require(result.at<cv::Vec3b>(50, 60) == donor.at<cv::Vec3b>(50, 60), "Core did not use donor.");
    require(result.at<cv::Vec3b>(25, 35) == baseline.at<cv::Vec3b>(25, 35), "Boundary changed.");
    bool rejected = false;
    try
    {
        LocalRegionPatch::replace(result, donor, {-1, 10, 40, 40});
    }
    catch (const std::invalid_argument&)
    {
        rejected = true;
    }
    require(rejected, "Out of bounds region was accepted.");
    std::cout << "Local region patch invariants passed.\n";
}
