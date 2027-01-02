#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

// Coordinates are pixels in the saved illustrated frame, not in the browser.
struct LocalRegionSelection
{
    std::string frame;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

class LocalRegionCorrectionEngine
{
public:
    static std::filesystem::path scan_report_path(const std::filesystem::path& input,
        const std::filesystem::path& baseline);
    static std::filesystem::path correction_report_path(const std::filesystem::path& output);

    static int scan(const std::filesystem::path& input, const std::filesystem::path& baseline,
        std::size_t max_frames, int analysis_edge, double sensitivity);

    // The approved rectangles are the only pixels allowed to change. All
    // candidates are saved in a new review project; the baseline is read-only.
    static int repair(const std::filesystem::path& input, const std::filesystem::path& baseline,
        const std::filesystem::path& donor, const std::filesystem::path& output,
        const std::vector<LocalRegionSelection>& regions, int analysis_edge,
        std::size_t max_flux_calls, const std::string& prompt);
};
