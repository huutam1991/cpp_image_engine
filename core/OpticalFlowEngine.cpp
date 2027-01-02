#include "OpticalFlowEngine.hpp"

#include <opencv2/imgproc.hpp>
#include <opencv2/video/tracking.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace
{
cv::Mat dense_flow(const cv::Mat& previous, const cv::Mat& current)
{
    cv::Mat flow;
    cv::calcOpticalFlowFarneback(previous, current, flow,
                                0.5, 4, 23, 3, 5, 1.1, 0);
    return flow;
}

double length(const cv::Vec2f& vector)
{
    return std::hypot(vector[0], vector[1]);
}
}

MotionField OpticalFlowEngine::analyze(const cv::Mat& previous, const cv::Mat& current)
{
    if (previous.empty() || current.empty() ||
        previous.type() != CV_8UC3 || current.type() != CV_8UC3 ||
        previous.size() != current.size())
    {
        throw std::invalid_argument("Optical flow requires equal-size BGR images.");
    }

    cv::Mat previous_gray;
    cv::Mat current_gray;
    cv::cvtColor(previous, previous_gray, cv::COLOR_BGR2GRAY);
    cv::cvtColor(current, current_gray, cv::COLOR_BGR2GRAY);

    const cv::Mat forward = dense_flow(previous_gray, current_gray);
    const cv::Mat backward = dense_flow(current_gray, previous_gray);
    return from_flows(previous, current, forward, backward);
}

MotionField OpticalFlowEngine::from_flows(const cv::Mat& previous, const cv::Mat& current,
                                         const cv::Mat& forward, const cv::Mat& backward)
{
    if (previous.empty() || current.empty() ||
        previous.size() != current.size() || previous.type() != CV_8UC3 ||
        current.type() != CV_8UC3 || forward.type() != CV_32FC2 ||
        backward.type() != CV_32FC2 || forward.size() != current.size() ||
        backward.size() != current.size())
    {
        throw std::invalid_argument("Bidirectional flow has invalid dimensions or type.");
    }
    cv::Mat current_gray;
    cv::cvtColor(current, current_gray, cv::COLOR_BGR2GRAY);
    MotionField motion;
    motion.backward = backward.clone();
    motion.sample_map.create(current.size(), CV_32FC2);
    motion.valid_mask = cv::Mat::zeros(current.size(), CV_8UC1);

    for (int y = 0; y < current.rows; ++y)
    {
        const auto* backward = motion.backward.ptr<cv::Vec2f>(y);
        auto* map = motion.sample_map.ptr<cv::Vec2f>(y);
        auto* valid = motion.valid_mask.ptr<unsigned char>(y);

        for (int x = 0; x < current.cols; ++x)
        {
            const float px = static_cast<float>(x) + backward[x][0];
            const float py = static_cast<float>(y) + backward[x][1];

            if (std::isfinite(px) && std::isfinite(py) &&
                px >= 0.0f && py >= 0.0f &&
                px < static_cast<float>(current.cols - 1) &&
                py < static_cast<float>(current.rows - 1))
            {
                map[x] = cv::Vec2f(px, py);
                valid[x] = 255;
            }
            else
            {
                map[x] = cv::Vec2f(-1.0f, -1.0f);
            }
        }
    }

    // Sample forward flow at the previous-image location reached by backward flow.
    cv::Mat forward_at_previous;
    cv::remap(forward, forward_at_previous, motion.sample_map, cv::Mat(),
              cv::INTER_LINEAR, cv::BORDER_CONSTANT, cv::Scalar(0, 0));

    for (int y = 0; y < current.rows; ++y)
    {
        auto* valid = motion.valid_mask.ptr<unsigned char>(y);
        const auto* backward = motion.backward.ptr<cv::Vec2f>(y);
        const auto* sampled = forward_at_previous.ptr<cv::Vec2f>(y);

        for (int x = 0; x < current.cols; ++x)
        {
            if (valid[x] == 0)
            {
                continue;
            }

            const double error = length(backward[x] + sampled[x]);
            const double tolerance = 1.0 + 0.05 * length(backward[x]);

            if (!std::isfinite(error) || error > tolerance)
            {
                valid[x] = 0;
            }
        }
    }

    // Broad texture support. Flat regions are useful for color residuals,
    // but do not provide strong evidence about the actual motion vector.
    cv::Mat gx;
    cv::Mat gy;
    cv::Mat gradient;
    cv::Sobel(current_gray, gx, CV_32F, 1, 0, 3);
    cv::Sobel(current_gray, gy, CV_32F, 0, 1, 3);
    cv::magnitude(gx, gy, gradient);
    cv::blur(gradient, gradient, cv::Size(7, 7));
    cv::compare(gradient, cv::Scalar(12.0), motion.texture_mask, cv::CMP_GT);

    return motion;
}

cv::Mat OpticalFlowEngine::warp_previous(const cv::Mat& previous, const MotionField& motion)
{
    cv::Mat result;
    cv::remap(previous, result, motion.sample_map, cv::Mat(),
              cv::INTER_LINEAR, cv::BORDER_CONSTANT, cv::Scalar(0, 0, 0));

    // Do not fill invalid regions with invented image content.
    result.setTo(cv::Scalar(0, 0, 0), motion.valid_mask == 0);
    return result;
}

cv::Mat OpticalFlowEngine::draw_motion(const cv::Mat& current, const MotionField& motion)
{
    cv::Mat result = current.clone();
    const int step = std::max(12, std::max(current.cols, current.rows) / 26);

    // Arrows visualize previous -> current direction at sampled current pixels.
    // Scale is deliberately exaggerated 3x to make small motions visible.
    for (int y = step / 2; y < current.rows; y += step)
    {
        for (int x = step / 2; x < current.cols; x += step)
        {
            if (motion.valid_mask.at<unsigned char>(y, x) == 0 ||
                motion.texture_mask.at<unsigned char>(y, x) == 0)
            {
                continue;
            }

            const cv::Vec2f vector = motion.backward.at<cv::Vec2f>(y, x);
            const double magnitude = length(vector);

            if (magnitude < 0.2 || !std::isfinite(magnitude))
            {
                continue;
            }

            const double scale = std::min(3.0, 50.0 / magnitude);
            const cv::Point end(x, y);
            const cv::Point start(cvRound(x + vector[0] * scale),
                                  cvRound(y + vector[1] * scale));
            cv::arrowedLine(result, start, end, cv::Scalar(20, 245, 255),
                            1, cv::LINE_AA, 0, 0.25);
        }
    }

    return result;
}
