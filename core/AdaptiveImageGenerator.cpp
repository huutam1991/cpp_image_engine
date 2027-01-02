#include "AdaptiveImageGenerator.hpp"
#include "MotionPropagationEngine.hpp"
#include "BatchImageGenerator.hpp"
#include "SceneDetector.hpp"
#include "TemporalConsistencyEngine.hpp"
#include "EbSynthEngine.hpp"
#include "RaftWorker.hpp"

#include <nlohmann/json.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace
{
void reject_link(const fs::path& path)
{
    if (fs::is_symlink(fs::symlink_status(path)))
    {
        throw std::runtime_error("Symbolic link not allowed: " + path.string());
    }
}

bool regular(const fs::path& path)
{
    reject_link(path);
    return fs::is_regular_file(path);
}

cv::Mat load(const fs::path& path)
{
    if (!regular(path))
    {
        throw std::runtime_error("Missing frame: " + path.string());
    }
    auto image = cv::imread(path.string(), cv::IMREAD_COLOR);
    if (image.empty())
    {
        throw std::runtime_error("Cannot decode: " + path.string());
    }
    return image;
}

void write_report(const fs::path& path, const Json& report)
{
    const auto temp = path.parent_path() / "report.tmp";
    reject_link(temp);
    reject_link(path);
    std::ofstream out(temp, std::ios::trunc);
    out << report.dump() << '\n';
    out.close();
    if (!out)
    {
        throw std::runtime_error("Cannot write propagation report.");
    }
    fs::rename(temp, path);
}

cv::Size analysis_size(cv::Size size, int edge)
{
    const double scale = static_cast<double>(edge) / std::max(size.width, size.height);
    return cv::Size(std::max(8, cvRound(size.width * scale)),
                    std::max(8, cvRound(size.height * scale)));
}

cv::Mat resize_source(const cv::Mat& raw, cv::Size size)
{
    cv::Mat resized;
    cv::resize(raw, resized, size, 0, 0, cv::INTER_AREA);
    return resized;
}

void save_png(const fs::path& path, const cv::Mat& image)
{
    const auto temp = path.parent_path() / ".propagation" / "frame.tmp.png";
    if (!cv::imwrite(temp.string(), image, {cv::IMWRITE_PNG_COMPRESSION, 3}))
    {
        throw std::runtime_error("Cannot save frame: " + path.string());
    }
    fs::rename(temp, path);
}

void update_count(Json& report, const char* key)
{
    report[key] = report.at(key).get<std::size_t>() + 1;
}
}

fs::path AdaptiveImageGenerator::report_path(const fs::path& output)
{
    const auto folder = output / ".propagation";
    reject_link(output);
    reject_link(folder);
    reject_link(folder / "report.json");
    return folder / "report.json";
}

