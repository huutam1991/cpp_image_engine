#include "RaftWorker.hpp"

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace fs = std::filesystem;

namespace
{
fs::path configured_path(const char* variable, const fs::path& fallback)
{
    if (const char* value = std::getenv(variable); value && *value)
    {
        return fs::absolute(value);
    }
    return fallback;
}

void require_file(const fs::path& path, bool executable)
{
    if (!fs::is_regular_file(path) || (executable && access(path.c_str(), X_OK) != 0))
    {
        throw std::runtime_error("Missing motion dependency: " + path.string() +
                                 ". Run bash install_library.sh.");
    }
}

}

fs::path RaftWorker::project_root()
{
    const auto executable_directory = fs::canonical("/proc/self/exe").parent_path();
    // build_bash.sh copies the executable to the repository root. Also
    // support running build/image_generation_cpp directly.
    const auto root = fs::is_regular_file(executable_directory / "tools/raft_worker.py")
        ? executable_directory : executable_directory.parent_path();
    return configured_path("IMAGE_ENGINE_PROJECT_ROOT", root);
}

fs::path RaftWorker::python_path()
{
    return configured_path("IMAGE_ENGINE_RAFT_PYTHON", project_root() / "third_party/motion/venv/bin/python");
}

fs::path RaftWorker::script_path()
{
    return configured_path("IMAGE_ENGINE_RAFT_SCRIPT", project_root() / "tools/raft_worker.py");
}

fs::path RaftWorker::ebsynth_path()
{
    return configured_path("IMAGE_ENGINE_EBSYNTH", project_root() / "third_party/motion/ebsynth/bin/ebsynth");
}

std::string RaftWorker::device()
{
    const char* value = std::getenv("IMAGE_ENGINE_RAFT_DEVICE");
    const std::string result = value && *value ? value : "cuda";
    if (result != "cuda" && result != "cpu")
    {
        throw std::invalid_argument("IMAGE_ENGINE_RAFT_DEVICE must be cuda or cpu.");
    }
    return result;
}

void RaftWorker::check_installation(bool ebsynth)
{
    require_file(python_path(), true);
    require_file(script_path(), false);
    if (ebsynth)
    {
        require_file(ebsynth_path(), true);
    }
    (void)device();
}

RaftWorker::~RaftWorker()
{
    stop();
}

void RaftWorker::start()
{
    if (process_.running())
    {
        return;
    }
    check_installation(false);
    process_.start(python_path(), script_path(), device(),
        project_root() / "third_party/motion/torch_cache", "RF01");
    std::cout << "RAFT-Small ready on " << device() << '\n';
}

void RaftWorker::stop() noexcept
{
    process_.stop();
}

void RaftWorker::calculate(int width, int height,
                           const unsigned char* previous, const unsigned char* current,
                           std::vector<float>& forward, std::vector<float>& backward)
{
    if (width < 8 || height < 8 || width > 768 || height > 768 || !previous || !current)
    {
        throw std::invalid_argument("RAFT analysis dimensions must be 8..768 pixels.");
    }
    static_assert(sizeof(float) == 4);
    const auto pixels = static_cast<std::size_t>(width) * height;
    const std::array<std::uint32_t, 2> header{
        static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height)
    };
    start();
    try
    {
        process_.send_bytes(header.data(), sizeof(header));
        process_.send_bytes(previous, pixels * 3);
        process_.send_bytes(current, pixels * 3);

        std::array<std::uint32_t, 2> response{};
        process_.read_bytes(response.data(), sizeof(response));
        if (response[0] != 0)
        {
            if (response[1] > 65536)
            {
                throw std::runtime_error("Invalid RAFT error response.");
            }
            std::string error(response[1], '\0');
            process_.read_bytes(error.data(), error.size());
            throw std::runtime_error("RAFT: " + error);
        }
        if (response[1] != pixels * 4 * sizeof(float))
        {
            throw std::runtime_error("Unexpected RAFT response size.");
        }
        forward.resize(pixels * 2);
        backward.resize(pixels * 2);
        process_.read_bytes(forward.data(), forward.size() * sizeof(float));
        process_.read_bytes(backward.data(), backward.size() * sizeof(float));
    }
    catch (...)
    {
        stop();
        throw;
    }
}
