#include "GenerationWorkSettings.hpp"
#include "LocalRegionCorrectionEngine.hpp"
#include "LocalRegionPatch.hpp"
#include "BatchImageGenerator.hpp"
#include "OpticalFlowEngine.hpp"
#include "SceneDetector.hpp"

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <regex>
#include <stdexcept>
#include <utility>

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace
{
void no_link(const fs::path& path)
{
    if (fs::is_symlink(fs::symlink_status(path)))
    {
        throw std::invalid_argument("Symbolic links are not supported: " + path.string());
    }
}

bool regular(const fs::path& path)
{
    no_link(path);
    return fs::is_regular_file(path);
}

bool frame_name(const std::string& name)
{
    static const std::regex pattern(R"(frame_[0-9]{8}\.png)");
    return std::regex_match(name, pattern);
}

void require_directory(const fs::path& path)
{
    no_link(path);
    if (!fs::is_directory(path))
    {
        throw std::invalid_argument("Missing project: " + path.string());
    }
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
        throw std::runtime_error("Cannot decode frame: " + path.string());
    }
    return image;
}

void write_report(const fs::path& path, const Json& report)
{
    no_link(path.parent_path());
    fs::create_directories(path.parent_path());
    const auto temp = path.parent_path() / "report.tmp";
    no_link(temp);
    no_link(path);
    std::ofstream out(temp, std::ios::trunc);
    out << report.dump() << '\n';
    out.close();
    if (!out)
    {
        throw std::runtime_error("Cannot write local region report.");
    }
    fs::rename(temp, path);
}

cv::Size analysis_size(cv::Size size, int edge)
{
    const double scale = std::min(1.0, static_cast<double>(edge) / std::max(size.width, size.height));
    return {std::max(8, cvRound(size.width * scale)), std::max(8, cvRound(size.height * scale))};
}

cv::Mat resized(const cv::Mat& image, cv::Size size)
{
    cv::Mat result;
    cv::resize(image, result, size, 0, 0, cv::INTER_AREA);
    return result;
}

cv::Rect scale_rect(const cv::Rect& box, cv::Size from, cv::Size to)
{
    const int x = static_cast<int>(std::floor(static_cast<double>(box.x) * to.width / from.width));
    const int y = static_cast<int>(std::floor(static_cast<double>(box.y) * to.height / from.height));
    const int right = static_cast<int>(std::ceil(static_cast<double>(box.x + box.width) * to.width / from.width));
    const int bottom = static_cast<int>(std::ceil(static_cast<double>(box.y + box.height) * to.height / from.height));
    return cv::Rect(x, y, right - x, bottom - y) & cv::Rect(0, 0, to.width, to.height);
}

Json rectangle(const cv::Rect& box)
{
    return {{"x", box.x}, {"y", box.y}, {"width", box.width}, {"height", box.height}};
}

struct SourceFrame
{
    fs::path path;
    std::size_t scene = 0;
};

class Sequence
{
public:
    Sequence(const fs::path& source, const fs::path& generated)
    {
        require_directory(source);
        require_directory(generated);
        const auto manifest = source / "scenes.csv";
        if (!regular(manifest))
        {
            throw std::invalid_argument("Run scene detection on the original project first.");
        }
        const auto original = SceneDetector::list_frames(source);
        const auto scenes = SceneDetector::read_manifest(manifest, original.size());
        if (original.empty() || scenes.empty())
        {
            throw std::invalid_argument("Source project or scenes are empty.");
        }
        std::size_t scene = 0;
        for (std::size_t i = 0; i < original.size(); ++i)
        {
            while (i > scenes.at(scene).last_frame)
            {
                ++scene;
            }
            no_link(original[i]);
            const auto name = original[i].filename().string();
            if (frame_name(name))
            {
                sources.emplace(name, SourceFrame{original[i], scene});
            }
        }
        for (const auto& entry : fs::directory_iterator(generated))
        {
            const auto name = entry.path().filename().string();
            if (!frame_name(name))
            {
                continue;
            }
            no_link(entry.path());
            if (entry.is_regular_file())
            {
                frames.emplace(name, entry.path());
            }
        }
        if (frames.empty())
        {
            throw std::invalid_argument("Generated project has no PNG frames.");
        }
    }

