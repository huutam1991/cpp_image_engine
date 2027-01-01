#pragma once

#include <filesystem>

class HttpServer
{
public:
    static int run(int port,
                   const std::filesystem::path& executable,
                   const std::filesystem::path& data_root,
                   const std::filesystem::path& client_dir);
};