int AdaptiveImageGenerator::run(const fs::path& input, const fs::path& baseline,
                                const fs::path& output, std::size_t max_frames,
                                int long_edge, int analysis_edge, double min_coverage,
                                std::size_t max_flux_calls, const std::string& prompt,
                                const std::string& motion_mode)
{
    const bool learned = motion_mode == "raft" || motion_mode == "raft_ebsynth";
    const bool synthesize = motion_mode == "raft_ebsynth";
    if ((!learned && motion_mode != "farneback") || (learned && analysis_edge > 768))
    {
        throw std::invalid_argument("Motion mode must be farneback, raft or raft_ebsynth; RAFT edge <= 768.");
    }
    if (learned)
    {
        RaftWorker::check_installation(synthesize);
    }
    if (max_frames > 50000 || long_edge < 128 || long_edge > 2048 || long_edge % 32 ||
        analysis_edge < 160 || analysis_edge > 1280 || !std::isfinite(min_coverage) ||
        min_coverage < 0 || min_coverage > 1 || max_flux_calls > 50)
    {
        throw std::invalid_argument("Invalid propagation options.");
    }
    reject_link(input);
    reject_link(output);
    const bool reuse = baseline != "-";
    if (reuse)
    {
        reject_link(baseline);
        if (!fs::is_directory(baseline))
        {
            throw std::invalid_argument("Keyframe project does not exist.");
        }
    }
    if (!fs::is_directory(input) || fs::exists(output))
    {
        throw std::invalid_argument("Choose an existing input and a NEW output directory.");
    }
    // Reject outputs nested in either input project.
    const auto target = fs::weakly_canonical(output);
    const auto source = fs::canonical(input);
    const auto target_string = target.generic_string() + "/";
    const auto nested = [&](const fs::path& root)
    {
        return target_string.starts_with(fs::canonical(root).generic_string() + "/");
    };
    if (nested(source) || (reuse && nested(baseline)))
    {
        throw std::invalid_argument("Output must be outside source and keyframe projects.");
    }

    // Read provenance when the original batch metadata is available.
    std::string actual_prompt = prompt;
    if (reuse && regular(baseline / ".batch_config.txt"))
    {
        std::ifstream config(baseline / ".batch_config.txt");
        std::string line;
        while (std::getline(config, line))
        {
            if (line.starts_with("source="))
            {
                std::istringstream value(line.substr(7));
                std::string recorded;
                if (value >> std::quoted(recorded))
                {
                    if (fs::weakly_canonical(recorded) != source)
                    {
                        throw std::runtime_error("Keyframe project belongs to another source.");
                    }
                }
            }
            if (actual_prompt.empty() && line.starts_with("prompt="))
            {
                std::istringstream value(line.substr(7));
                value >> std::quoted(actual_prompt);
            }
        }
    }
    if (actual_prompt.empty())
    {
        actual_prompt = BatchImageGenerator::default_prompt();
    }

    const auto frames = SceneDetector::list_frames(input);
    if (frames.empty() || !regular(input / "scenes.csv"))
    {
        throw std::runtime_error("Extract frames and run scene detection first.");
    }
    const auto scenes = SceneDetector::read_manifest(input / "scenes.csv", frames.size());
    const auto count = max_frames == 0 ? frames.size() : std::min(max_frames, frames.size());
    if (count > 50000)
    {
        throw std::runtime_error("Limit one propagation run to 50,000 frames.");
    }

    std::size_t needed = 0;
    for (const auto& scene : scenes)
    {
        if (scene.first_frame >= count)
        {
            break;
        }
        if (!reuse || !regular(baseline / frames[scene.first_frame].filename()))
        {
            ++needed;
        }
    }
    if (needed > max_flux_calls)
    {
        throw std::runtime_error("Not enough FLUX budget for scene starts: need " +
                                 std::to_string(needed) + " new keyframes.");
    }

    if (!fs::create_directory(output))
    {
        throw std::runtime_error("Output directory already exists or cannot be created.");
    }
    fs::create_directory(output / ".propagation");
    const auto path = report_path(output);
    Json report{
        {"input_project", source.filename().string()},
        {"baseline_project", reuse ? fs::canonical(baseline).filename().string() : ""},
        {"output_project", target.filename().string()},
        {"total_frames", count}, {"processed_frames", 0},
        {"flux_calls", 0}, {"reused_keyframes", 0}, {"new_keyframes", 0},
        {"propagated_frames", 0}, {"review", 0},
        {"min_coverage", min_coverage}, {"analysis_edge", analysis_edge},
        {"generation_prompt", actual_prompt},
        {"motion_mode", motion_mode}, {"raft_device", learned ? Json(RaftWorker::device()) : Json(nullptr)},
        {"raft_pair_calls", 0}, {"ebsynth_calls", 0}, {"ebsynth_seconds", 0.0},
        {"generation_seconds", 0.0},
        {"phase", "propagating"}, {"complete", false}, {"rows", Json::array()}
    };
    write_report(path, report);
    std::cout << "Propagated 0/" << count << " frames; " << needed
              << " new scene anchors required.\n";

    try
    {
        using Clock = std::chrono::steady_clock;
        const auto started = Clock::now();
        RaftWorker raft;
        MotionPropagationEngine::FlowAnalyzer analyzer;
        if (learned)
        {
            analyzer = [&](const cv::Mat& from, const cv::Mat& to)
            {
                const auto a = from.isContinuous() ? from : from.clone();
                const auto b = to.isContinuous() ? to : to.clone();
                std::vector<float> forward, backward;
                raft.calculate(a.cols, a.rows, a.data, b.data, forward, backward);
                const cv::Mat f(a.size(), CV_32FC2, forward.data());
                const cv::Mat r(a.size(), CV_32FC2, backward.data());
                update_count(report, "raft_pair_calls");
                return OpticalFlowEngine::from_flows(a, b, f, r);
            };
        }
        cv::Size source_size, render_size, small_size;
        cv::Mat anchor_source, anchor_cartoon, previous_source, previous_cartoon, previous_mask;
        std::size_t scene_id = 0;
        for (std::size_t i = 0; i < count; ++i)
        {
            while (i > scenes.at(scene_id).last_frame)
            {
                ++scene_id;
            }
            const auto& scene = scenes.at(scene_id);
            const auto raw = load(frames[i]);
            if (i == 0)
            {
                source_size = raw.size();
                small_size = analysis_size(source_size, analysis_edge);
            }
            if (raw.size() != source_size)
            {
                throw std::runtime_error("Input frame dimensions changed.");
            }
            const auto current = resize_source(raw, small_size);
            PropagationResult result;
            std::string method;
            const auto destination = output / frames[i].filename();

            if (i == scene.first_frame)
            {
                const auto existing = baseline / frames[i].filename();
                if (reuse && regular(existing))
                {
                    anchor_cartoon = load(existing);
                    method = "reused_keyframe";
                    update_count(report, "reused_keyframes");
                }
                else
                {
                    // Close the RAFT GPU worker before FLUX to avoid competing
                    // for the RTX 3060's 6 GiB VRAM. It restarts lazily afterwards.
                    raft.stop();
                    const auto candidate = output / ".propagation" / "keyframe.png";
                    update_count(report, "flux_calls");
                    write_report(path, report);
                    if (BatchImageGenerator::generate_single(frames[i], candidate,
                            actual_prompt, long_edge, 1) != 0)
                    {
                        throw std::runtime_error("FLUX keyframe generation failed.");
                    }
                    anchor_cartoon = load(candidate);
                    fs::remove(candidate);
                    method = "new_keyframe";
                    update_count(report, "new_keyframes");
                }
                if (i == 0)
                {
                    render_size = anchor_cartoon.size();
                    report["width"] = render_size.width;
                    report["height"] = render_size.height;
                }
                if (anchor_cartoon.size() != render_size)
                {
                    throw std::runtime_error("Scene keyframes have different resolutions. Use matching long edge.");
                }
                const double ratio = (static_cast<double>(render_size.width) / render_size.height) /
                    (static_cast<double>(source_size.width) / source_size.height);
                if (std::abs(ratio - 1.0) > 0.035)
                {
                    throw std::runtime_error("Keyframe aspect ratio differs too much from source.");
                }
                anchor_source = current;
                result.image = anchor_cartoon.clone();
                result.confidence = cv::Mat(small_size, CV_8UC1, cv::Scalar(255));
                result.coverage = result.anchor_coverage = 1.0;
            }
            else
            {
                result = MotionPropagationEngine::propagate(anchor_source, anchor_cartoon,
                             current, previous_source, previous_cartoon, previous_mask,
                             analyzer, synthesize);
                method = "propagated";
                if (synthesize)
                {
                    const auto synthesis_start = Clock::now();
                    EbSynthEngine::repair(anchor_source, anchor_cartoon, current, result,
                                          output / ".propagation" / "ebsynth_work");
                    if (result.ebsynth_applied)
                    {
                        method = "ebsynth_repair";
                        update_count(report, "ebsynth_calls");
                        report["ebsynth_seconds"] = report.at("ebsynth_seconds").get<double>() +
                            std::chrono::duration<double>(Clock::now() - synthesis_start).count();
                    }
                }
                update_count(report, "propagated_frames");
            }

            // Patch synthesis is an estimate, not proof of geometry. Always
            // expose reconstructed frames for human review.
            const bool review = result.coverage < min_coverage || result.ebsynth_applied;
            if (review)
            {
                update_count(report, "review");
            }
            save_png(destination, result.image);
            report["rows"].push_back({
                {"frame", i}, {"name", frames[i].filename().string()}, {"scene", scene_id},
                {"anchor_frame", scene.first_frame}, {"method", method},
                {"coverage", result.coverage}, {"anchor_coverage", result.anchor_coverage},
                {"history_coverage", result.history_coverage}, {"background_lock", result.background_lock},
                {"camera_dx", result.camera_supported ? Json(result.camera_dx) : Json(nullptr)},
                {"camera_dy", result.camera_supported ? Json(result.camera_dy) : Json(nullptr)},
                {"ebsynth_applied", result.ebsynth_applied},
                {"synthesis_fraction", result.synthesis_fraction},
                {"status", review ? "review" : "pass"}
            });
            report["processed_frames"] = i + 1;
            report["generation_seconds"] = std::chrono::duration<double>(Clock::now() - started).count();
            previous_source = current;
            previous_cartoon = result.image;
            previous_mask = result.confidence;
            if (i < 24 || (i + 1) % 10 == 0 || i + 1 == count)
            {
                write_report(path, report);
            }
            std::cout << "Propagated " << i + 1 << "/" << count << " frames | "
                      << method << " | coverage " << result.coverage * 100.0 << "%\n";
        }

        raft.stop();
        report["phase"] = "checking";
        write_report(path, report);
        if (TemporalConsistencyEngine::run(input, output, 0, analysis_edge, 80.0, false) != 0)
        {
            throw std::runtime_error("Consistency check failed.");
        }
        std::ifstream check(TemporalConsistencyEngine::report_directory(input, output) / "report.json");
        Json consistency;
        check >> consistency;
        report["consistency"] = {
            {"mean_score", consistency.at("mean_score")}, {"pass", consistency.at("pass")},
            {"review", consistency.at("review")}, {"uncertain", consistency.at("uncertain")},
            {"matched_frames", consistency.at("matched_frames")}, {"total_pairs", consistency.at("total_pairs")},
            {"analysis_edge", consistency.at("analysis_edge")}, {"threshold", consistency.at("threshold")}
        };
        report["complete"] = true;
        report["phase"] = "completed";
        write_report(path, report);
    }
    catch (const std::exception& error)
    {
        report["phase"] = "failed";
        report["error"] = error.what();
        write_report(path, report);
        throw;
    }
    return 0;
}
