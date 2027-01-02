#include "EbSynthEngine.hpp"
#include "RaftWorker.hpp"

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <iostream>
#include <spawn.h>
#include <stdexcept>
#include <sys/wait.h>
#include <thread>
#include <vector>

extern char** environ;
namespace fs = std::filesystem;

namespace
{
void save(const fs::path& path, const cv::Mat& image)
{
    if (!cv::imwrite(path.string(), image, {cv::IMWRITE_PNG_COMPRESSION, 1}))
    {
        throw std::runtime_error("Cannot save EbSynth guide: " + path.string());
    }
}

cv::Mat resize(const cv::Mat& image, cv::Size size)
{
    cv::Mat out;
    cv::resize(image, out, size, 0, 0, cv::INTER_LINEAR);
    return out;
}

cv::Mat position_guide(cv::Size size)
{
    cv::Mat guide(size, CV_8UC3);
    for (int y = 0; y < size.height; ++y)
    {
        for (int x = 0; x < size.width; ++x)
        {
            guide.at<cv::Vec3b>(y, x) = cv::Vec3b(
                0, cv::saturate_cast<unsigned char>(255.0 * y / std::max(1, size.height - 1)),
                cv::saturate_cast<unsigned char>(255.0 * x / std::max(1, size.width - 1)));
        }
    }
    return guide;
}

cv::Mat mapped_position(const cv::Mat& source_position, const cv::Mat& flow)
{
    cv::Mat scaled, map(source_position.size(), CV_32FC2);
    cv::resize(flow, scaled, source_position.size(), 0, 0, cv::INTER_LINEAR);
    for (int y = 0; y < map.rows; ++y)
    {
        for (int x = 0; x < map.cols; ++x)
        {
            const auto f = scaled.at<cv::Vec2f>(y, x);
            const float sx = std::isfinite(f[0]) ? x + f[0] * map.cols / flow.cols : x;
            const float sy = std::isfinite(f[1]) ? y + f[1] * map.rows / flow.rows : y;
            map.at<cv::Vec2f>(y, x) = cv::Vec2f(
                std::clamp(sx, 0.0f, static_cast<float>(map.cols - 1)),
                std::clamp(sy, 0.0f, static_cast<float>(map.rows - 1)));
        }
    }
    cv::Mat target;
    cv::remap(source_position, target, map, cv::Mat(), cv::INTER_LINEAR, cv::BORDER_REPLICATE);
    return target;
}

cv::Mat edges(const cv::Mat& image)
{
    cv::Mat grey, gx, gy, magnitude, out;
    cv::cvtColor(image, grey, cv::COLOR_BGR2GRAY);
    cv::Sobel(grey, gx, CV_32F, 1, 0, 3);
    cv::Sobel(grey, gy, CV_32F, 0, 1, 3);
    cv::magnitude(gx, gy, magnitude);
    magnitude.convertTo(out, CV_8UC1, 0.25);
    return out;
}

void execute(std::vector<std::string> arguments)
{
    std::vector<char*> argv;
    argv.reserve(arguments.size() + 1);
    for (auto& s : arguments)
    {
        argv.push_back(s.data());
    }
    argv.push_back(nullptr);
    pid_t pid = -1;
    const int spawn = posix_spawn(&pid, argv.front(), nullptr, nullptr, argv.data(), environ);
    if (spawn)
    {
        throw std::runtime_error("Cannot launch EbSynth: error " + std::to_string(spawn));
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(10);
    int status = 0;
    for (;;)
    {
        const pid_t done = waitpid(pid, &status, WNOHANG);
        if (done == pid)
        {
            if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
            {
                throw std::runtime_error("EbSynth failed. Check worker log.");
            }
            return;
        }
        if (done < 0 && errno != EINTR)
        {
            throw std::runtime_error("Could not wait for EbSynth.");
        }
        if (std::chrono::steady_clock::now() >= deadline)
        {
            kill(pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
            {
            }
            throw std::runtime_error("EbSynth timed out after 10 minutes.");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}
}

void EbSynthEngine::repair(const cv::Mat& anchor_source, const cv::Mat& anchor_cartoon,
                           const cv::Mat& current_source, PropagationResult& result,
                           const fs::path& work_directory)
{
    if (result.repair_mask.empty() || cv::countNonZero(result.repair_mask) < 48)
    {
        return;
    }

    // CPU synthesis cost is bounded. 1024px output is synthesized natively;
    // HD outputs upscale only the repaired patch, never the locked pixels.
    const double scale = std::min(1.0, 1024.0 / std::max(anchor_cartoon.cols, anchor_cartoon.rows));
    const cv::Size size(std::max(8, cvRound(anchor_cartoon.cols * scale)),
                        std::max(8, cvRound(anchor_cartoon.rows * scale)));
    if (std::min(size.width, size.height) < 16)
    {
        throw std::runtime_error("EbSynth requires both synthesis axes >= 16 pixels.");
    }
    if (fs::exists(work_directory) || !fs::create_directory(work_directory))
    {
        throw std::runtime_error("EbSynth work directory must be new.");
    }

    try
    {
        const auto style = work_directory / "style.png";
        const auto src = work_directory / "source.png";
        const auto dst = work_directory / "target.png";
        const auto src_pos = work_directory / "source_pos.png";
        const auto dst_pos = work_directory / "target_pos.png";
        const auto src_edge = work_directory / "source_edge.png";
        const auto dst_edge = work_directory / "target_edge.png";
        const auto output = work_directory / "synthesized.png";
        const auto source = resize(anchor_source, size);
        const auto target = resize(current_source, size);
        const auto positional = position_guide(size);
        save(style, resize(anchor_cartoon, size));
        save(src, source);
        save(dst, target);
        save(src_pos, positional);
        save(dst_pos, mapped_position(positional, result.anchor_flow));
        save(src_edge, edges(source));
        save(dst_edge, edges(target));

        int levels = 1;
        int axis = std::min(size.width, size.height);
        while (axis >= 32 && levels < 5)
        {
            axis /= 2;
            ++levels;
        }
        std::cout << "EbSynth: reconstructing " << cv::countNonZero(result.repair_mask)
                  << " risky analysis pixels, locked background excluded.\n";
        execute({
            RaftWorker::ebsynth_path().string(),
            "-style", style.string(),
            "-guide", src.string(), dst.string(), "-weight", "6.0",
            "-guide", src_pos.string(), dst_pos.string(), "-weight", "0.65",
            "-guide", src_edge.string(), dst_edge.string(), "-weight", "0.5",
            "-patchsize", "5", "-pyramidlevels", std::to_string(levels),
            "-searchvoteiters", "4", "-patchmatchiters", "4",
            "-backend", "cpu", "-output", output.string()
        });
        const auto synthesized = cv::imread(output.string(), cv::IMREAD_COLOR);
        if (synthesized.empty() || synthesized.size() != size)
        {
            throw std::runtime_error("Invalid EbSynth output image.");
        }

        const auto full = resize(synthesized, result.image.size());
        cv::Mat alpha, hard, locked;
        cv::resize(result.repair_mask, hard, result.image.size(), 0, 0, cv::INTER_NEAREST);
        cv::resize(result.background_mask, locked, result.image.size(), 0, 0, cv::INTER_NEAREST);
        cv::GaussianBlur(hard, alpha, cv::Size(7, 7), 1.3);
        // Full replacement inside the mask; blend only the boundary.
        cv::Mat interior;
        cv::erode(hard, interior, cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(5, 5)));
        alpha.setTo(cv::Scalar(255), interior);
        alpha.setTo(cv::Scalar(0), locked);
        // No blending outside the actual risky area or in locked background.
        alpha.setTo(cv::Scalar(0), hard == 0);
        for (int y = 0; y < result.image.rows; ++y)
        {
            for (int x = 0; x < result.image.cols; ++x)
            {
                const float a = alpha.at<unsigned char>(y, x) / 255.0f;
                if (a == 0.0f)
                {
                    continue;
                }
                auto& pixel = result.image.at<cv::Vec3b>(y, x);
                const auto other = full.at<cv::Vec3b>(y, x);
                for (int c = 0; c < 3; ++c)
                {
                    pixel[c] = cv::saturate_cast<unsigned char>((1.0f - a) * pixel[c] + a * other[c]);
                }
            }
        }
        result.ebsynth_applied = true;
        result.synthesis_fraction = static_cast<double>(cv::countNonZero(alpha)) / alpha.total();
        // Synthesized pixels are not evidence of a genuine correspondence.
        // Do not promote propagation confidence or claim improved accuracy.
    }
    catch (...)
    {
        // Preserve the generated guides for debugging if synthesis fails.
        throw;
    }
    fs::remove_all(work_directory);
}
