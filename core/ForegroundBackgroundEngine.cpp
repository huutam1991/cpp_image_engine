#include "ForegroundBackgroundEngine.hpp"
#include "AdaptiveImageGenerator.hpp"

#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <regex>
#include <stdexcept>

namespace fs = std::filesystem;
namespace
{
void no_link(const fs::path& path)
{
    if (fs::is_symlink(fs::symlink_status(path)))
    {
        throw std::invalid_argument("Symbolic links are not supported: " + path.string());
    }
}
}

ForegroundBackgroundEngine::ForegroundBackgroundEngine(const SegmentationSettings& settings)
    : settings_(settings)
{
    validate(settings_);
}

void ForegroundBackgroundEngine::validate(const SegmentationSettings& settings)
{
    if (!std::isfinite(settings.threshold) || settings.threshold < 0.10 || settings.threshold > 0.90 ||
        settings.guard_px < 2 || settings.guard_px > 32)
    {
        throw std::invalid_argument("Segmentation threshold must be 0.10..0.90 and guard 2..32 pixels.");
    }
}

int ForegroundBackgroundEngine::run(const fs::path& input, const fs::path& baseline,
    const fs::path& output, std::size_t max_frames, int long_edge, int analysis_edge,
    double min_coverage, std::size_t max_flux_calls, const std::string& prompt,
    const std::string& motion_mode, const AdaptiveKeyframeSettings& adaptive,
    const SegmentationSettings& segmentation)
{
    validate(segmentation);
    AdaptiveKeyframePolicy::validate(adaptive);
    if ((motion_mode != "raft" && motion_mode != "farneback") || analysis_edge > 768)
    {
        throw std::invalid_argument("Layered generation supports RAFT or Farneback with analysis edge <= 768.");
    }
    SegmentationWorker::check_installation();
    return AdaptiveImageGenerator::run(input, baseline, output, max_frames, long_edge,
        analysis_edge, min_coverage, max_flux_calls, prompt, motion_mode, &adaptive, &segmentation);
}

fs::path ForegroundBackgroundEngine::report_path(const fs::path& output)
{
    return AdaptiveImageGenerator::report_path(output, true, true);
}

fs::path ForegroundBackgroundEngine::mask_path(const fs::path& output, const std::string& frame)
{
    static const std::regex pattern(R"(frame_[0-9]{8}\.png)");
    if (!std::regex_match(frame, pattern))
    {
        throw std::invalid_argument("Invalid segmentation preview filename.");
    }
    no_link(output);
    const auto root = output / ".segmentation";
    no_link(root);
    const auto folder = root / "masks";
    no_link(folder);
    const auto path = folder / frame;
    no_link(path);
    return path;
}

cv::Mat ForegroundBackgroundEngine::foreground(const cv::Mat& image)
{
    if (image.empty() || image.type() != CV_8UC3)
    {
        throw std::invalid_argument("Segmentation requires a BGR image.");
    }
    // Cap CPU model input at 640 long edge. Keep the output mask aligned
    // to the original optical-flow grid, including non-square frames.
    const double scale = std::min(1.0, 640.0 / std::max(image.cols, image.rows));
    const cv::Size size(std::max(8, cvRound(image.cols * scale)),
                        std::max(8, cvRound(image.rows * scale)));
    cv::Mat sample;
    cv::resize(image, sample, size, 0, 0, cv::INTER_AREA);
    if (!sample.isContinuous())
    {
        sample = sample.clone();
    }
    std::vector<unsigned char> probability;
    worker_.calculate(sample.cols, sample.rows, sample.data, probability);
    ++calls_;
    cv::Mat scores(size, CV_8UC1, probability.data());
    cv::Mat scaled;
    cv::resize(scores, scaled, image.size(), 0, 0, cv::INTER_LINEAR);
    cv::Mat result;
    cv::compare(scaled, cv::Scalar(settings_.threshold * 255.0), result, cv::CMP_GE);
    return result;
}

cv::Mat ForegroundBackgroundEngine::guard(const cv::Mat& source, const cv::Mat& cartoon) const
{
    if (source.empty() || source.type() != CV_8UC1 ||
        (!cartoon.empty() && (cartoon.type() != CV_8UC1 || cartoon.size() != source.size())))
    {
        throw std::invalid_argument("Invalid foreground masks for layer guard.");
    }
    cv::Mat result = source.clone();
    if (!cartoon.empty())
    {
        cv::bitwise_or(result, cartoon, result);
    }
    const int radius = std::max(1, cvRound(settings_.guard_px *
        std::max(source.cols, source.rows) / 640.0));
    cv::dilate(result, result, cv::getStructuringElement(cv::MORPH_ELLIPSE,
        cv::Size(radius * 2 + 1, radius * 2 + 1)));
    return result;
}

double ForegroundBackgroundEngine::fraction(const cv::Mat& mask)
{
    return mask.empty() ? 0.0 : static_cast<double>(cv::countNonZero(mask)) / mask.total();
}

void ForegroundBackgroundEngine::write_preview(const fs::path& file, const cv::Mat& source,
    const cv::Mat& foreground, const cv::Mat& guard, const cv::Mat& locked)
{
    cv::Mat result = source.clone();
    for (int y = 0; y < result.rows; ++y)
    {
        for (int x = 0; x < result.cols; ++x)
        {
            cv::Vec3b color;
            if (foreground.at<unsigned char>(y, x))
            {
                color = cv::Vec3b(60, 220, 80);
            }
            else if (guard.at<unsigned char>(y, x))
            {
                color = cv::Vec3b(30, 175, 255);
            }
            else if (!locked.empty() && locked.at<unsigned char>(y, x))
            {
                color = cv::Vec3b(255, 170, 40);
            }
            else
            {
                continue;
            }
            auto& pixel = result.at<cv::Vec3b>(y, x);
            for (int c = 0; c < 3; ++c)
            {
                pixel[c] = cv::saturate_cast<unsigned char>(0.55f * pixel[c] + 0.45f * color[c]);
            }
        }
    }
    if (!cv::imwrite(file.string(), result, {cv::IMWRITE_PNG_COMPRESSION, 3}))
    {
        throw std::runtime_error("Cannot save segmentation preview.");
    }
}
