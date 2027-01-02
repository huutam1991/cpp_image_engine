#pragma once

#include "BatchFrameRange.hpp"

#include <filesystem>
#include <functional>
#include <string>

namespace BatchOutputPolicy
{
// Returns true if a successful range job can record uniform settings.
// Before generation, mixed or unknown existing settings are marked honestly,
// so an interrupted job cannot advertise an incorrect global prompt.
bool prepare(const std::filesystem::path& input, const std::filesystem::path& output,
             const std::string& settings, const BatchFrameRange& range, bool overwrite);
// Encode into a unique temporary PNG, then replace the requested file. If the
// encoder throws, the existing frame remains unchanged.
void replace_frame(const std::filesystem::path& path,
                   const std::function<void(const std::filesystem::path&)>& encode);
void record_settings(const std::filesystem::path& output, const std::string& settings);
}
