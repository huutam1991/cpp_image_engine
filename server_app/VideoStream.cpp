#include "VideoStream.hpp"

#include <httplib.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <limits>
#include <memory>
#include <string>

namespace fs = std::filesystem;

int stream_video_file(const fs::path& path, httplib::Response& res)
{
    const auto ext = path.extension().string();
    const std::string mime = ext == ".mp4" ? "video/mp4" : ext == ".webm" ? "video/webm" :
        ext == ".mkv" ? "video/x-matroska" : ext == ".mov" ? "video/quicktime" :
        ext == ".avi" ? "video/x-msvideo" : "";
    if (mime.empty() || fs::is_symlink(fs::symlink_status(path)) || !fs::is_regular_file(path))
    {
        return 404;
    }
    const auto size = fs::file_size(path);
    if (size == 0 || size > std::numeric_limits<std::size_t>::max() ||
        size > static_cast<std::uintmax_t>(std::numeric_limits<std::streamoff>::max()))
    {
        return 400;
    }
    auto file = std::make_shared<std::ifstream>(path, std::ios::binary);
    if (!*file)
    {
        return 404;
    }
    res.set_header("Accept-Ranges", "bytes");
    res.set_header("Cache-Control", "no-store");
    res.set_header("Cross-Origin-Resource-Policy", "same-origin");
    // cpp-httplib manages HTTP Range and Content-Range. Never buffer the full
    // video in a request; give the provider a bounded chunk at the given offset.
    res.set_content_provider(static_cast<std::size_t>(size), mime,
        [file](std::size_t offset, std::size_t length, httplib::DataSink& sink)
        {
            std::array<char, 65536> buffer;
            file->clear();
            file->seekg(static_cast<std::streamoff>(offset));
            const auto chunk = std::min(length, buffer.size());
            file->read(buffer.data(), static_cast<std::streamsize>(chunk));
            const auto read = file->gcount();
            return read > 0 && sink.write(buffer.data(), static_cast<std::size_t>(read));
        });
    return 200;
}
