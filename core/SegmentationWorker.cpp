#include "SegmentationWorker.hpp"
#include "RaftWorker.hpp"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace fs = std::filesystem;

fs::path SegmentationWorker::script_path()
{
    if (const char* path = std::getenv("IMAGE_ENGINE_SEGMENTATION_SCRIPT"); path && *path)
    {
        return fs::absolute(path);
    }
    return RaftWorker::project_root() / "tools/segmentation_worker.py";
}

void SegmentationWorker::check_installation()
{
    if (!fs::is_regular_file(script_path()) || !fs::is_regular_file(RaftWorker::python_path()) ||
        access(RaftWorker::python_path().c_str(), X_OK) != 0)
    {
        throw std::runtime_error("Missing segmentation worker or motion venv. Run bash install_library.sh.");
    }
}

void SegmentationWorker::calculate(int width, int height, const unsigned char* bgr,
    std::vector<unsigned char>& probability)
{
    if (width < 8 || height < 8 || width > 768 || height > 768 || !bgr)
    {
        throw std::invalid_argument("Segmentation dimensions must be 8..768 pixels.");
    }
    if (!process_.running())
    {
        check_installation();
        process_.start(RaftWorker::python_path(), script_path(), "cpu",
            RaftWorker::project_root() / "third_party/motion/torch_cache", "SG01");
        std::cout << "LR-ASPP foreground segmentation ready on CPU\n";
    }

    const auto pixels = static_cast<std::size_t>(width) * height;
    const std::array<std::uint32_t, 2> header{static_cast<std::uint32_t>(width),
        static_cast<std::uint32_t>(height)};
    try
    {
        process_.send_bytes(header.data(), sizeof(header));
        process_.send_bytes(bgr, pixels * 3);
        std::array<std::uint32_t, 2> response{};
        process_.read_bytes(response.data(), sizeof(response));
        if (response[0] != 0)
        {
            if (response[1] > 65536)
            {
                throw std::runtime_error("Invalid segmentation worker error response.");
            }
            std::string message(response[1], '\0');
            process_.read_bytes(message.data(), message.size());
            throw std::runtime_error("Segmentation: " + message);
        }
        if (response[1] != pixels)
        {
            throw std::runtime_error("Invalid segmentation probability dimensions.");
        }
        probability.resize(pixels);
        process_.read_bytes(probability.data(), probability.size());
    }
    catch (...)
    {
        process_.stop();
        throw;
    }
}
