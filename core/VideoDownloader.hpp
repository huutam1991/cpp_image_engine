#pragma once

#include <filesystem>
#include <string>

class VideoDownloader
{
public:
    static int download(const std::string& url,
                        const std::filesystem::path& output_dir);
};
