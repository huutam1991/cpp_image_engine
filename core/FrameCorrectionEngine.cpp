#include "GenerationWorkSettings.hpp"
#include "FrameCorrectionEngine.hpp"
#include "BatchImageGenerator.hpp"
#include "ConsistencyEvaluator.hpp"
#include "OpticalFlowEngine.hpp"
#include "SceneDetector.hpp"
#include "TemporalConsistencyEngine.hpp"

#include <nlohmann/json.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace
{
constexpr double MIN_IMPROVEMENT = 0.5;
constexpr double MAX_SIDE_LOSS = 0.05;
constexpr double MIN_REPAIR_COVERAGE = 0.20;
// Experimental guard: reject large global pixel changes. Not an identity metric.
constexpr double MAX_IMAGE_CHANGE = 0.10;

void reject_symlink(const fs::path& path)
{
    if (fs::is_symlink(fs::symlink_status(path)))
    {
        throw std::invalid_argument("Symbolic link is not supported: " + path.string());
    }
}

bool regular(const fs::path& path)
{
    return !fs::is_symlink(fs::symlink_status(path)) && fs::is_regular_file(path);
}

std::string read_text(const fs::path& path, std::uintmax_t limit)
{
    if (!regular(path) || fs::file_size(path) > limit)
    {
        throw std::runtime_error("Missing or unsupported file: " + path.string());
    }

    std::ifstream in(path, std::ios::binary);

    if (!in)
    {
        throw std::runtime_error("Cannot open: " + path.string());
    }

    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

    if (in.bad() || data.size() > limit)
    {
        throw std::runtime_error("Cannot read: " + path.string());
    }

    return data;
}

Json read_json(const fs::path& path)
{
    return Json::parse(read_text(path, 64 * 1024 * 1024));
}

void save_report(const fs::path& path, const Json& report)
{
    fs::path temp = path;
    temp += ".tmp";
    reject_symlink(path);
    reject_symlink(temp);
    std::ofstream out(temp, std::ios::trunc);
    out << report.dump() << '\n';
    out.close();

    if (!out)
    {
        throw std::runtime_error("Cannot save correction report.");
    }

    fs::rename(temp, path);
}

cv::Mat read_image(const fs::path& path)
{
    if (!regular(path))
    {
        throw std::runtime_error("Missing frame: " + path.string());
    }

    cv::Mat image = cv::imread(path.string(), cv::IMREAD_COLOR);

    if (image.empty())
    {
        throw std::runtime_error("Cannot decode: " + path.string());
    }

    return image;
}

cv::Size analysis_size(const cv::Mat& image, int edge)
{
    const double scale = std::min(1.0, static_cast<double>(edge) /
                                  std::max(image.cols, image.rows));
    const cv::Size size(cvRound(image.cols * scale), cvRound(image.rows * scale));

    if (size.width < 32 || size.height < 32)
    {
        throw std::runtime_error("Frame too small for motion analysis.");
    }

    return size;
}

cv::Mat normalized(const cv::Mat& image, const cv::Size& size)
{
    const double ratio = static_cast<double>(image.cols) / image.rows;
    const double target = static_cast<double>(size.width) / size.height;

    if (std::abs(ratio / target - 1.0) > 0.03)
    {
        throw std::runtime_error("Frame aspect ratio differs by more than 3%.");
    }

    cv::Mat resized;
    cv::resize(image, resized, size, 0, 0,
        image.cols >= size.width && image.rows >= size.height ? cv::INTER_AREA : cv::INTER_LINEAR);
    return resized;
}

void save_frame(const fs::path& path, const cv::Mat& image)
{
    const fs::path temp = path.parent_path() / (path.stem().string() + ".repair.png");
    reject_symlink(path);
    reject_symlink(temp);

    if (!cv::imwrite(temp.string(), image, {cv::IMWRITE_PNG_COMPRESSION, 3}))
    {
        throw std::runtime_error("Failed to write corrected frame.");
    }

    fs::rename(temp, path);
}

bool within(const fs::path& child, const fs::path& parent)
{
    const auto relative = child.lexically_relative(parent);
    return !relative.empty() && *relative.begin() != "..";
}

bool valid_frame_name(const std::string& name)
{
    return name.size() == 18 && name.starts_with("frame_") && name.ends_with(".png") &&
        std::all_of(name.begin() + 6, name.begin() + 14, [](char c)
        {
            return c >= '0' && c <= '9';
        });
}

std::string generation_prompt(const fs::path& baseline, const std::string& override_prompt)
{
    if (!override_prompt.empty())
    {
        return override_prompt;
    }

    const auto config = baseline / ".batch_config.txt";

    if (regular(config))
    {
        const auto text = read_text(config, 1024 * 1024);
        const auto begin = text.find("\nprompt=");

        if (begin != std::string::npos)
        {
            std::istringstream in(text.substr(begin + 8));
            std::string prompt;

            if (in >> std::quoted(prompt) && !prompt.empty())
            {
                return prompt;
            }
        }
    }

    const auto previous = FrameCorrectionEngine::report_path(baseline);

    if (regular(previous))
    {
        return read_json(previous).value("generation_prompt", std::string{});
    }

    return {};
}

struct Neighbor
{
    bool left;
    cv::Mat source;
    cv::Mat cartoon;
    MotionField chronological;
    MotionField toward_current;
};

struct RepairContext
{
    cv::Mat source;
    cv::Mat current;
    cv::Mat source_small;
    cv::Size size;
    std::vector<Neighbor> neighbors;
};

RepairContext make_context(const std::vector<fs::path>& frames,
                           const std::vector<std::size_t>& scene_ids,
                           const fs::path& output, std::size_t index, int edge)
{
    RepairContext ctx;
    ctx.source = read_image(frames[index]);
    ctx.current = read_image(output / frames[index].filename());
    ctx.size = analysis_size(ctx.source, edge);
    ctx.source_small = normalized(ctx.source, ctx.size);

    const auto add_neighbor = [&](std::size_t i, bool left)
    {
        if (scene_ids[i] != scene_ids[index] || !regular(output / frames[i].filename()))
        {
            return;
        }

        Neighbor neighbor;
        neighbor.left = left;
        neighbor.source = normalized(read_image(frames[i]), ctx.size);
        neighbor.cartoon = read_image(output / frames[i].filename());

        if (neighbor.cartoon.size() != ctx.current.size())
        {
            throw std::runtime_error("Generated dimensions changed inside a scene.");
        }

        neighbor.toward_current = OpticalFlowEngine::analyze(neighbor.source, ctx.source_small);
        neighbor.chronological = left ? neighbor.toward_current :
            OpticalFlowEngine::analyze(ctx.source_small, neighbor.source);
        ctx.neighbors.push_back(std::move(neighbor));
    };

    if (index > 0)
    {
        add_neighbor(index - 1, true);
    }

    if (index + 1 < frames.size())
    {
        add_neighbor(index + 1, false);
    }

    return ctx;
}

struct Scores
{
    std::vector<std::optional<double>> sides;

    std::optional<double> worst() const
    {
        if (sides.empty())
        {
            return std::nullopt;
        }

        double result = 100.0;

        for (const auto& side : sides)
        {
            if (!side)
            {
                return std::nullopt;
            }

            result = std::min(result, *side);
        }

        return result;
    }

    double mean() const
    {
        double sum = 0.0;

        for (const auto& side : sides)
        {
            sum += side.value_or(0.0);
        }

        return sum / std::max<std::size_t>(1, sides.size());
    }
};

Scores score_image(const RepairContext& ctx, const cv::Mat& candidate, double threshold)
{
    Scores scores;
    const cv::Mat current = normalized(candidate, ctx.size);

    for (const auto& neighbor : ctx.neighbors)
    {
        const cv::Mat other = normalized(neighbor.cartoon, ctx.size);
        const cv::Mat& source_a = neighbor.left ? neighbor.source : ctx.source_small;
        const cv::Mat& source_b = neighbor.left ? ctx.source_small : neighbor.source;
        const cv::Mat& cartoon_a = neighbor.left ? other : current;
        const cv::Mat& cartoon_b = neighbor.left ? current : other;
        const auto flow = OpticalFlowEngine::analyze(cartoon_a, cartoon_b);
        const auto result = ConsistencyEvaluator::evaluate(source_a, source_b,
            cartoon_a, cartoon_b, neighbor.chronological, flow, threshold);
        scores.sides.push_back(result.score);
    }

    return scores;
}

bool better(const Scores& before, const Scores& after, double threshold)
{
    const auto old_worst = before.worst();
    const auto new_worst = after.worst();

    if (!old_worst || !new_worst || before.sides.size() != after.sides.size() ||
        *new_worst < *old_worst + MIN_IMPROVEMENT || after.mean() < before.mean() + MIN_IMPROVEMENT)
    {
        return false;
    }

    for (std::size_t i = 0; i < before.sides.size(); ++i)
    {
        if (*after.sides[i] + MAX_SIDE_LOSS < *before.sides[i] ||
            (*before.sides[i] >= threshold && *after.sides[i] < threshold))
        {
            return false;
        }
    }

    return true;
}

double image_change(const cv::Mat& before, const cv::Mat& after)
{
    return cv::norm(before, after, cv::NORM_L1) /
           (255.0 * static_cast<double>(before.total()) * 3.0);
}

// Construct a full-resolution candidate using the low-resolution optical flow.
// Preserve the current rendered pixels in low-confidence / newly revealed areas.
cv::Mat motion_candidate(const RepairContext& ctx, const Neighbor& neighbor,
                          double blend, double& coverage)
{
    const cv::Mat prediction = OpticalFlowEngine::warp_previous(neighbor.source,
                                                               neighbor.toward_current);
    cv::Mat valid = neighbor.toward_current.valid_mask.clone();
    const double scale_x = static_cast<double>(ctx.current.cols) / ctx.size.width;
    const double scale_y = static_cast<double>(ctx.current.rows) / ctx.size.height;

    for (int y = 0; y < valid.rows; ++y)
    {
        auto* mask = valid.ptr<unsigned char>(y);
        const auto* expected = prediction.ptr<cv::Vec3b>(y);
        const auto* actual = ctx.source_small.ptr<cv::Vec3b>(y);

        for (int x = 0; x < valid.cols; ++x)
        {
            const double sum = std::abs(int(expected[x][0]) - actual[x][0]) +
                               std::abs(int(expected[x][1]) - actual[x][1]) +
                               std::abs(int(expected[x][2]) - actual[x][2]);

            if (sum / 765.0 > 0.08)
            {
                mask[x] = 0;
            }
        }
    }

    cv::erode(valid, valid, cv::Mat());
    coverage = static_cast<double>(cv::countNonZero(valid)) / valid.total();

    if (coverage < MIN_REPAIR_COVERAGE)
    {
        return {};
    }

    cv::Mat flow;
    cv::resize(neighbor.toward_current.backward, flow, ctx.current.size(), 0, 0, cv::INTER_LINEAR);
    cv::Mat map(ctx.current.size(), CV_32FC2);
    cv::Mat mask;
    cv::resize(valid, mask, ctx.current.size(), 0, 0, cv::INTER_NEAREST);

    for (int y = 0; y < map.rows; ++y)
    {
        const auto* vectors = flow.ptr<cv::Vec2f>(y);
        auto* points = map.ptr<cv::Vec2f>(y);
        auto* flags = mask.ptr<unsigned char>(y);

        for (int x = 0; x < map.cols; ++x)
        {
            const float sx = static_cast<float>(x + vectors[x][0] * scale_x);
            const float sy = static_cast<float>(y + vectors[x][1] * scale_y);

            if (!std::isfinite(sx) || !std::isfinite(sy) || sx < 0 || sy < 0 ||
                sx >= map.cols - 1 || sy >= map.rows - 1)
            {
                flags[x] = 0;
                points[x] = cv::Vec2f(-1, -1);
            }
            else
            {
                points[x] = cv::Vec2f(sx, sy);
            }
        }
    }

    cv::Mat warped;
    cv::remap(neighbor.cartoon, warped, map, cv::Mat(), cv::INTER_LINEAR, cv::BORDER_CONSTANT);
    cv::Mat mixed;
    cv::addWeighted(ctx.current, 1.0 - blend, warped, blend, 0.0, mixed);
    cv::Mat candidate = ctx.current.clone();
    mixed.copyTo(candidate, mask);
    return candidate;
}

Json number(const std::optional<double>& value)
{
    return value ? Json(*value) : Json(nullptr);
}

Json side_scores(const Scores& scores)
{
    Json result = Json::array();

    for (const auto& score : scores.sides)
    {
        result.push_back(number(score));
    }

    return result;
}
}

