#pragma once

#include <filesystem>

namespace httplib
{
struct Response;
}

// Configure a fixed-length, seekable HTTP response for a local video.
// Returns 200 on success, or an HTTP error status without a provider.
int stream_video_file(const std::filesystem::path& path, httplib::Response& response);
