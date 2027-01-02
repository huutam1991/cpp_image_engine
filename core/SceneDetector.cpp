#include "SceneDetector.hpp"

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <charconv>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>

namespace fs = std::filesystem;

std::vector<fs::path> SceneDetector::list_frames(const fs::path& input_dir)
{
    if (!fs::is_directory(input_dir))
    {
        throw std::runtime_error("Input directory not found: " + input_dir.string());
    }

    std::vector<fs::path> frames;

    for (const auto& entry : fs::directory_iterator(input_dir))
    {
        if (!entry.is_regular_file())
        {
            continue;
        }

        const std::string name = entry.path().filename().string();

        if (name.size() != 18 ||
            !name.starts_with("frame_") ||
            !name.ends_with(".png"))
        {
            continue;
        }

        const bool digits = std::all_of(name.begin() + 6, name.begin() + 14,
            [](char ch)
            {
                return ch >= '0' && ch <= '9';
            });

        if (digits)
        {
            frames.push_back(entry.path());
        }
    }

    std::sort(frames.begin(), frames.end());

    if (frames.empty())
    {
        throw std::runtime_error("No frame_XXXXXXXX.png images found.");
    }

    // VideoFrameExtractor starts at zero. Reject missing frames.
    for (std::size_t i = 0; i < frames.size(); ++i)
    {
        const auto index = std::stoull(frames[i].filename().string().substr(6, 8));

        if (index != i)
        {
            throw std::runtime_error("Missing or unexpected frame index: " +
                                     std::to_string(i));
        }
    }

    return frames;
}

static cv::Mat read_thumbnail(const fs::path& path)
{
    const cv::Mat image = cv::imread(path.string(), cv::IMREAD_COLOR);

    if (image.empty())
    {
        throw std::runtime_error("Cannot read frame: " + path.string());
    }

    cv::Mat thumbnail;

    cv::resize(image, thumbnail, cv::Size(160, 90), 0, 0, cv::INTER_AREA);

    return thumbnail;
}

std::vector<SceneRange> SceneDetector::detect(
    const std::vector<fs::path>& frames,
    double threshold, const std::vector<std::size_t>& forced_cuts)
{
    if (frames.empty() || !std::isfinite(threshold) ||
        threshold <= 0.0 || threshold > 1.0)
    {
        throw std::invalid_argument("Expected frames and threshold in (0, 1].");
    }

    std::vector<SceneRange> scenes;
    SceneRange current{0, 0, 0.0};
    cv::Mat previous = read_thumbnail(frames.front());

    for (std::size_t i = 1; i < frames.size(); ++i)
    {
        cv::Mat next = read_thumbnail(frames[i]);
        cv::Mat difference;
        cv::absdiff(previous, next, difference);

        const cv::Scalar means = cv::mean(difference);

        // Normalized mean absolute BGR difference (0 = identical).
        const double score = (means[0] + means[1] + means[2]) / (3.0 * 255.0);

        if (score >= threshold || std::binary_search(forced_cuts.begin(), forced_cuts.end(), i))
        {
            current.last_frame = i - 1;
            scenes.push_back(current);
            current = SceneRange{i, i, score};
        }

        previous = std::move(next);

        if (i % 250 == 0)
        {
            std::cout << "Scanned " << i << "/" << frames.size() << " frames\n";
        }
    }

    current.last_frame = frames.size() - 1;
    scenes.push_back(current);

    return scenes;
}

void SceneDetector::write_manifest(const fs::path& path,
                                   const std::vector<SceneRange>& scenes)
{
    fs::path temporary = path;
    temporary += ".tmp";

    std::ofstream out(temporary);

    if (!out)
    {
        throw std::runtime_error("Cannot create manifest: " + temporary.string());
    }

    out << "scene_id,start_frame,end_frame,frame_count,cut_score\n";
    out << std::fixed << std::setprecision(8);

    for (std::size_t i = 0; i < scenes.size(); ++i)
    {
        const auto& scene = scenes[i];

        out << i << ',' << scene.first_frame << ',' << scene.last_frame << ','
            << scene.last_frame - scene.first_frame + 1 << ','
            << scene.cut_score << '\n';
    }

    out.close();

    if (!out)
    {
        throw std::runtime_error("Failed writing manifest: " + temporary.string());
    }

    fs::rename(temporary, path);
}

