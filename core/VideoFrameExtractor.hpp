#pragma once

#include "VideoTimeRanges.hpp"

#include <filesystem>
#include <optional>
#include <string>

struct VideoFrameRate
{
    double fps = 0;
    std::string rate;
    std::string kind; // average, nominal, or requested
};

class VideoFrameExtractor
{
public:
    // Use the first actual video stream (not attached cover art).
    static std::optional<VideoFrameRate> probe(const std::filesystem::path& input_video);
    // New projects record the extraction timebase; older projects may not have it.
    static std::optional<VideoFrameRate> extracted_rate(const std::filesystem::path& output_dir);
    // 0 = preserve every decoded source frame. Positive = resample to the requested FPS.
    static int extract(const std::filesystem::path& input_video,
                       const std::filesystem::path& output_dir,
                       double fps = 0,
                       const std::vector<VideoTimeRange>& ranges = {});
};
