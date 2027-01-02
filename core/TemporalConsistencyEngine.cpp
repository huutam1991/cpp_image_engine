#include "TemporalConsistencyEngine.hpp"
#include "OpticalFlowEngine.hpp"
#include "ConsistencyEvaluator.hpp"
#include "SceneDetector.hpp"
#include "SharedGeneration.hpp"
#include "FixedFrameReport.hpp"

#include <nlohmann/json.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
#include <utility>
#include <unistd.h>

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace
{
constexpr std::size_t MAX_PAIRS = 50000;

void reject_symlink(const fs::path& path)
{
    if (fs::is_symlink(fs::symlink_status(path)))
    {
        throw std::invalid_argument("Symbolic links are not supported: " + path.string());
    }
}

bool safe_regular_file(const fs::path& path)
{
    return !fs::is_symlink(fs::symlink_status(path)) && fs::is_regular_file(path);
}

Json optional_number(const std::optional<double>& value)
{
    return value ? Json(*value) : Json(nullptr);
}

void write_report(const fs::path& path, const Json& report)
{
    fs::path temporary = path;
    temporary += ".tmp." + std::to_string(getpid());
    reject_symlink(path);
    reject_symlink(temporary);

    std::ofstream out(temporary, std::ios::trunc);

    if (!out)
    {
        throw std::runtime_error("Cannot create consistency report: " + temporary.string());
    }

    out << report.dump() << '\n';
    out.close();

    if (!out)
    {
        throw std::runtime_error("Cannot write consistency report.");
    }

    fs::rename(temporary, path);
}

cv::Mat read_image(const fs::path& path)
{
    if (!safe_regular_file(path))
    {
        throw std::runtime_error("Missing or unsupported frame: " + path.string());
    }

    cv::Mat image = cv::imread(path.string(), cv::IMREAD_COLOR);

    if (image.empty())
    {
        throw std::runtime_error("Cannot decode frame: " + path.string());
    }

    return image;
}

cv::Size analysis_size(const cv::Mat& image, int long_edge)
{
    const double scale = std::min(1.0, static_cast<double>(long_edge) /
                                  std::max(image.cols, image.rows));
    const cv::Size size(cvRound(image.cols * scale), cvRound(image.rows * scale));

    if (size.width < 32 || size.height < 32)
    {
        throw std::runtime_error("Frames are too small or narrow for optical flow.");
    }

    return size;
}

cv::Mat normalize_image(const cv::Mat& image, const cv::Size& size)
{
    const double input_ratio = static_cast<double>(size.width) / size.height;
    const double actual_ratio = static_cast<double>(image.cols) / image.rows;

    // Small model-alignment differences (e.g. 1080 vs 1088) are allowed.
    if (std::abs(actual_ratio / input_ratio - 1.0) > 0.03)
    {
        throw std::runtime_error("Source/generated aspect ratios differ by more than 3%.");
    }

    cv::Mat result;
    const int interpolation = image.cols >= size.width && image.rows >= size.height
        ? cv::INTER_AREA : cv::INTER_LINEAR;
    cv::resize(image, result, size, 0, 0, interpolation);
    return result;
}

struct FramePair
{
    cv::Mat source;
    cv::Mat generated;
};

FramePair load_pair(const fs::path& source, const fs::path& generated, const cv::Size& size)
{
    return {normalize_image(read_image(source), size),
            normalize_image(read_image(generated), size)};
}

cv::Mat label_image(const cv::Mat& image, const std::string& label)
{
    cv::Mat result;
    cv::copyMakeBorder(image, result, 26, 0, 0, 0, cv::BORDER_CONSTANT,
                       cv::Scalar(20, 24, 32));
    cv::putText(result, label, cv::Point(7, 18), cv::FONT_HERSHEY_SIMPLEX,
                0.43, cv::Scalar(240, 240, 240), 1, cv::LINE_AA);
    return result;
}

void save_diagnostic(const fs::path& filename,
                     const FramePair& current,
                     const MotionField& source_motion,
                     const MotionField& generated_motion,
                     const ConsistencyResult& result)
{
    const cv::Mat source = label_image(OpticalFlowEngine::draw_motion(current.source, source_motion),
                                       "Original flow (arrows up to 3x)");
    const cv::Mat generated = label_image(OpticalFlowEngine::draw_motion(current.generated, generated_motion),
                                          "Generated flow (arrows up to 3x)");
    const cv::Mat predicted = label_image(result.prediction, "Prediction: warp previous cartoon");
    const cv::Mat heatmap = label_image(result.heatmap, "Residual: prediction vs current cartoon");
    cv::Mat top;
    cv::Mat bottom;
    cv::Mat mosaic;
    cv::hconcat(source, generated, top);
    cv::hconcat(predicted, heatmap, bottom);
    cv::vconcat(top, bottom, mosaic);

    reject_symlink(filename);

    if (!cv::imwrite(filename.string(), mosaic))
    {
        throw std::runtime_error("Could not write diagnostic image: " + filename.string());
    }
}

struct Transition
{
    std::size_t index;
    std::size_t scene;
};

Json serialize_result(const Transition& transition,
                      const std::string& filename,
                      const ConsistencyResult& result,
                      bool diagnostic)
{
    return Json{
        {"previous_frame", transition.index - 1},
        {"frame", transition.index},
        {"scene_id", transition.scene},
        {"name", filename},
        {"score", optional_number(result.score)},
        {"status", result.status},
        {"warp_coverage", result.warp_coverage},
        {"motion_coverage", result.motion_coverage},
        {"source_motion_px", optional_number(result.source_motion_px)},
        {"generated_motion_px", optional_number(result.generated_motion_px)},
        {"motion_error_px", optional_number(result.motion_error_px)},
        {"horizontal_drift_px", optional_number(result.horizontal_drift_px)},
        {"vertical_drift_px", optional_number(result.vertical_drift_px)},
        {"source_residual", optional_number(result.source_residual)},
        {"generated_residual", optional_number(result.generated_residual)},
        {"excess_residual", optional_number(result.excess_residual)},
        {"diagnostic", diagnostic}
    };
}
}

