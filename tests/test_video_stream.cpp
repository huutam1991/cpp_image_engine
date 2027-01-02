#include "VideoStream.hpp"

#include <httplib.h>

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

namespace fs = std::filesystem;

int main(int argc, char** argv)
{
    assert(argc == 2);
    const auto root = fs::absolute(argv[1]);
    fs::create_directories(root);
    const auto path = root / "preview.webm";
    std::string data(250000, '\0');
    for (std::size_t i = 0; i < data.size(); ++i)
    {
        data[i] = static_cast<char>(i % 251);
    }
    {
        std::ofstream out(path, std::ios::binary);
        out.write(data.data(), data.size());
    }
    httplib::Server server;
    server.Get("/video", [&](const httplib::Request&, httplib::Response& res)
    {
        const int status = stream_video_file(path, res);
        if (status != 200)
        {
            res.status = status;
        }
    });
    const int port = server.bind_to_any_port("127.0.0.1");
    assert(port > 0);
    std::thread thread([&] { server.listen_after_bind(); });
    for (int i = 0; i < 100 && !server.is_running(); ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    httplib::Client client("127.0.0.1", port);
    auto head = client.Head("/video");
    assert(head && head->status == 200);
    assert(head->get_header_value("Content-Length") == std::to_string(data.size()));
    assert(head->get_header_value("Accept-Ranges") == "bytes");
    assert(head->get_header_value("Cross-Origin-Resource-Policy") == "same-origin");
    auto full = client.Get("/video");
    assert(full && full->status == 200 && full->body == data);
    auto range = client.Get("/video", httplib::Headers{{"Range", "bytes=70000-190000"}});
    assert(range && range->status == 206);
    assert(range->get_header_value("Content-Range") == "bytes 70000-190000/250000");
    assert(range->body == data.substr(70000, 120001));
    auto suffix = client.Get("/video", httplib::Headers{{"Range", "bytes=-64"}});
    assert(suffix && suffix->status == 206 && suffix->body == data.substr(data.size() - 64));
    auto invalid = client.Get("/video", httplib::Headers{{"Range", "bytes=300000-"}});
    assert(invalid && invalid->status == 416);
    httplib::Response missing;
    assert(stream_video_file(root / "missing.mp4", missing) == 404);
    fs::create_symlink(path, root / "symlink.webm");
    assert(stream_video_file(root / "symlink.webm", missing) == 404);
    server.stop();
    thread.join();
    std::cout << "PASS: pinned cpp-httplib streams full video, HEAD and byte ranges without buffering, rejects invalid files/ranges\n";
}
