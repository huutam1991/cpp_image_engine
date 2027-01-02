#include "AdaptiveImageGenerator.hpp"
#include "AdaptiveKeyframeEngine.hpp"
#include "AdaptiveKeyframeDefaults.hpp"
#include "ForegroundBackgroundEngine.hpp"
#include "MotionPropagationEngine.hpp"
#include "BatchImageGenerator.hpp"
#include "SamplingSettings.hpp"
#include "GenerationWorkSettings.hpp"
#include "BatchOutputPolicy.hpp"
#include "PropagationOutputPolicy.hpp"
#include "PropagationReport.hpp"
#include "FixedFrameReport.hpp"
#include "SharedGeneration.hpp"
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
#include <memory>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <vector>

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
    BatchOutputPolicy::replace_frame(path, [&](const fs::path& temp)
    {
        if (!cv::imwrite(temp.string(), image, {cv::IMWRITE_PNG_COMPRESSION, 3}))
        {
            throw std::runtime_error("Cannot save frame: " + path.string());
        }
    });
}

void update_count(Json& report, const char* key)
{
    report[key] = report.at(key).get<std::size_t>() + 1;
}
}

fs::path AdaptiveImageGenerator::report_path(const fs::path& output, bool adaptive, bool segmentation)
{
    const auto folder = output / (segmentation ? ".segmentation" : adaptive ? ".adaptive" : ".propagation");
    reject_link(output);
    reject_link(folder);
    reject_link(folder / "report.json");
    return folder / "report.json";
}