    std::vector<std::string> neighbours(const std::string& name) const
    {
        std::vector<std::string> result;
        const auto current = sources.find(name);
        const auto frame = frames.find(name);
        if (current == sources.end() || frame == frames.end())
        {
            return result;
        }
        const auto number = std::stoi(name.substr(6, 8));
        const auto add = [&](const auto& it)
        {
            if (it != frames.end())
            {
                const auto source = sources.find(it->first);
                if (source != sources.end() && source->second.scene == current->second.scene &&
                    std::abs(std::stoi(it->first.substr(6, 8)) - number) == 1)
                {
                    result.push_back(it->first);
                }
            }
        };
        if (frame != frames.begin())
        {
            add(std::prev(frame));
        }
        add(std::next(frame));
        return result;
    }

    std::map<std::string, SourceFrame> sources;
    std::map<std::string, fs::path> frames;

};

cv::Mat color_error(const cv::Mat& a, const cv::Mat& b)
{
    cv::Mat difference;
    cv::absdiff(a, b, difference);
    cv::Mat result(a.size(), CV_32FC1);
    for (int y = 0; y < a.rows; ++y)
    {
        const auto* d = difference.ptr<cv::Vec3b>(y);
        auto* out = result.ptr<float>(y);
        for (int x = 0; x < a.cols; ++x)
        {
            out[x] = (d[x][0] + d[x][1] + d[x][2]) / 765.0f;
        }
    }
    return result;
}

struct PairSignal
{
    MotionField source_flow;
    cv::Mat source_error;
    cv::Mat prediction;
    cv::Mat error;
};

PairSignal signal(const cv::Mat& source_neighbour, const cv::Mat& source_current,
    const cv::Mat& cartoon_neighbour, const cv::Mat& cartoon_current)
{
    PairSignal result;
    result.source_flow = OpticalFlowEngine::analyze(source_neighbour, source_current);
    result.source_error = color_error(
        OpticalFlowEngine::warp_previous(source_neighbour, result.source_flow), source_current);
    result.prediction = OpticalFlowEngine::warp_previous(cartoon_neighbour, result.source_flow);
    result.error = color_error(result.prediction, cartoon_current);
    return result;
}

cv::Mat risk_map(const PairSignal& pair, const cv::Mat& cartoon_neighbour,
    const cv::Mat& cartoon_current)
{
    const auto generated_flow = OpticalFlowEngine::analyze(cartoon_neighbour, cartoon_current);
    cv::Mat risk = cv::Mat::zeros(cartoon_current.size(), CV_32FC1);
    const double scale = 640.0 / std::max(risk.rows, risk.cols);
    for (int y = 0; y < risk.rows; ++y)
    {
        for (int x = 0; x < risk.cols; ++x)
        {
            if (!pair.source_flow.valid_mask.at<unsigned char>(y, x))
            {
                continue;
            }
            const float excess = std::max(0.0f, pair.error.at<float>(y, x) -
                1.25f * pair.source_error.at<float>(y, x));
            float motion = 0.0f;
            if (generated_flow.valid_mask.at<unsigned char>(y, x) &&
                pair.source_flow.texture_mask.at<unsigned char>(y, x) &&
                generated_flow.texture_mask.at<unsigned char>(y, x))
            {
                const auto delta = generated_flow.backward.at<cv::Vec2f>(y, x) -
                    pair.source_flow.backward.at<cv::Vec2f>(y, x);
                motion = static_cast<float>(std::min(1.0, std::hypot(delta[0], delta[1]) * scale / 12.0));
            }
            // Evidence of extra appearance change OR motion that is not
            // supported by the source. This is not an anatomy detector.
            risk.at<float>(y, x) = std::max(excess, 0.5f * motion);
        }
    }
    return risk;
}