fs::path TemporalConsistencyEngine::report_directory(const fs::path& input_dir,
                                                      const fs::path& output_dir)
{
    const fs::path root = output_dir / ".consistency";
    const fs::path folder = root / input_dir.filename();
    reject_symlink(output_dir);
    reject_symlink(root);
    reject_symlink(folder);
    return folder;
}

int TemporalConsistencyEngine::run(const fs::path& input_dir,
                                   const fs::path& output_dir,
                                   std::size_t max_pairs,
                                   int analysis_edge,
                                   double min_score,
                                   bool save_diagnostics,
                                   bool shared_claim_held)
{
    if (max_pairs > MAX_PAIRS || analysis_edge < 160 || analysis_edge > 1280 ||
        !std::isfinite(min_score) || min_score < 0.0 || min_score > 100.0)
    {
        throw std::invalid_argument("Invalid analysis settings (max pairs 0..50000, edge 160..1280, score 0..100).");
    }

    reject_symlink(input_dir);
    reject_symlink(output_dir);

    if (!fs::is_directory(input_dir) || !fs::is_directory(output_dir))
    {
        throw std::runtime_error("Source and generated frame directories must exist.");
    }

    const auto source_dir = fs::canonical(input_dir);
    const auto generated_dir = fs::canonical(output_dir);
    if (source_dir == generated_dir)
    {
        throw std::invalid_argument("Source and generated directories must be different.");
    }

    const auto frames = SceneDetector::list_frames(source_dir);
    const auto manifest = source_dir / "scenes.csv";

    if (!safe_regular_file(manifest))
    {
        throw std::runtime_error("Run scene detection first; scenes.csv is required.");
    }

    auto metadata = SharedGeneration::metadata_path(generated_dir);
    std::unique_ptr<SharedGeneration::Claim> standalone_claim;
    if (!shared_claim_held)
    {
        auto info = SharedGeneration::hardware();
        info.update({{"state", "checking"}, {"feature", "consistency"}, {"source", source_dir.filename().string()}});
        standalone_claim = std::make_unique<SharedGeneration::Claim>(generated_dir,
            BatchFrameRange{0, frames.size() - 1}, std::move(info), [&]
        {
            metadata = SharedGeneration::metadata_path(generated_dir);
            if (metadata.empty())
            {
                return;
            }
            auto meta = SharedGeneration::read_json(metadata);
            if (meta.at("input_project") != source_dir.filename().string() ||
                meta.at("source_frames") != frames.size() ||
                (meta.contains("source_signature") && meta.at("source_signature") != FixedFrameReport::signature(manifest)))
            {
                throw std::invalid_argument("Consistency source differs from shared project.");
            }
            meta["complete"] = false;
            meta.erase("consistency");
            SharedGeneration::atomic_json(metadata, meta);
        });
    }
    const auto scenes = SceneDetector::read_manifest(manifest, frames.size());
    std::vector<bool> matched(frames.size(), false);
    std::size_t matched_count = 0;

    for (std::size_t i = 0; i < frames.size(); ++i)
    {
        matched[i] = safe_regular_file(frames[i]) &&
                     safe_regular_file(generated_dir / frames[i].filename());

        if (matched[i])
        {
            ++matched_count;
        }
    }

    std::vector<Transition> pairs;
    std::size_t available_pairs = 0;
    std::size_t skipped_cuts = 0;
    std::size_t missing_pairs = 0;

    for (std::size_t s = 0; s < scenes.size(); ++s)
    {
        const auto& scene = scenes[s];

        if (s > 0 && matched[scene.first_frame - 1] && matched[scene.first_frame])
        {
            ++skipped_cuts;
        }

        for (std::size_t i = scene.first_frame + 1; i <= scene.last_frame; ++i)
        {
            if (!matched[i - 1] || !matched[i])
            {
                ++missing_pairs;
                continue;
            }

            ++available_pairs;

            if ((max_pairs == 0 || pairs.size() < max_pairs) && pairs.size() < MAX_PAIRS)
            {
                pairs.push_back({i, s});
            }
        }
    }

    if (max_pairs == 0 && available_pairs > MAX_PAIRS)
    {
        throw std::runtime_error("Too many pairs for one report. Set a max pair limit.");
    }

    const auto directory = report_directory(source_dir, generated_dir);
    fs::create_directories(directory);
    const auto timestamp = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const std::string run_id = std::to_string(timestamp) + "-" + std::to_string(getpid());
    const auto diagnostic_dir = directory / run_id;
    const auto report_path = directory / "report.json";

    if (save_diagnostics)
    {
        fs::create_directory(diagnostic_dir);
    }

    Json report{
        {"schema_version", 1},
        {"run_id", run_id},
        {"input_project", source_dir.filename().string()},
        {"output_project", generated_dir.filename().string()},
        {"analysis_edge", analysis_edge},
        {"threshold", min_score},
        {"diagnostics", save_diagnostics},
        {"algorithm", "Farneback bidirectional + motion-compensated residual"},
        {"score_type", "heuristic temporal score (not accuracy)"},
        {"matched_frames", matched_count},
        {"source_frames", frames.size()},
        {"available_pairs", available_pairs},
        {"total_pairs", pairs.size()},
        {"processed_pairs", 0},
        {"skipped_scene_cuts", skipped_cuts},
        {"missing_pairs", missing_pairs},
        {"complete", false},
        {"pass", 0},
        {"review", 0},
        {"uncertain", 0},
        {"mean_score", nullptr},
        {"rows", Json::array()}
    };

    write_report(report_path, report);
    std::cout << "Consistency: " << pairs.size() << " eligible pairs; "
              << matched_count << " matched frames. Report: " << report_path << '\n';
    std::cout << "Analyzed 0/" << pairs.size() << " pairs\n";

    std::size_t passed = 0;
    std::size_t review = 0;
    std::size_t uncertain = 0;
    std::size_t scored = 0;
    double score_sum = 0.0;
    std::size_t last_index = 0;
    std::size_t last_scene = 0;
    bool have_previous = false;
    FramePair previous;
    cv::Size size;
    auto last_write = std::chrono::steady_clock::now();

    for (std::size_t p = 0; p < pairs.size(); ++p)
    {
        if (standalone_claim)
        {
            standalone_claim->ensure_active();
        }
        const auto& transition = pairs[p];
        const auto& source_file = frames[transition.index];
        const auto& previous_file = frames[transition.index - 1];

        if (!have_previous || last_index + 1 != transition.index || last_scene != transition.scene)
        {
            const cv::Mat source = read_image(previous_file);
            size = analysis_size(source, analysis_edge);
            previous = {normalize_image(source, size),
                        normalize_image(read_image(generated_dir / previous_file.filename()), size)};
        }

        auto current = load_pair(source_file, generated_dir / source_file.filename(), size);
        const auto source_motion = OpticalFlowEngine::analyze(previous.source, current.source);
        const auto generated_motion = OpticalFlowEngine::analyze(previous.generated, current.generated);
        const auto result = ConsistencyEvaluator::evaluate(
            previous.source, current.source, previous.generated, current.generated,
            source_motion, generated_motion, min_score);

        if (save_diagnostics)
        {
            save_diagnostic(diagnostic_dir / source_file.filename(),
                            current, source_motion, generated_motion, result);
        }

        if (result.score)
        {
            ++scored;
            score_sum += *result.score;
        }

        if (result.status == "pass")
        {
            ++passed;
        }
        else if (result.status == "review")
        {
            ++review;
        }
        else
        {
            ++uncertain;
        }

        report["rows"].push_back(serialize_result(
            transition, source_file.filename().string(), result, save_diagnostics));
        report["processed_pairs"] = p + 1;
        report["pass"] = passed;
        report["review"] = review;
        report["uncertain"] = uncertain;
        report["mean_score"] = scored > 0 ? Json(score_sum / scored) : Json(nullptr);

        const auto now = std::chrono::steady_clock::now();

        if (p == 0 || p + 1 == pairs.size() || p % 5 == 4 ||
            now - last_write >= std::chrono::seconds(1))
        {
            write_report(report_path, report);
            last_write = now;
        }

        std::cout << "Analyzed " << p + 1 << "/" << pairs.size() << " pairs"
                  << " | " << source_file.filename().string()
                  << " | " << result.status;

        if (result.score)
        {
            std::cout << " | score " << std::fixed << std::setprecision(2) << *result.score;
        }

        std::cout << '\n';
        previous = std::move(current);
        last_index = transition.index;
        last_scene = transition.scene;
        have_previous = true;
    }

    report["complete"] = true;
    write_report(report_path, report);
    if (!metadata.empty())
    {
        auto meta = SharedGeneration::read_json(metadata);
        const bool full_check = report.at("available_pairs") == report.at("total_pairs");
        meta["phase"] = full_check ? "completed" : "awaiting_consistency";
        meta["complete"] = full_check;
        meta["consistency"] = {
            {"mean_score", report.at("mean_score")}, {"pass", report.at("pass")},
            {"review", report.at("review")}, {"uncertain", report.at("uncertain")},
            {"matched_frames", report.at("matched_frames")}, {"total_pairs", report.at("total_pairs")},
            {"analysis_edge", report.at("analysis_edge")}, {"threshold", report.at("threshold")}
        };
        SharedGeneration::atomic_json(metadata, meta);
    }
    std::cout << "Consistency complete. " << passed << " pass, "
              << review << " review, " << uncertain << " uncertain.\n";
    return 0;
}
