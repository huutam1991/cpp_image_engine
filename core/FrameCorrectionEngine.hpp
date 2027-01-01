#pragma once
#include <filesystem>
#include <string>
class FrameCorrectionEngine {
public:
 static int run(const std::filesystem::path& source, const std::filesystem::path& original,
                const std::filesystem::path& corrected, const std::string& selected,
                bool flux_fallback, int analysis_edge, double min_gain);
};
