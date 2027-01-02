#pragma once

#include <cstddef>
#include <filesystem>
#include <vector>

struct SceneRange
{
    std::size_t first_frame = 0;
    std::size_t last_frame = 0;
    double cut_score = 0.0;
};

class SceneDetector
{
public:
    static std::vector<std::filesystem::path> list_frames(
        const std::filesystem::path& input_dir);

    static std::vector<SceneRange> detect(
        const std::vector<std::filesystem::path>& frames,
        double threshold = 0.25,
        const std::vector<std::size_t>& forced_cuts = {});

    static void write_manifest(
        const std::filesystem::path& path,
        const std::vector<SceneRange>& scenes);

    static std::vector<SceneRange> read_manifest(
        const std::filesystem::path& path,
        std::size_t frame_count);

    static int run(const std::filesystem::path& input_dir,
                   double threshold = 0.25);
};
