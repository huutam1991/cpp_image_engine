#include "EbSynthEngine.hpp"

#include <opencv2/core.hpp>
#include <cassert>
#include <filesystem>
#include <iostream>
#include <unistd.h>

int main()
{
    // The mock CLI returns the style, so modified vs locked pixels are obvious.
    const cv::Size size(160, 96);
    cv::Mat source(size, CV_8UC3, cv::Scalar(100, 120, 140));
    cv::Mat style(size, CV_8UC3, cv::Scalar(200, 40, 30));
    PropagationResult result;
    result.image = cv::Mat(size, CV_8UC3, cv::Scalar(20, 30, 40));
    result.confidence = cv::Mat(size, CV_8UC1, cv::Scalar(0));
    result.anchor_flow = cv::Mat(size, CV_32FC2, cv::Scalar(0, 0));
    result.repair_mask = cv::Mat::zeros(size, CV_8UC1);
    result.repair_mask(cv::Rect(30, 25, 75, 50)).setTo(cv::Scalar(255));
    result.background_mask = cv::Mat::zeros(size, CV_8UC1);
    result.background_mask(cv::Rect(55, 40, 10, 10)).setTo(cv::Scalar(255));
    const auto before = result.image.clone();
    const auto path = std::filesystem::temp_directory_path() /
        ("ebsynth-mask-test-" + std::to_string(getpid()));
    EbSynthEngine::repair(source, style, source, result, path);
    assert(result.ebsynth_applied);
    assert(result.synthesis_fraction > 0.0);
    assert(cv::norm(result.image(cv::Rect(55, 40, 10, 10)),
                    before(cv::Rect(55, 40, 10, 10)), cv::NORM_INF) == 0);
    assert(cv::norm(result.image(cv::Rect(0, 0, 20, 20)),
                    before(cv::Rect(0, 0, 20, 20)), cv::NORM_INF) == 0);
    assert(cv::norm(result.image(cv::Rect(40, 35, 1, 1)), style(cv::Rect(40, 35, 1, 1)), cv::NORM_INF) == 0);
    assert(cv::countNonZero(result.confidence) == 0);
    assert(!std::filesystem::exists(path));
    std::cout << "PASS: selective repair, unchanged locked background, no false confidence\n";
}
