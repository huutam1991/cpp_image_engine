#pragma once

#include <filesystem>

class VideoFrameExtractor
{
public:
    static int extract(const std::filesystem::path& input_video,
                       const std::filesystem::path& output_dir,
                       int fps = 24);
};