Json regions_from_risk(const cv::Mat& risk, cv::Size full, double threshold)
{
    cv::Mat mask;
    cv::compare(risk, cv::Scalar(threshold), mask, cv::CMP_GE);
    const auto kernel = cv::getStructuringElement(cv::MORPH_ELLIPSE, {7, 7});
    cv::morphologyEx(mask, mask, cv::MORPH_CLOSE, kernel);
    cv::dilate(mask, mask, kernel);
    cv::Mat labels, stats, centers;
    const int count = cv::connectedComponentsWithStats(mask, labels, stats, centers);
    std::vector<std::pair<double, cv::Rect>> boxes;
    const int pad = std::max(6, cvRound(12.0 * std::max(risk.cols, risk.rows) / 640.0));
    for (int i = 1; i < count; ++i)
    {
        if (stats.at<int>(i, cv::CC_STAT_AREA) < std::max(24.0, risk.total() * 0.00025))
        {
            continue;
        }
        const cv::Rect box = cv::Rect(stats.at<int>(i, cv::CC_STAT_LEFT) - pad,
            stats.at<int>(i, cv::CC_STAT_TOP) - pad,
            stats.at<int>(i, cv::CC_STAT_WIDTH) + 2 * pad,
            stats.at<int>(i, cv::CC_STAT_HEIGHT) + 2 * pad) & cv::Rect(0, 0, risk.cols, risk.rows);
        // A global camera/geometry difference needs manual review, not an
        // automatic replacement of essentially the whole picture.
        if (box.area() > risk.total() * 0.45)
        {
            continue;
        }
        double peak = 0;
        cv::minMaxLoc(risk(box), nullptr, &peak);
        boxes.emplace_back(peak, box);
    }
    std::sort(boxes.begin(), boxes.end(), [](const auto& a, const auto& b)
    {
        return a.first > b.first;
    });
    Json result = Json::array();
    for (std::size_t i = 0; i < std::min<std::size_t>(8, boxes.size()); ++i)
    {
        auto item = rectangle(scale_rect(boxes[i].second, risk.size(), full));
        item["risk"] = boxes[i].first;
        result.push_back(item);
    }
    return result;
}

void check_analysis_edge(int edge)
{
    if (edge < 160 || edge > 1280)
    {
        throw std::invalid_argument("Analysis edge must be 160..1280.");
    }
}

std::string resolve_prompt(const fs::path& baseline, const std::string& override_prompt)
{
    if (!override_prompt.empty())
    {
        return override_prompt;
    }
    for (const auto* name : {".geometry", ".segmentation", ".adaptive", ".propagation"})
    {
        const auto dir = baseline / name;
        no_link(dir);
        const auto path = dir / "report.json";
        if (regular(path) && fs::file_size(path) <= 64 * 1024 * 1024)
        {
            std::ifstream in(path);
            const auto report = Json::parse(in);
            const auto prompt = report.value("generation_prompt", std::string{});
            if (!prompt.empty())
            {
                return prompt;
            }
        }
    }
    return BatchImageGenerator::default_prompt();
}

struct Validation
{
    double before = 0;
    double after = 0;
    double support = 0;
    double motion_before = 0;
    double motion_after = 0;
    std::size_t motion_samples = 0;
};

// Measure the same source-motion prediction against both versions. A local
// error reduction is evidence of temporal improvement, not proof of anatomy.
Validation evaluate(const Sequence& sequence, const fs::path& output,
    const std::string& name, const cv::Mat& before_full, const cv::Mat& after_full,
    const cv::Rect& region, int edge)
{
    const auto size = analysis_size(before_full.size(), edge);
    const auto roi = scale_rect(region, before_full.size(), size);
    const auto source = resized(load(sequence.sources.at(name).path), size);
    const auto before = resized(before_full, size);
    const auto after = resized(after_full, size);
    double before_sum = 0, after_sum = 0;
    std::size_t supported = 0, total = 0, motion_samples = 0;
    double motion_before = 0, motion_after = 0;
    const double motion_scale = 640.0 / std::max(size.width, size.height);
    for (const auto& neighbour : sequence.neighbours(name))
    {
        const auto src = resized(load(sequence.sources.at(neighbour).path), size);
        const auto old_neighbour = resized(load(sequence.frames.at(neighbour)), size);
        const auto new_neighbour = resized(load(output / neighbour), size);
        const auto old_signal = signal(src, source, old_neighbour, before);
        const auto new_prediction = OpticalFlowEngine::warp_previous(new_neighbour, old_signal.source_flow);
        const auto new_error = color_error(new_prediction, after);
        const auto mask = old_signal.source_flow.valid_mask(roi);
        const auto pixels = cv::countNonZero(mask);
        // Weighted means use the same valid support in both measurements.
        before_sum += cv::mean(old_signal.error(roi), mask)[0] * pixels;
        after_sum += cv::mean(new_error(roi), mask)[0] * pixels;
        supported += pixels;
        total += roi.area();
        const auto old_flow = OpticalFlowEngine::analyze(old_neighbour, before);
        const auto new_flow = OpticalFlowEngine::analyze(new_neighbour, after);
        for (int y = roi.y; y < roi.y + roi.height; ++y)
        {
            for (int x = roi.x; x < roi.x + roi.width; ++x)
            {
                if (!old_signal.source_flow.valid_mask.at<unsigned char>(y, x) ||
                    !old_signal.source_flow.texture_mask.at<unsigned char>(y, x) ||
                    !old_flow.valid_mask.at<unsigned char>(y, x) ||
                    !new_flow.valid_mask.at<unsigned char>(y, x) ||
                    !old_flow.texture_mask.at<unsigned char>(y, x) ||
                    !new_flow.texture_mask.at<unsigned char>(y, x))
                {
                    continue;
                }
                const auto expected = old_signal.source_flow.backward.at<cv::Vec2f>(y, x);
                const auto a = old_flow.backward.at<cv::Vec2f>(y, x) - expected;
                const auto b = new_flow.backward.at<cv::Vec2f>(y, x) - expected;
                if (std::isfinite(a[0]) && std::isfinite(a[1]) && std::isfinite(b[0]) && std::isfinite(b[1]))
                {
                    motion_before += std::hypot(a[0], a[1]) * motion_scale;
                    motion_after += std::hypot(b[0], b[1]) * motion_scale;
                    ++motion_samples;
                }
            }
        }
    }
    return {supported ? before_sum / supported : 0.0,
            supported ? after_sum / supported : 0.0,
            total ? static_cast<double>(supported) / total : 0.0,
            motion_samples ? motion_before / motion_samples : 0.0,
            motion_samples ? motion_after / motion_samples : 0.0,
            motion_samples};
}
}