int AdaptiveImageGenerator::run(const fs::path& input, const fs::path& baseline,
                                const fs::path& output, std::size_t max_frames,
                                int long_edge, int analysis_edge, double min_coverage,
                                std::size_t max_flux_calls, const std::string& prompt,
                                const std::string& motion_mode, const AdaptiveKeyframeSettings* adaptive,
                                const SegmentationSettings* segmentation)
{
    if (segmentation)
    {
        ForegroundBackgroundEngine::validate(*segmentation);
        if (!adaptive || motion_mode == "raft_ebsynth" || analysis_edge > 768)
        {
            throw std::invalid_argument("Segmentation requires adaptive settings and RAFT/Farneback, analysis edge <= 768.");
        }
        SegmentationWorker::check_installation();
    }
    if (adaptive)
    {
        AdaptiveKeyframePolicy::validate(*adaptive);
    }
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
        min_coverage < 0 || min_coverage > 1 ||
        !AdaptiveKeyframeDefaults::valid_flux_budget(max_flux_calls, adaptive && !segmentation))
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
    const auto requested_range = GenerationWorkSettings::range_from_environment();
    PropagationOutputPolicy::validate_target(input, baseline, output, requested_range.has_value());
    const auto target = fs::weakly_canonical(output);
    const auto source = fs::canonical(input);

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
    if (segmentation && reuse)
    {
        for (const auto* folder : {".segmentation", ".adaptive", ".propagation"})
        {
            const auto metadata = baseline / folder;
            reject_link(metadata);
            const auto report_file = metadata / "report.json";
            if (!regular(report_file))
            {
                continue;
            }
            std::ifstream in(report_file);
            const auto donor_report = Json::parse(in);
            if (donor_report.value("input_project", source.filename().string()) != source.filename().string())
            {
                throw std::invalid_argument("Donor belongs to a different source project.");
            }
            if (actual_prompt.empty())
            {
                actual_prompt = donor_report.value("generation_prompt", std::string{});
            }
            break;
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
    const auto range = resolve_batch_frame_range(frames.size(), max_frames, requested_range);
    const auto count = range.count();
    const auto cooldown = GenerationWorkSettings::CooldownSettings::from_environment();
    const auto sampling_steps = SamplingSettings::from_environment();
    if (count > 50000)
    {
        throw std::runtime_error("Limit one propagation run to 50,000 frames.");
    }

    const auto path = report_path(output, adaptive != nullptr, segmentation != nullptr);
    const auto work = path.parent_path();
    PropagationOutputPolicy::require_directory_or_missing(work);
    PropagationOutputPolicy::require_regular_or_missing(path);
    if (segmentation)
    {
        PropagationOutputPolicy::require_directory_or_missing(work / "masks");
    }
    cv::Size existing_size;
    for (std::size_t i = range.first; i <= range.last; ++i)
    {
        PropagationOutputPolicy::require_regular_or_missing(output / frames[i].filename());
        if (segmentation)
        {
            PropagationOutputPolicy::require_regular_or_missing(
                ForegroundBackgroundEngine::mask_path(output, frames[i].filename().string()));
        }
    }

    const bool unlimited_flux_calls = max_flux_calls == AdaptiveKeyframeDefaults::UNLIMITED_FLUX_CALLS;
    max_flux_calls = AdaptiveKeyframeDefaults::effective_flux_budget(max_flux_calls, count);

    std::size_t needed = 0;
    std::vector<bool> scene_reuse(scenes.size(), false);
    for (std::size_t id = 0; id < scenes.size(); ++id)
    {
        const auto& scene = scenes[id];
        const auto selected = intersect_batch_frame_ranges(range, {scene.first_frame, scene.last_frame});
        if (!selected)
        {
            continue;
        }
        const bool use_existing = reuse && regular(baseline / frames[selected->first].filename());
        scene_reuse[id] = use_existing;
        if (!use_existing)
        {
            ++needed;
        }
    }
    if (needed > max_flux_calls)
    {
        throw std::runtime_error("Not enough FLUX budget for scene starts: need " +
                                 std::to_string(needed) + " new keyframes.");
    }

    const auto old_consistency = TemporalConsistencyEngine::report_directory(source, target) / "report.json";
    const auto csv_path = work / "report.csv";
    Json report{
        {"input_project", source.filename().string()},
        {"baseline_project", reuse ? fs::canonical(baseline).filename().string() : ""},
        {"output_project", target.filename().string()},
        {"total_frames", count}, {"processed_frames", 0},
        {"first_frame", range.first}, {"last_frame", range.last},
        {"source_frames", frames.size()},
        {"flux_calls", 0}, {"reused_keyframes", 0}, {"new_keyframes", 0},
        {"propagated_frames", 0}, {"review", 0},
        {"min_coverage", min_coverage}, {"analysis_edge", analysis_edge},
        {"generation_prompt", actual_prompt},
        {"new_anchor_sampling_steps", sampling_steps},
        {"motion_mode", motion_mode}, {"raft_device", learned ? Json(RaftWorker::device()) : Json(nullptr)},
        {"raft_pair_calls", 0}, {"ebsynth_calls", 0}, {"ebsynth_seconds", 0.0},
        {"generation_seconds", 0.0},
        {"phase", "propagating"}, {"complete", false}
    };
    if (adaptive)
    {
        report["adaptive_keyframes"] = 0;
        report["budget_limited_frames"] = 0;
        report["deferred_frames"] = 0;
        report["anchor_frames"] = Json::array();
        report["max_flux_calls"] = max_flux_calls;
        if (!segmentation)
        {
            report["unlimited_flux_calls"] = unlimited_flux_calls;
        }
        report["reserved_scene_calls"] = needed;
        report["adaptive_settings"] = {
            {"min_gap", adaptive->min_gap}, {"max_gap", adaptive->max_gap},
            {"local_risk_threshold", adaptive->local_risk_threshold},
            {"motion_threshold_px", adaptive->motion_threshold_px},
            {"preserve_background", adaptive->preserve_background}
        };
    }
    if (segmentation)
    {
        report["segmentation_model"] = "LR-ASPP MobileNetV3 / CPU";
        report["segmentation_settings"] = {{"threshold", segmentation->threshold},
            {"guard_px", segmentation->guard_px}, {"reuse_refresh", segmentation->reuse_refresh}};
        report["segmentation_calls"] = 0;
        report["reused_refreshes"] = 0;
        report["segmentation_seconds"] = 0.0;
    }
    auto worker_info = SharedGeneration::hardware();
    worker_info.update({{"feature", segmentation ? "segmentation" : adaptive ? "adaptive" : "propagation"},
        {"source", source.filename().string()}, {"long_edge", long_edge},
        {"sampling_steps", sampling_steps}, {"motion_mode", motion_mode},
        {"analysis_edge", analysis_edge}, {"cooldown_every_frames", cooldown.every_frames},
        {"cooldown_seconds", cooldown.seconds}});
    SharedGeneration::Claim claim(output, range, std::move(worker_info), [&]
    {
        const auto other = SharedGeneration::metadata_path(output);
        if ((!other.empty() && other != path) || regular(output / ".batch_config.txt"))
        {
            throw std::invalid_argument("Choose an output belonging to the same generation feature.");
        }
        const auto existing = PropagationOutputPolicy::inspect_frames(output, frames.size());
        Json prior;
        if (regular(path))
        {
            prior = SharedGeneration::read_json(path);
            if (prior.at("input_project").get<std::string>() != source.filename().string() ||
                (prior.contains("source_frames") && prior.at("source_frames").get<std::size_t>() != frames.size()))
            {
                throw std::invalid_argument("Existing output belongs to another source project or inventory.");
            }
        }
        else if (existing)
        {
            throw std::invalid_argument("Existing frames need a report from this generation feature.");
        }
        const auto signature = FixedFrameReport::signature(source / "scenes.csv");
        const auto source_dimensions = PropagationOutputPolicy::png_dimensions(frames.front());
        if (prior.contains("source_signature") &&
            (prior.at("source_signature") != signature ||
             prior.at("source_width") != source_dimensions.width ||
             prior.at("source_height") != source_dimensions.height))
        {
            throw std::invalid_argument("Source scene manifest or resolution differs from shared output.");
        }
        if (prior.contains("project_report_version") && prior.at("project_report_version") == 3)
        {
            existing_size = cv::Size(prior.at("width").get<int>(), prior.at("height").get<int>());
        }
        else if (existing)
        {
            existing_size = cv::Size(existing->width, existing->height);
        }
        if (!existing_size.empty())
        {
            if (long_edge != std::max(existing_size.width, existing_size.height) ||
                (existing && (existing->width != existing_size.width || existing->height != existing_size.height)))
            {
                throw std::invalid_argument("Match the existing shared output resolution.");
            }
        }
        else
        {
            const auto first_donor = baseline / frames[range.first].filename();
            if (reuse && regular(first_donor))
            {
                const auto size = PropagationOutputPolicy::png_dimensions(first_donor);
                existing_size = cv::Size(size.width, size.height);
            }
            else
            {
                const auto scale = static_cast<double>(long_edge) /
                    std::max(source_dimensions.width, source_dimensions.height);
                const auto align = [](double value)
                {
                    return std::max(32, static_cast<int>(std::lround(value / 32.0)) * 32);
                };
                existing_size = cv::Size(align(source_dimensions.width * scale),
                                         align(source_dimensions.height * scale));
            }
        }
        for (std::size_t id = 0; id < scenes.size(); ++id)
        {
            if (!scene_reuse[id])
            {
                continue;
            }
            const auto selected = intersect_batch_frame_ranges(range, {scenes[id].first_frame, scenes[id].last_frame});
            const auto dims = PropagationOutputPolicy::png_dimensions(baseline / frames[selected->first].filename());
            if (dims.width != existing_size.width || dims.height != existing_size.height)
            {
                throw std::invalid_argument("Donor anchor resolution differs from shared output.");
            }
        }
        for (const auto& active : SharedGeneration::list(output))
        {
            if (active.value("feature", std::string{}) !=
                (segmentation ? "segmentation" : adaptive ? "adaptive" : "propagation") ||
                prior.is_null() || prior.value("generation_prompt", actual_prompt) != actual_prompt)
            {
                throw std::invalid_argument("Concurrent workers must use the same generation feature and prompt.");
            }
        }

        PropagationReport::Rows legacy;
        if (!regular(csv_path) && prior.contains("rows"))
        {
            legacy = PropagationReport::read_rows(prior, [&](std::size_t index, const Json& row)
            {
                return index < frames.size() && row.at("name") == frames[index].filename().string() &&
                    regular(output / frames[index].filename());
            });
        }
        fs::create_directories(work);
        if (segmentation)
        {
            fs::create_directories(work / "masks");
        }
        FixedFrameReport::Store::initialize(csv_path, frames.size(), legacy);
        // Project metadata is small and is changed only under registration or
        // the exclusive final-check reservation. There are no frame rows in it.
        Json metadata = report;
        for (const auto* field : {"total_frames", "processed_frames", "first_frame", "last_frame",
            "flux_calls", "new_keyframes", "reused_keyframes", "propagated_frames", "review",
            "raft_pair_calls", "ebsynth_calls", "ebsynth_seconds", "generation_seconds",
            "max_flux_calls", "unlimited_flux_calls", "reserved_scene_calls", "anchor_frames",
            "adaptive_keyframes", "budget_limited_frames", "deferred_frames",
            "segmentation_calls", "segmentation_seconds", "reused_refreshes"})
        {
            metadata.erase(field);
        }
        metadata["project_report_version"] = 3;
        metadata["record_bytes"] = FixedFrameReport::record_bytes;
        metadata["width"] = existing_size.width;
        metadata["height"] = existing_size.height;
        metadata["source_width"] = source_dimensions.width;
        metadata["source_height"] = source_dimensions.height;
        metadata["source_signature"] = signature;
        PropagationOutputPolicy::require_regular_or_missing(old_consistency);
        fs::remove(old_consistency);
        SharedGeneration::atomic_json(path, metadata);
    });
    FixedFrameReport::Store csv(csv_path, frames.size(), true);
    const auto scratch = work / ("worker-" + claim.id());
    fs::create_directory(scratch);
    const auto save_status = [&]
    {
        claim.update({{"progress", report.at("processed_frames")},
            {"flux_calls", report.at("flux_calls")}, {"max_flux_calls", max_flux_calls},
            {"unlimited_flux_calls", unlimited_flux_calls},
            {"reserved_scene_calls", report.value("reserved_scene_calls", std::size_t{0})}});
    };
    save_status();
    std::cout << "Shared worker " << claim.id() << " reserved frames " << range.first << "-" << range.last << '\n';
    std::cout << "Propagated 0/" << count << " frames; " << needed
              << " new scene anchors required.\n";

    try
    {
        using Clock = std::chrono::steady_clock;
        RaftWorker raft;
        std::unique_ptr<ForegroundBackgroundEngine> layer_engine;
        MotionLayerFrame anchor_layer, previous_layer;
        if (segmentation)
        {
            layer_engine = std::make_unique<ForegroundBackgroundEngine>(*segmentation);
        }
        const auto infer_layer = [&](const cv::Mat& image)
        {
            const auto start = Clock::now();
            auto mask = layer_engine->foreground(image);
            report["segmentation_calls"] = layer_engine->calls();
            report["segmentation_seconds"] = report.at("segmentation_seconds").get<double>() +
                std::chrono::duration<double>(Clock::now() - start).count();
            return mask;
        };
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
        cv::Size source_size, render_size = existing_size, small_size;
        cv::Mat anchor_source, anchor_cartoon, previous_source, previous_cartoon, previous_mask;
        std::size_t scene_id = 0;
        std::size_t anchor_index = 0;
        std::size_t remaining_scene_calls = needed;
        bool pending_refresh = false;
        AdaptiveKeyframeMetrics pending_metrics;
        cv::Mat pending_background, pending_repair;
        bool pending_camera_supported = false;
        // One generation path shared by scene starts and adaptive refreshes.
        const auto generate_anchor = [&](std::size_t index, int generation_edge)
        {
            if (report.at("flux_calls").get<std::size_t>() >= max_flux_calls)
            {
                throw std::runtime_error("FLUX budget exhausted.");
            }
            raft.stop();
            const auto candidate = scratch / "keyframe.png";
            update_count(report, "flux_calls");
            save_status();
            BatchOutputPolicy::replace_frame(candidate, [&](const fs::path& temporary)
            {
                if (BatchImageGenerator::generate_single(frames[index], temporary,
                        actual_prompt, generation_edge, 1) != 0)
                {
                    throw std::runtime_error("FLUX keyframe generation failed.");
                }
            });
            auto image = load(candidate);
            fs::remove(candidate);
            return image;
        };
        for (std::size_t i = range.first; i <= range.last; ++i)
        {
            claim.ensure_active();
            const auto frame_started = Clock::now();
            const auto raft_before = report.at("raft_pair_calls").get<std::size_t>();
            const auto synth_before = report.at("ebsynth_seconds").get<double>();
            const auto mask_calls_before = report.value("segmentation_calls", std::size_t{0});
            const auto mask_seconds_before = report.value("segmentation_seconds", 0.0);
            while (i > scenes.at(scene_id).last_frame)
            {
                ++scene_id;
            }
            const auto& scene = scenes.at(scene_id);
            const auto raw = load(frames[i]);
            if (i == range.first)
            {
                source_size = raw.size();
                small_size = analysis_size(source_size, analysis_edge);
            }
            if (raw.size() != source_size)
            {
                throw std::runtime_error("Input frame dimensions changed.");
            }
            const auto current = resize_source(raw, small_size);
            MotionLayerFrame current_layer;
            const bool new_scene = i == range.first || i == scene.first_frame;
            const bool repeated = layer_engine && !new_scene && cv::norm(previous_source, current, cv::NORM_INF) == 0.0;
            if (layer_engine)
            {
                current_layer.foreground = repeated ? previous_layer.foreground : infer_layer(current);
                current_layer.guard = layer_engine->guard(current_layer.foreground, {});
            }
            bool refreshed = false;
            PropagationResult result;
            std::string method;
            AdaptiveKeyframeMetrics metrics;
            AdaptiveKeyframeDecision decision;
            double retained_background = 0.0;
            const std::size_t age_before = new_scene ? 0 : i - anchor_index;
            const auto destination = output / frames[i].filename();

            if (new_scene)
            {
                const auto existing = baseline / frames[i].filename();
                if (scene_reuse.at(scene_id))
                {
                    anchor_cartoon = load(existing);
                    method = "reused_keyframe";
                    update_count(report, "reused_keyframes");
                }
                else
                {
                    --remaining_scene_calls;
                    if (adaptive)
                    {
                        report["reserved_scene_calls"] = remaining_scene_calls;
                    }
                    anchor_cartoon = generate_anchor(i, render_size.empty() ? long_edge : std::max(render_size.width, render_size.height));
                    method = "new_keyframe";
                    update_count(report, "new_keyframes");
                }
                if (i == range.first)
                {
                    if (render_size.empty())
                    {
                        render_size = anchor_cartoon.size();
                    }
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
                anchor_index = i;
                pending_refresh = false;
                if (adaptive)
                {
                    report["anchor_frames"].push_back(i);
                    decision.reason = "scene_start";
                }
                anchor_source = current;
                result.image = anchor_cartoon.clone();
                result.confidence = cv::Mat(small_size, CV_8UC1, cv::Scalar(255));
                result.coverage = result.anchor_coverage = 1.0;
            }
            else
            {
                const MotionLayerInput layers{anchor_layer, previous_layer, current_layer};
                result = MotionPropagationEngine::propagate(anchor_source, anchor_cartoon,
                             current, previous_source, previous_cartoon, previous_mask,
                             analyzer, synthesize || adaptive != nullptr, layer_engine ? &layers : nullptr);
                method = "propagated";
                if (adaptive)
                {
                    metrics = AdaptiveKeyframeEngine::measure(result, previous_source, current, *adaptive);
                    // Exact repeats are generally free, but do not perpetuate
                    // a known bad warp if it was previously deferred by min gap.
                    if (metrics.unchanged && pending_refresh)
                    {
                        metrics = pending_metrics;
                        metrics.unchanged = false;
                        result.background_mask = pending_background;
                        result.repair_mask = pending_repair;
                        result.camera_supported = pending_camera_supported;
                    }
                    // A cached same-frame donor does not consume the reserved
                    // FLUX budget. Policy still applies its normal gap/risk rules.
                    const auto cached_path = baseline / frames[i].filename();
                    const bool cached_refresh = segmentation && segmentation->reuse_refresh &&
                        reuse && regular(cached_path);
                    decision = AdaptiveKeyframePolicy::decide(*adaptive, metrics,
                        age_before, min_coverage,
                        cached_refresh ? 0 : report.at("flux_calls").get<std::size_t>(),
                        cached_refresh ? 1 : max_flux_calls, cached_refresh ? 0 : remaining_scene_calls);
                    if (decision.generate)
                    {
                        std::cout << (cached_refresh ? "Reused segmented anchor at frame " : "Adaptive FLUX anchor at frame ") << i << " | "
                                  << decision.reason << " | previous anchor " << anchor_index << '\n';
                        // Match the actual initial keyframe when a previously generated
                        // scene start is reused at another configured long edge.
                        auto fresh = cached_refresh ? load(cached_path) :
                            generate_anchor(i, std::max(render_size.width, render_size.height));
                        if (fresh.size() != render_size || fresh.type() != anchor_cartoon.type())
                        {
                            throw std::runtime_error("Adaptive anchor size differs from first keyframe.");
                        }
                        if (layer_engine)
                        {
                            // The fresh stylized silhouette can be wider than the source.
                            // Never paste old background over a new person's arm or hair.
                            current_layer.cartoon = infer_layer(resize_source(fresh, small_size));
                            current_layer.guard = layer_engine->guard(current_layer.foreground, current_layer.cartoon);
                            if (!result.background_mask.empty())
                            {
                                result.background_mask = result.background_mask.clone();
                                result.background_mask.setTo(cv::Scalar(0), current_layer.guard);
                            }
                        }
                        if (adaptive->preserve_background)
                        {
                            retained_background = AdaptiveKeyframeEngine::preserve_static_background(result, fresh);
                        }
                        refreshed = true;
                        anchor_source = current;
                        anchor_cartoon = fresh;
                        anchor_index = i;
                        result.image = fresh.clone();
                        result.confidence = cv::Mat(small_size, CV_8UC1, cv::Scalar(255));
                        result.coverage = result.anchor_coverage = 1.0;
                        result.history_coverage = 0.0;
                        // A new anchor provides pixels but is not proof of accuracy.
                        if (cached_refresh)
                        {
                            method = "segmented_reused_anchor";
                            update_count(report, "reused_keyframes");
                            update_count(report, "reused_refreshes");
                        }
                        else
                        {
                            method = "adaptive_keyframe";
                            update_count(report, "new_keyframes");
                            update_count(report, "adaptive_keyframes");
                        }
                        report["anchor_frames"].push_back(i);
                    }
                    else if (decision.budget_limited)
                    {
                        update_count(report, "budget_limited_frames");
                    }
                    else if (decision.requested)
                    {
                        update_count(report, "deferred_frames");
                    }
                    pending_refresh = decision.requested && !decision.generate;
                    if (pending_refresh)
                    {
                        pending_metrics = metrics;
                        pending_background = result.background_mask;
                        pending_repair = result.repair_mask;
                        pending_camera_supported = result.camera_supported;
                    }
                }
                if (synthesize)
                {
                    const auto synthesis_start = Clock::now();
                    EbSynthEngine::repair(anchor_source, anchor_cartoon, current, result,
                                          scratch / ("ebsynth_work_" + std::to_string(
                                              std::chrono::duration_cast<std::chrono::microseconds>(
                                                  Clock::now().time_since_epoch()).count())));
                    if (result.ebsynth_applied)
                    {
                        method = "ebsynth_repair";
                        update_count(report, "ebsynth_calls");
                        report["ebsynth_seconds"] = report.at("ebsynth_seconds").get<double>() +
                            std::chrono::duration<double>(Clock::now() - synthesis_start).count();
                    }
                }
                if (method != "adaptive_keyframe" && method != "segmented_reused_anchor")
                {
                    update_count(report, "propagated_frames");
                }
            }

            if (layer_engine)
            {
                // Infer the actual output silhouette as well as the original.
                // For an unchanged repeated output reuse the previous mask.
                if (current_layer.cartoon.empty())
                {
                    if (repeated && cv::norm(previous_cartoon, result.image, cv::NORM_INF) == 0.0)
                    {
                        current_layer.cartoon = previous_layer.cartoon;
                    }
                    else
                    {
                        current_layer.cartoon = infer_layer(resize_source(result.image, small_size));
                    }
                    current_layer.guard = layer_engine->guard(current_layer.foreground, current_layer.cartoon);
                }
                if (new_scene || refreshed)
                {
                    anchor_layer = current_layer;
                }
                previous_layer = current_layer;
                cv::Mat locked = result.background_mask.clone();
                if (!locked.empty())
                {
                    locked.setTo(cv::Scalar(0), current_layer.guard);
                }
                ForegroundBackgroundEngine::write_preview(
                    ForegroundBackgroundEngine::mask_path(output, frames[i].filename().string()),
                    current, current_layer.foreground, current_layer.guard, locked);
            }

            // Patch synthesis is an estimate, not proof of geometry. Always
            // expose reconstructed frames for human review.
            const bool review = result.coverage < min_coverage || result.ebsynth_applied ||
                (adaptive && decision.requested) || (segmentation && !refreshed && result.layer_conflict > 0.005);
            if (review)
            {
                update_count(report, "review");
            }
            claim.ensure_active();
            if (regular(destination))
            {
                // A crash during replacement must not leave stale metrics
                // claiming to represent a different PNG.
                csv.clear(i);
            }
            save_png(destination, result.image);
            Json row{
                {"frame", i}, {"name", frames[i].filename().string()}, {"scene", scene_id},
                {"anchor_frame", anchor_index}, {"method", method},
                {"coverage", result.coverage}, {"anchor_coverage", result.anchor_coverage},
                {"history_coverage", result.history_coverage}, {"background_lock", result.background_lock},
                {"camera_dx", result.camera_supported ? Json(result.camera_dx) : Json(nullptr)},
                {"camera_dy", result.camera_supported ? Json(result.camera_dy) : Json(nullptr)},
                {"ebsynth_applied", result.ebsynth_applied},
                {"synthesis_fraction", result.synthesis_fraction},
                {"status", review ? "review" : "pass"},
                {"motion_mode", motion_mode}, {"analysis_edge", analysis_edge},
                {"new_anchor_sampling_steps", sampling_steps},
                {"raft_pair_calls", report.at("raft_pair_calls").get<std::size_t>() - raft_before},
                {"ebsynth_seconds", report.at("ebsynth_seconds").get<double>() - synth_before}
            };
            if (adaptive)
            {
                row["anchor_age"] = i - anchor_index;
                row["age_before"] = age_before;
                row["trigger"] = decision.reason;
                row["local_risk"] = metrics.local_risk;
                row["risk_fraction"] = metrics.risk_fraction;
                row["local_motion"] = metrics.local_motion;
                row["pre_refresh_anchor_coverage"] = metrics.anchor_coverage;
                row["retained_background"] = retained_background;
                row["budget_limited"] = decision.budget_limited;
                row["anchor_deferred"] = decision.requested && !decision.generate && !decision.budget_limited;
            }
            if (layer_engine)
            {
                row["foreground_fraction"] = ForegroundBackgroundEngine::fraction(current_layer.foreground);
                row["protected_fraction"] = ForegroundBackgroundEngine::fraction(current_layer.guard);
                row["layer_conflict"] = result.layer_conflict;
                row["mask_preview"] = true;
                row["segmentation_calls"] = report.at("segmentation_calls").get<std::size_t>() - mask_calls_before;
                row["segmentation_seconds"] = report.at("segmentation_seconds").get<double>() - mask_seconds_before;
            }
            row["generation_seconds"] = std::chrono::duration<double>(Clock::now() - frame_started).count();
            row["worker_id"] = claim.id();
            claim.ensure_active();
            csv.put(i, row);
            const auto processed = i - range.first + 1;
            report["processed_frames"] = processed;
            previous_source = current;
            previous_cartoon = result.image;
            previous_mask = result.confidence;
            // Persist the replacement together with its row before the next
            // frame or cooldown starts, including during a partial run.
            save_status();
            std::cout << "Propagated " << processed << "/" << count << " frames | "
                      << method << " | coverage " << result.coverage * 100.0 << "%\n";
            const bool cooling = cooldown.due(processed, processed < count);
            if (cooling)
            {
                claim.update({{"state", "cooling"}, {"cooldown_deadline_ms",
                    SharedGeneration::now_ms() + static_cast<std::int64_t>(cooldown.seconds) * 1000}});
            }
            cooldown.after_frame(processed, processed < count, [&]
            {
                raft.stop();
                if (layer_engine)
                {
                    layer_engine->stop();
                }
            });
            if (cooling)
            {
                claim.update({{"state", "running"}, {"cooldown_deadline_ms", 0}});
            }
        }

        raft.stop();
        if (layer_engine)
        {
            layer_engine->stop();
        }
        fs::remove_all(scratch);
        if (claim.begin_final_check())
        {
            if (TemporalConsistencyEngine::run(input, output, 0, analysis_edge, 80.0, false, true) != 0)
            {
                throw std::runtime_error("Consistency check failed.");
            }
            claim.finish();
        }
        else
        {
            std::cout << "Other shared workers remain. Consistency will run after the last worker finishes.\n";
        }
    }
    catch (...)
    {
        std::error_code ec;
        fs::remove_all(scratch, ec);
        throw;
    }
    return 0;
}