std::vector<SceneRange> SceneDetector::read_manifest(
    const fs::path& path, std::size_t frame_count)
{
    std::ifstream in(path);
    std::string line;

    if (!std::getline(in, line) ||
        line != "scene_id,start_frame,end_frame,frame_count,cut_score")
    {
        throw std::runtime_error("Missing or invalid scenes.csv. Run scene first.");
    }

    std::vector<SceneRange> scenes;
    std::size_t next_frame = 0;

    while (std::getline(in, line))
    {
        std::istringstream row(line);
        std::size_t id = 0;
        std::size_t count = 0;
        SceneRange scene;
        char a = 0, b = 0, c = 0, d = 0;

        if (!(row >> id >> a >> scene.first_frame >> b >> scene.last_frame >>
              c >> count >> d >> scene.cut_score) ||
            a != ',' || b != ',' || c != ',' || d != ',' ||
            id != scenes.size() || scene.first_frame != next_frame ||
            scene.last_frame < scene.first_frame || scene.last_frame >= frame_count ||
            count != scene.last_frame - scene.first_frame + 1 ||
            !std::isfinite(scene.cut_score) ||
            scene.cut_score < 0.0 || scene.cut_score > 1.0)
        {
            throw std::runtime_error("Invalid scene row: " + line);
        }

        row >> std::ws;

        if (!row.eof())
        {
            throw std::runtime_error("Unexpected CSV data: " + line);
        }

        next_frame = scene.last_frame + 1;
        scenes.push_back(scene);
    }

    if (in.bad() || scenes.empty() || next_frame != frame_count)
    {
        throw std::runtime_error("Scene manifest does not cover the input frames.");
    }

    return scenes;
}

int SceneDetector::run(const fs::path& input_dir, double threshold)
{
    const auto frames = list_frames(input_dir);
    std::vector<std::size_t> cuts;
    const auto cut_file = input_dir / ".frame_cuts";
    if (fs::exists(cut_file))
    {
        if (fs::is_symlink(fs::symlink_status(cut_file)) || !fs::is_regular_file(cut_file))
        {
            throw std::runtime_error("Invalid extraction cut sidecar.");
        }
        std::ifstream in(cut_file);
        if (!in)
        {
            throw std::runtime_error("Cannot read extraction cuts.");
        }
        std::string line;
        while (std::getline(in, line))
        {
            std::size_t cut = 0;
            const auto parsed = std::from_chars(line.data(), line.data() + line.size(), cut);
            if (parsed.ec != std::errc{} || parsed.ptr != line.data() + line.size() ||
                cut == 0 || cut >= frames.size() || (!cuts.empty() && cut <= cuts.back()))
            {
                throw std::runtime_error("Invalid extraction cut index.");
            }
            cuts.push_back(cut);
        }
        if (in.bad())
        {
            throw std::runtime_error("Cannot read extraction cuts.");
        }
    }
    const auto scenes = detect(frames, threshold, cuts);
    const fs::path manifest = input_dir / "scenes.csv";

    write_manifest(manifest, scenes);

    for (std::size_t i = 0; i < scenes.size(); ++i)
    {
        const auto& scene = scenes[i];

        std::cout << "Scene " << i << ": frames " << scene.first_frame
                  << "-" << scene.last_frame
                  << " (cut score " << std::fixed << std::setprecision(3)
                  << scene.cut_score << ")\n";
    }

    std::cout << "Detected " << scenes.size() << " scenes in "
              << frames.size() << " frames. Saved: " << manifest << '\n';

    return 0;
}
