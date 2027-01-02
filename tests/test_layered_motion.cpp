#include "MotionPropagationEngine.hpp"

#include <cassert>
#include <iostream>
#include <opencv2/imgproc.hpp>

int main()
{
    const cv::Size size(160, 96);
    cv::Mat source(size, CV_8UC3, cv::Scalar(90, 90, 90));
    cv::Mat current = source.clone();
    const cv::Rect old_person(20, 30, 25, 45), new_person(48, 30, 25, 45);
    source(old_person).setTo(cv::Scalar(10, 20, 230));
    current(new_person).setTo(cv::Scalar(10, 20, 230));
    cv::Mat artwork(size, CV_8UC3, cv::Scalar(220, 200, 170));
    artwork(old_person).setTo(cv::Scalar(5, 20, 200));
    MotionLayerFrame anchor, target;
    anchor.foreground = cv::Mat::zeros(size, CV_8UC1);
    anchor.foreground(old_person).setTo(255);
    anchor.cartoon = anchor.foreground.clone();
    anchor.cartoon(cv::Rect(18, 30, 2, 45)).setTo(255);
    anchor.guard = anchor.cartoon.clone();
    target.foreground = cv::Mat::zeros(size, CV_8UC1);
    target.foreground(new_person).setTo(255);
    target.guard = target.foreground.clone();
    MotionLayerInput layers{anchor, anchor, target};
    const auto zero_flow = [](const cv::Mat&, const cv::Mat& current)
    {
        MotionField motion;
        motion.backward = cv::Mat::zeros(current.size(), CV_32FC2);
        motion.valid_mask = cv::Mat(current.size(), CV_8UC1, cv::Scalar(255));
        motion.texture_mask = motion.valid_mask.clone();
        return motion;
    };
    const cv::Mat confidence(size, CV_8UC1, cv::Scalar(255));
    const auto result = MotionPropagationEngine::propagate(source, artwork, current,
        source, artwork, confidence, zero_flow, true, &layers);
    assert(result.camera_supported);
    assert(result.layer_conflict > 0.05);
    assert(cv::countNonZero(result.background_mask(old_person)) == 0);
    assert(cv::countNonZero(result.background_mask(new_person)) == 0);
    assert(result.background_mask.at<unsigned char>(40, 18) == 0);
    assert(result.background_mask.at<unsigned char>(10, 100) == 255);
    assert(cv::norm(result.image, artwork, cv::NORM_INF, result.background_mask) == 0.0);
    std::cout << "PASS: semantic conflict, protected silhouettes and exact background copy\n";
}