fs::path LocalRegionCorrectionEngine::scan_report_path(const fs::path& input, const fs::path& baseline)
{
    no_link(baseline);
    const auto root = baseline / ".local_regions";
    no_link(root);
    const auto folder = root / fs::canonical(input).filename();
    no_link(folder);
    return folder / "report.json";
}

fs::path LocalRegionCorrectionEngine::correction_report_path(const fs::path& output)
{
    no_link(output);
    const auto folder = output / ".local_correction";
    no_link(folder);
    return folder / "report.json";
}

int LocalRegionCorrectionEngine::scan(const fs::path& input, const fs::path& baseline,
    std::size_t max_frames, int analysis_edge, double sensitivity)
{
    check_analysis_edge(analysis_edge);
    if (max_frames > 50000 || !std::isfinite(sensitivity) || sensitivity < 0.03 || sensitivity > 0.5)
    {
        throw std::invalid_argument("Invalid local scan settings.");
    }
    const Sequence sequence(input, baseline);
    const auto path = scan_report_path(input, baseline);
    const auto range = GenerationWorkSettings::range_from_environment();
    if (range)
    {
        (void)resolve_batch_frame_range(sequence.sources.size(), 0, range);
    }
    const auto cooldown = GenerationWorkSettings::CooldownSettings::from_environment();
    const auto in_range = [&](const std::string& name)
    {
        return GenerationWorkSettings::contains(range, static_cast<std::size_t>(std::stoul(name.substr(6, 8))));
    };
    const auto available = static_cast<std::size_t>(std::count_if(sequence.frames.begin(), sequence.frames.end(),
        [&](const auto& entry) { return in_range(entry.first); }));
    const auto total = std::min(available, max_frames ? max_frames : std::size_t{50000});
    if (total == 0)
    {
        throw std::invalid_argument("No generated frames inside selected range.");
    }
    Json report = {{"complete", false}, {"input_project", input.filename().string()},
        {"baseline_project", baseline.filename().string()}, {"total_frames", total},
        {"analysis_edge", analysis_edge}, {"sensitivity", sensitivity},
        {"flagged_frames", 0}, {"regions", 0}, {"rows", Json::array()}};
    std::size_t done = 0, flagged = 0, regions = 0;
    std::cout << "Local scan 0/" << total << " frames\n";
    for (const auto& [name, frame] : sequence.frames)
    {
        if (done >= total)
        {
            break;
        }
        if (!in_range(name))
        {
            continue;
        }
        const auto full = load(frame);
        const auto size = analysis_size(full.size(), analysis_edge);
        Json row = {{"name", name}, {"width", full.cols}, {"height", full.rows},
            {"neighbours", 0}, {"regions", Json::array()}};
        if (sequence.sources.contains(name))
        {
            const auto source = resized(load(sequence.sources.at(name).path), size);
            const auto cartoon = resized(full, size);
            cv::Mat risk = cv::Mat::zeros(size, CV_32FC1);
            const auto neighbours = sequence.neighbours(name);
            for (const auto& neighbour : neighbours)
            {
                const auto src = resized(load(sequence.sources.at(neighbour).path), size);
                const auto gen = resized(load(sequence.frames.at(neighbour)), size);
                const auto pair = signal(src, source, gen, cartoon);
                cv::max(risk, risk_map(pair, gen, cartoon), risk);
            }
            row["neighbours"] = neighbours.size();
            row["regions"] = regions_from_risk(risk, full.size(), sensitivity);
        }
        const auto found = row["regions"].size();
        if (found)
        {
            ++flagged;
            regions += found;
        }
        report["rows"].push_back(std::move(row));
        ++done;
        std::cout << "Local scan " << done << '/' << total << " frames | " << name
                  << " | " << found << " suspect regions\n";
        cooldown.after_frame(done, done < total);
    }
    report["flagged_frames"] = flagged;
    report["regions"] = regions;
    report["complete"] = true;
    write_report(path, report);
    return 0;
}