fs::path FrameCorrectionEngine::report_path(const fs::path& output_dir)
{
    reject_symlink(output_dir);
    const auto folder = output_dir / ".correction";
    reject_symlink(folder);
    return folder / "report.json";
}

int FrameCorrectionEngine::run(const fs::path& input_dir,
                               const fs::path& baseline_dir,
                               const fs::path& output_dir,
                               const std::string& selected_frame,
                               std::size_t max_repairs,
                               std::size_t max_flux_calls,
                               const std::string& prompt_override)
{
    if (max_repairs > 50000 || max_flux_calls > 50 ||
        (selected_frame != "all" && !valid_frame_name(selected_frame)) ||
        prompt_override.size() > 16000 || prompt_override.find('\0') != std::string::npos)
    {
        throw std::invalid_argument("Invalid correction settings.");
    }

    reject_symlink(input_dir);
    reject_symlink(baseline_dir);
    reject_symlink(output_dir);
    const auto input = fs::canonical(input_dir);
    const auto baseline = fs::canonical(baseline_dir);
    const auto output = fs::weakly_canonical(output_dir);

    if (input == baseline || fs::exists(output) || within(output, input) ||
        within(output, baseline) || !fs::is_directory(output.parent_path()))
    {
        throw std::invalid_argument("Choose a NEW output directory outside the input and baseline.");
    }

    const auto baseline_report = read_json(
        TemporalConsistencyEngine::report_directory(input, baseline) / "report.json");

    if (!baseline_report.at("complete").get<bool>() ||
        baseline_report.at("input_project") != input.filename().string() ||
        baseline_report.at("output_project") != baseline.filename().string())
    {
        throw std::runtime_error("Run consistency analysis on the selected projects first.");
    }

    const int edge = baseline_report.at("analysis_edge").get<int>();
    const double threshold = baseline_report.at("threshold").get<double>();
    const auto pair_count = baseline_report.at("total_pairs").get<std::size_t>();

    if (edge < 160 || edge > 1280 || !std::isfinite(threshold) ||
        threshold < 0.0 || threshold > 100.0 || pair_count == 0 || pair_count > 50000 ||
        !baseline_report.at("rows").is_array() || baseline_report.at("rows").size() != pair_count)
    {
        throw std::runtime_error("Invalid baseline report settings.");
    }

    const auto frames = SceneDetector::list_frames(input);
    const auto manifest = input / "scenes.csv";
    reject_symlink(manifest);
    const auto scenes = SceneDetector::read_manifest(manifest, frames.size());
    std::vector<std::size_t> scene_ids(frames.size());

    for (std::size_t i = 0; i < scenes.size(); ++i)
    {
        for (std::size_t f = scenes[i].first_frame; f <= scenes[i].last_frame; ++f)
        {
            scene_ids[f] = i;
        }
    }

    std::vector<std::size_t> matched;
    std::vector<bool> exists(frames.size(), false);

    for (std::size_t i = 0; i < frames.size(); ++i)
    {
        reject_symlink(frames[i]);
        const auto path = baseline / frames[i].filename();
        reject_symlink(path);

        if (regular(path))
        {
            matched.push_back(i);
            exists[i] = true;
        }
    }

    if (matched.size() != baseline_report.at("matched_frames").get<std::size_t>() ||
        frames.size() != baseline_report.at("source_frames").get<std::size_t>())
    {
        throw std::runtime_error("Frame inventory changed; rerun consistency before correction.");
    }

    const auto requested_range = GenerationWorkSettings::range_from_environment();
    if (requested_range)
    {
        (void)resolve_batch_frame_range(frames.size(), 0, requested_range);
    }
    const auto cooldown = GenerationWorkSettings::CooldownSettings::from_environment();
    std::vector<std::size_t> targets;

    for (const auto& row : baseline_report.at("rows"))
    {
        const auto index = row.at("frame").get<std::size_t>();

        if (index == 0 || index >= frames.size() || !exists[index] || !exists[index - 1] ||
            scene_ids[index] != scene_ids[index - 1] ||
            row.at("scene_id") != scene_ids[index] || row.at("previous_frame") != index - 1 ||
            row.at("name") != frames[index].filename().string())
        {
            throw std::runtime_error("Baseline report no longer matches frame inventory or scenes.");
        }

        if (GenerationWorkSettings::contains(requested_range, index) && row.at("status") == "review" &&
            (selected_frame == "all" || row.at("name") == selected_frame))
        {
            targets.push_back(index);
        }
    }

    std::sort(targets.begin(), targets.end());
    targets.erase(std::unique(targets.begin(), targets.end()), targets.end());

    if (max_repairs != 0 && targets.size() > max_repairs)
    {
        targets.resize(max_repairs);
    }

    if (targets.empty())
    {
        throw std::runtime_error("No Review frames selected in the completed consistency report.");
    }

    const auto prompt = generation_prompt(baseline, prompt_override);

    if (max_flux_calls > 0 && (prompt.empty() || prompt.size() > 16000))
    {
        throw std::runtime_error("FLUX fallback requires the original generation prompt or an explicit override.");
    }

    // Exclusive new-directory creation. No overwriting, no hardlinks to baseline.
    if (!fs::create_directory(output))
    {
        throw std::runtime_error("Cannot create a new corrected project.");
    }

    const auto path = report_path(output);
    fs::create_directory(path.parent_path());
    Json report{
        {"schema_version", 1}, {"phase", "copying"}, {"complete", false},
        {"input_project", input.filename().string()},
        {"baseline_project", baseline.filename().string()},
        {"output_project", output.filename().string()},
        {"baseline_run_id", baseline_report.at("run_id")},
        {"analysis_edge", edge}, {"threshold", threshold},
        {"generation_prompt", prompt},
        {"total_frames", matched.size()}, {"copied_frames", 0},
        {"total_targets", targets.size()}, {"processed_targets", 0},
        {"accepted", 0}, {"unchanged", 0}, {"flux_calls", 0},
        {"max_flux_calls", max_flux_calls},
        {"baseline_mean_score", baseline_report.at("mean_score")},
        {"baseline_review", baseline_report.at("review")},
        {"final_mean_score", nullptr}, {"final_review", nullptr},
        {"rows", Json::array()}
    };
    save_report(path, report);

    try
    {
        for (std::size_t i = 0; i < matched.size(); ++i)
        {
            const auto name = frames[matched[i]].filename();
            const auto temp = output / (name.stem().string() + ".copy");

            fs::copy_file(baseline / name, temp);
            fs::rename(temp, output / name);
            report["copied_frames"] = i + 1;

            if (i % 20 == 0 || i + 1 == matched.size())
            {
                std::cout << "Copied " << i + 1 << "/" << matched.size() << " frames\n";
                save_report(path, report);
            }
        }

        report["phase"] = "correcting";
        save_report(path, report);
        std::cout << "Corrected 0/" << targets.size() << " targets\n";
        std::size_t accepted = 0;
        std::size_t flux_calls = 0;

        for (std::size_t i = 0; i < targets.size(); ++i)
        {
            const auto index = targets[i];
            const auto name = frames[index].filename();
            const auto ctx = make_context(frames, scene_ids, output, index, edge);
            const auto before = score_image(ctx, ctx.current, threshold);
            Scores best = before;
            cv::Mat best_image = ctx.current;
            std::string method = "unchanged";
            std::string note;
            std::size_t attempts = 0;

            if (!before.worst())
            {
                note = "Insufficient reliable evidence on a neighboring pair; kept existing frame.";
            }
            else if (*before.worst() >= threshold)
            {
                note = "Already passes after earlier corrections.";
            }
            else
            {
                const auto consider = [&](const cv::Mat& candidate, const std::string& label)
                {
                    if (candidate.empty() || candidate.size() != ctx.current.size() ||
                        candidate.type() != CV_8UC3)
                    {
                        return;
                    }

                    ++attempts;

                    if (image_change(ctx.current, candidate) > MAX_IMAGE_CHANGE)
                    {
                        return;
                    }

                    auto scores = score_image(ctx, candidate, threshold);

                    // Compare every candidate with unchanged neighbor context.
                    if (better(before, scores, threshold) && better(best, scores, threshold))
                    {
                        best_image = candidate;
                        best = std::move(scores);
                        method = label;
                    }
                };

                for (const auto& neighbor : ctx.neighbors)
                {
                    for (const double blend : {0.65, 1.0})
                    {
                        double coverage = 0.0;
                        const auto candidate = motion_candidate(ctx, neighbor, blend, coverage);
                        consider(candidate, neighbor.left ? "warp_previous" : "warp_next");
                    }
                }

                if (best.worst().value_or(0.0) < threshold && flux_calls < max_flux_calls)
                {
                    ++flux_calls;
                    report["flux_calls"] = flux_calls;
                    save_report(path, report);
                    const auto temp = path.parent_path() / "flux_candidate.png";
                    const int long_edge = std::max(ctx.current.cols, ctx.current.rows);

                    try
                    {
                        std::cout << "FLUX fallback " << flux_calls << "/" << max_flux_calls
                                  << " for " << name << '\n';

                        if (long_edge < 128 || long_edge > 2048 || long_edge % 32 != 0)
                        {
                            throw std::runtime_error("Existing resolution is not supported by FLUX fallback.");
                        }

                        const auto seed = static_cast<std::int64_t>(43 + index % 1000000);
                        BatchImageGenerator::generate_single(frames[index], temp, prompt, long_edge, 1, seed);
                        const auto candidate = read_image(temp);
                        consider(candidate, "flux_regenerate");
                    }
                    catch (const std::exception& e)
                    {
                        note = std::string("FLUX fallback unavailable: ") + e.what();
                    }

                    fs::remove(temp);
                }

                if (method == "unchanged" && note.empty())
                {
                    note = "No candidate passed the improvement and image-change guards.";
                }
            }

            if (method != "unchanged")
            {
                save_frame(output / name, best_image);
                ++accepted;
            }

            const std::string status = !best.worst() ? "uncertain" :
                *best.worst() >= threshold ? "pass" : method == "unchanged" ? "review" : "improved";
            report["rows"].push_back(Json{
                {"frame", index}, {"name", name.string()}, {"method", method},
                {"status", status}, {"before_score", number(before.worst())},
                {"after_score", number(best.worst())},
                {"before_sides", side_scores(before)}, {"after_sides", side_scores(best)},
                {"candidate_attempts", attempts}, {"note", note}
            });
            report["processed_targets"] = i + 1;
            report["accepted"] = accepted;
            report["unchanged"] = i + 1 - accepted;
            report["flux_calls"] = flux_calls;
            save_report(path, report);
            std::cout << "Corrected " << i + 1 << "/" << targets.size() << " targets | "
                      << name << " | " << status << " | " << method << '\n';
            cooldown.after_frame(i + 1, i + 1 < targets.size());
        }

        // Recheck the same analyzed scope after ALL replacements, not just each
        // local trial. This captures interactions between adjacent repairs.
        report["phase"] = "rechecking";
        save_report(path, report);
        std::cout << "Rechecking corrected sequence (" << pair_count << " pairs)\n";
        TemporalConsistencyEngine::run(input, output, pair_count, edge, threshold, false);

        const auto final_report = read_json(
            TemporalConsistencyEngine::report_directory(input, output) / "report.json");
        report["final_mean_score"] = final_report.at("mean_score");
        report["final_review"] = final_report.at("review");
        report["final_uncertain"] = final_report.at("uncertain");
        report["phase"] = "complete";
        report["complete"] = true;
        save_report(path, report);
        std::cout << "Correction complete: " << accepted << " accepted, "
                  << targets.size() - accepted << " unchanged, " << flux_calls << " FLUX calls.\n";
    }
    catch (const std::exception& e)
    {
        report["phase"] = "failed";
        report["error"] = e.what();
        save_report(path, report);
        throw;
    }

    return 0;
}
