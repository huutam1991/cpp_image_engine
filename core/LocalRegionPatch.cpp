#include "LocalRegionPatch.hpp"

#include <algorithm>
#include <stdexcept>
#include <cmath>
#include <limits>

cv::Point LocalRegionPatch::align(const cv::Mat& base, const cv::Mat& donor, const cv::Rect& region)
{
    // Small translations only, based on unchanged context OUTSIDE the ROI.
    // Reject weak/ambiguous matches rather than forcing a shifted patch.
    const int radius = std::clamp(cvRound(std::max(base.cols, base.rows) * 0.004), 2, 8);
    const int band = std::max(6, radius * 2);
    const cv::Rect context(region.x - band, region.y - band,
        region.width + 2 * band, region.height + 2 * band);
    const cv::Rect safe(radius, radius, base.cols - radius * 2, base.rows - radius * 2);
    if (base.type() != CV_8UC3 || donor.type() != base.type() || donor.size() != base.size() ||
        safe.width <= 0 || safe.height <= 0 || (context & safe) != context)
    {
        return {};
    }
    auto cost = [&](int dx, int dy)
    {
        double sum = 0;
        int samples = 0;
        for (int y = context.y; y < context.y + context.height; y += 2)
        {
            const auto* a = base.ptr<cv::Vec3b>(y);
            const auto* b = donor.ptr<cv::Vec3b>(y + dy);
            for (int x = context.x; x < context.x + context.width; x += 2)
            {
                if (region.contains({x, y}))
                {
                    continue;
                }
                for (int c = 0; c < 3; ++c)
                {
                    sum += std::abs(static_cast<int>(a[x][c]) - static_cast<int>(b[x + dx][c]));
                }
                ++samples;
            }
        }
        return samples ? sum / (3.0 * samples) : std::numeric_limits<double>::infinity();
    };
    const double original = cost(0, 0);
    double best = original;
    cv::Point offset;
    for (int dy = -radius; dy <= radius; ++dy)
    {
        for (int dx = -radius; dx <= radius; ++dx)
        {
            const double score = cost(dx, dy);
            if (score < best)
            {
                best = score;
                offset = {dx, dy};
            }
        }
    }
    return original - best >= 2.0 && best <= 0.85 * original ? offset : cv::Point{};
}

void LocalRegionPatch::replace(cv::Mat& base, const cv::Mat& donor, const cv::Rect& region,
    cv::Point offset)
{
    if (base.empty() || donor.size() != base.size() || base.type() != CV_8UC3 ||
        donor.type() != base.type() || region.width < 4 || region.height < 4 ||
        region.x < 0 || region.y < 0 || region.x > base.cols - region.width ||
        region.y > base.rows - region.height ||
        offset.x < -region.x || offset.y < -region.y ||
        offset.x > base.cols - region.width - region.x ||
        offset.y > base.rows - region.height - region.y)
    {
        throw std::invalid_argument("Invalid donor image or region bounds.");
    }
    const int feather = std::clamp(std::min(region.width, region.height) / 8, 1, 5);
    for (int y = 0; y < region.height; ++y)
    {
        auto* target = base.ptr<cv::Vec3b>(region.y + y);
        const auto* source = donor.ptr<cv::Vec3b>(region.y + y + offset.y);
        for (int x = 0; x < region.width; ++x)
        {
            const int distance = std::min({x, y, region.width - 1 - x, region.height - 1 - y});
            const float alpha = std::min(1.0f, static_cast<float>(distance) / feather);
            auto& pixel = target[region.x + x];
            const auto& replacement = source[region.x + x + offset.x];
            if (alpha >= 1.0f)
            {
                pixel = replacement;
            }
            else if (alpha > 0.0f)
            {
                for (int c = 0; c < 3; ++c)
                {
                    pixel[c] = cv::saturate_cast<unsigned char>((1.0f - alpha) * pixel[c] + alpha * replacement[c]);
                }
            }
        }
    }
}