int LocalRegionCorrectionEngine::repair(const fs::path& input, const fs::path& baseline,
    const fs::path& donor, const fs::path& output,
    const std::vector<LocalRegionSelection>& regions, int analysis_edge,
    std::size_t max_flux_calls, const std::string& prompt)
{
    check_analysis_edge(analysis_edge);
    const Sequence sequence(input, baseline);
    const bool use_donor = donor != "-";
    if (use_donor)
    {
        require_directory(donor);
        if (fs::equivalent(donor, baseline))
        {
            throw std::invalid_argument("Choose a different donor project.");
        }
    }
    no_link(output);
    if (regions.empty() || regions.size() > 128 || max_flux_calls > 50 || fs::exists(output))
    {
        throw std::invalid_argument("Select 1..128 regions and a NEW output project.");
    }
    const auto target = fs::weakly_canonical(output).generic_string() + "/";
    for (const auto& directory : {input, baseline, use_donor ? donor : baseline})
    {
        if (target.starts_with(fs::canonical(directory).generic_string() + "/"))
        {
            throw std::invalid_argument("Output must not be inside an existing project.");
        }
    }
    const auto range = GenerationWorkSettings::range_from_environment();
    if (range)
    {
        (void)resolve_batch_frame_range(sequence.sources.size(), 0, range);
    }
    const auto cooldown = GenerationWorkSettings::CooldownSettings::from_environment();
    std::map<std::string, std::vector<cv::Rect>> grouped;
    for (const auto& selection : regions)
    {
        if (!frame_name(selection.frame) || !sequence.frames.contains(selection.frame) ||
            !sequence.sources.contains(selection.frame) || selection.x < 0 || selection.y < 0 ||
            selection.width < 4 || selection.height < 4)
        {
            throw std::invalid_argument("Invalid frame or region selection.");
        }
        if (!GenerationWorkSettings::contains(range, static_cast<std::size_t>(std::stoul(selection.frame.substr(6, 8)))))
        {
            throw std::invalid_argument("Approved region is outside the selected frame range: " + selection.frame);
        }
        grouped[selection.frame].emplace_back(selection.x, selection.y, selection.width, selection.height);
    }
    // Validate every selection and donor availability before creating the project.
    std::size_t required_flux = 0;
    for (const auto& [name, boxes] : grouped)
    {
        const auto base = load(sequence.frames.at(name));
        for (const auto& box : boxes)
        {
            if (box.x > base.cols - box.width || box.y > base.rows - box.height ||
                static_cast<double>(box.width) * box.height > base.total() * 0.8)
            {
                throw std::invalid_argument("Region is out of bounds or covers almost the entire frame: " + name);
            }
        }
        if (use_donor && regular(donor / name))
        {
            const auto image = load(donor / name);
            if (image.size() != base.size())
            {
                throw std::invalid_argument("Donor frame resolution must match baseline: " + name);
            }
        }
        else
        {
            ++required_flux;
            const int edge = std::max(base.rows, base.cols);
            if (edge < 128 || edge > 2048)
            {
                throw std::invalid_argument("Fresh FLUX donor resolution is unsupported: " + name);
            }
        }
    }
    if (required_flux > max_flux_calls)
    {
        throw std::invalid_argument("Missing donor frames. Choose a matching FLUX project or increase the explicit FLUX budget.");
    }
    const auto actual_prompt = required_flux ? resolve_prompt(baseline, prompt) : std::string{};
    if (!fs::create_directory(output))
    {
        throw std::runtime_error("Cannot create new preview project.");
    }
    const auto report_path = correction_report_path(output);
    fs::create_directory(report_path.parent_path());
    const auto scratch = report_path.parent_path() / "donor.png";
    Json report = {{"complete", false}, {"input_project", input.filename().string()},
        {"baseline_project", baseline.filename().string()}, {"output_project", output.filename().string()},
        {"donor_project", use_donor ? donor.filename().string() : ""},
        {"analysis_edge", analysis_edge}, {"flux_calls", 0}, {"rows", Json::array()},
        {"patched_frames", grouped.size()}, {"regions", regions.size()}};
    for (const auto& [name, path] : sequence.frames)
    {
        fs::copy_file(path, output / name);
    }

    std::map<std::string, std::string> methods;
    std::size_t calls = 0, done = 0;
    std::cout << "Local repair 0/" << grouped.size() << " frames\n";
    for (const auto& [name, boxes] : grouped)
    {
        auto base = load(sequence.frames.at(name));
        cv::Mat replacement;
        if (use_donor && regular(donor / name))
        {
            replacement = load(donor / name);
            methods[name] = "reuse";
        }
        else
        {
            // The existing FLUX backend renders a donor frame. Only the
            // approved region(s) enter the preview; no full-frame replacement.
            const int edge = ((std::max(base.rows, base.cols) + 31) / 32) * 32;
            if (BatchImageGenerator::generate_single(sequence.sources.at(name).path, scratch,
                    actual_prompt, edge, 1) != 0)
            {
                throw std::runtime_error("Cannot generate FLUX donor: " + name);
            }
            ++calls;
            replacement = load(scratch);
            fs::remove(scratch);
            const double ratio = (static_cast<double>(replacement.cols) / replacement.rows) /
                (static_cast<double>(base.cols) / base.rows);
            if (std::abs(ratio - 1.0) > 0.02)
            {
                throw std::runtime_error("Generated donor aspect ratio differs: " + name);
            }
            if (replacement.size() != base.size())
            {
                replacement = resized(replacement, base.size());
            }
            methods[name] = "flux";
        }
        const auto context = base.clone();
        for (const auto& box : boxes)
        {
            const auto offset = LocalRegionPatch::align(context, replacement, box);
            LocalRegionPatch::replace(base, replacement, box, offset);
        }
        if (!cv::imwrite((output / name).string(), base, {cv::IMWRITE_PNG_COMPRESSION, 3}))
        {
            throw std::runtime_error("Cannot write preview frame: " + name);
        }
        std::cout << "Local repair " << ++done << '/' << grouped.size() << " frames | " << name << '\n';
        cooldown.after_frame(done, done < grouped.size());
    }

    // Validate AFTER all patches are written, so consecutive repairs are
    // compared to their final neighbours rather than stale baseline frames.
    std::size_t review = 0, uncertain = 0;
    for (const auto& [name, boxes] : grouped)
    {
        const auto before = load(sequence.frames.at(name));
        const auto after = load(output / name);
        for (const auto& box : boxes)
        {
            const auto value = evaluate(sequence, output, name, before, after, box, analysis_edge);
            const bool appearance_worse = value.after > value.before + std::max(0.015, value.before * 0.15);
            const bool motion_worse = value.motion_samples >= 16 &&
                value.motion_after > value.motion_before + std::max(0.5, value.motion_before * 0.2);
            const std::string status = value.support < 0.2 ? "uncertain" :
                appearance_worse || motion_worse ? "review" : "pass";
            review += status == "review";
            uncertain += status == "uncertain";
            auto row = rectangle(box);
            row["name"] = name;
            row["width_frame"] = before.cols;
            row["height_frame"] = before.rows;
            row["method"] = methods.at(name);
            row["status"] = status;
            row["before"] = value.support > 0 ? Json(value.before) : Json(nullptr);
            row["after"] = value.support > 0 ? Json(value.after) : Json(nullptr);
            row["support"] = value.support;
            row["motion_before_px"] = value.motion_samples >= 16 ? Json(value.motion_before) : Json(nullptr);
            row["motion_after_px"] = value.motion_samples >= 16 ? Json(value.motion_after) : Json(nullptr);
            report["rows"].push_back(std::move(row));
        }
    }
    report["flux_calls"] = calls;
    report["review"] = review;
    report["uncertain"] = uncertain;
    report["complete"] = true;
    write_report(report_path, report);
    std::cout << "Local preview complete. " << review << " review, " << uncertain << " uncertain regions.\n";
    return 0;
}
