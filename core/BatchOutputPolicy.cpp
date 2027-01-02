#include "BatchOutputPolicy.hpp"

#include <algorithm>
#include <cerrno>
#include <fstream>
#include <iterator>
#include <iostream>
#include <stdexcept>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace
{
constexpr const char* CONFIG = ".batch_config.txt";

bool regular_or_missing(const fs::path& path)
{
    const auto status = fs::symlink_status(path);
    return status.type() == fs::file_type::not_found || fs::is_regular_file(status);
}

std::optional<std::size_t> frame_index(const fs::path& path)
{
    const auto name = path.filename().string();
    if (name.size() != 18 || !name.starts_with("frame_") || !name.ends_with(".png") ||
        !std::all_of(name.begin() + 6, name.begin() + 14, [](char c)
        {
            return c >= '0' && c <= '9';
        }))
    {
        return std::nullopt;
    }
    return static_cast<std::size_t>(std::stoull(name.substr(6, 8)));
}
}

void BatchOutputPolicy::record_settings(const fs::path& output, const std::string& settings)
{
    const auto path = output / CONFIG;
    if (!regular_or_missing(path))
    {
        throw std::runtime_error("Invalid batch configuration path.");
    }

    std::string name = (output / ".batch_config.XXXXXX").string();
    std::vector<char> buffer(name.begin(), name.end());
    buffer.push_back('\0');
    const int fd = mkstemp(buffer.data());
    if (fd == -1)
    {
        throw std::system_error(errno, std::generic_category(), "Cannot create batch configuration");
    }
    close(fd);
    const fs::path temporary(buffer.data());
    try
    {
        std::ofstream out(temporary, std::ios::trunc);
        out << settings;
        out.close();
        if (!out)
        {
            throw std::runtime_error("Cannot write batch configuration.");
        }
        fs::rename(temporary, path);
    }
    catch (...)
    {
        std::error_code ignored;
        fs::remove(temporary, ignored);
        throw;
    }
}

bool BatchOutputPolicy::prepare(
    const fs::path& input, const fs::path& output, const std::string& settings,
    const BatchFrameRange& range, bool overwrite)
{
    if (output.empty() || fs::is_symlink(fs::symlink_status(output)))
    {
        throw std::invalid_argument("Output directory cannot be empty or a symbolic link.");
    }
    const auto source = fs::canonical(input);
    const auto target = fs::weakly_canonical(output);
    if (source == target || (target.generic_string() + "/").starts_with(source.generic_string() + "/") ||
        (source.generic_string() + "/").starts_with(target.generic_string() + "/"))
    {
        throw std::runtime_error("Input and output directories must be separate.");
    }

    fs::create_directories(output);
    const auto config = output / CONFIG;
    if (!regular_or_missing(config))
    {
        throw std::runtime_error("Invalid batch configuration path.");
    }

    if (fs::exists(config))
    {
        std::ifstream in(config);
        if (!in)
        {
            throw std::runtime_error("Cannot read batch configuration.");
        }
        const std::string stored((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (in.bad())
        {
            throw std::runtime_error("Cannot read batch configuration.");
        }
        if (stored == settings)
        {
            return true;
        }
        if (!overwrite)
        {
            throw std::runtime_error("Batch configuration differs. Use a new output directory or an explicit range.");
        }
    }
    else if (std::all_of(fs::directory_iterator(output), fs::directory_iterator{},
                      [](const auto& entry) { return entry.path().filename() == ".workers"; }))
    {
        record_settings(output, settings);
        return true;
    }
    else if (!overwrite)
    {
        throw std::runtime_error("Output directory contains files without a batch configuration.");
    }

    // An explicit range may overwrite a previous batch or another generated
    // project. Never claim all remaining frames share the new prompt/settings.
    bool covers_existing = true;
    for (const auto& entry : fs::directory_iterator(output))
    {
        if (const auto index = frame_index(entry.path()); index &&
            (*index < range.first || *index > range.last))
        {
            covers_existing = false;
            break;
        }
    }
    record_settings(output, "batch_format=mixed\n");
    std::cout << "Warning: existing output settings differ or are unknown. "
                 "Only selected frames will be replaced; regenerate consistency reports if needed.\n";
    return covers_existing;
}

void BatchOutputPolicy::replace_frame(
    const fs::path& path, const std::function<void(const fs::path&)>& encode)
{
    // Keep the old frame in place until the new PNG has been encoded completely.
    const auto status = fs::symlink_status(path);
    if (status.type() != fs::file_type::not_found && !fs::is_regular_file(status))
    {
        throw std::runtime_error("Invalid output frame path: " + path.string());
    }

    std::string name = (path.parent_path() / ".frame.XXXXXX.png").string();
    std::vector<char> buffer(name.begin(), name.end());
    buffer.push_back('\0');
    const int fd = mkstemps(buffer.data(), 4);
    if (fd == -1)
    {
        throw std::system_error(errno, std::generic_category(), "Cannot create temporary PNG");
    }
    close(fd);
    const fs::path temporary(buffer.data());

    try
    {
        encode(temporary);
        if (fs::file_size(temporary) == 0)
        {
            throw std::runtime_error("Frame encoder produced an empty file.");
        }
        fs::rename(temporary, path);
    }
    catch (...)
    {
        std::error_code ignored;
        fs::remove(temporary, ignored);
        throw;
    }
}

