#include "RaftWorker.hpp"

#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <poll.h>
#include <spawn.h>
#include <stdexcept>
#include <system_error>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

extern char** environ;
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

void checked(int code, const char* label)
{
    if (code)
    {
        throw std::system_error(code, std::generic_category(), label);
    }
}

void require_file(const fs::path& path, bool executable)
{
    if (!fs::is_regular_file(path) || (executable && access(path.c_str(), X_OK) != 0))
    {
        throw std::runtime_error("Missing motion dependency: " + path.string() +
                                 ". Run bash install_motion_library.sh.");
    }
}
void wait_ready(int fd, short events)
{
    struct pollfd pfd{fd, events, 0};
    int n;
    do
    {
        n = poll(&pfd, 1, 300000);
    }
    while (n < 0 && errno == EINTR);
    if (n == 0)
    {
        throw std::runtime_error("RAFT worker timed out after 300 seconds.");
    }
    if (n < 0)
    {
        throw std::system_error(errno, std::generic_category(), "poll RAFT worker");
    }
    if (!(pfd.revents & events))
    {
        throw std::runtime_error("RAFT worker closed its connection. Check worker log.");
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
    if (child_ > 0)
    {
        return;
    }
    check_installation(false);
    const std::string python = python_path().string();
    const std::string script = script_path().string();
    const std::string target = device();
    const std::string cache = (project_root() / "third_party/motion/torch_cache").string();

    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0)
    {
        throw std::system_error(errno, std::generic_category(), "socketpair");
    }
    posix_spawn_file_actions_t actions;
    const int init = posix_spawn_file_actions_init(&actions);
    if (init)
    {
        close(pair[0]);
        close(pair[1]);
        checked(init, "RAFT spawn actions");
    }
    try
    {
        checked(posix_spawn_file_actions_adddup2(&actions, pair[1], STDIN_FILENO), "RAFT stdin");
        checked(posix_spawn_file_actions_adddup2(&actions, pair[1], STDOUT_FILENO), "RAFT stdout");
        checked(posix_spawn_file_actions_addclose(&actions, pair[0]), "RAFT close parent socket");
        checked(posix_spawn_file_actions_addclose(&actions, pair[1]), "RAFT close child socket");
        std::array<char*, 8> argv{
            const_cast<char*>(python.c_str()), const_cast<char*>("-u"),
            const_cast<char*>(script.c_str()), const_cast<char*>("--device"),
            const_cast<char*>(target.c_str()), const_cast<char*>("--cache"),
            const_cast<char*>(cache.c_str()), nullptr
        };
        pid_t pid = -1;
        checked(posix_spawn(&pid, python.c_str(), &actions, nullptr, argv.data(), environ), "start RAFT");
        child_ = pid;
        socket_ = pair[0];
    }
    catch (...)
    {
        posix_spawn_file_actions_destroy(&actions);
        close(pair[0]);
        close(pair[1]);
        throw;
    }
    posix_spawn_file_actions_destroy(&actions);
    close(pair[1]);

    try
    {
        std::array<char, 4> hello{};
        read_bytes(hello.data(), hello.size());
        if (std::memcmp(hello.data(), "RF01", hello.size()) != 0)
        {
            throw std::runtime_error("Invalid RAFT worker handshake.");
        }
        std::cout << "RAFT-Small ready on " << target << '\n';
    }
    catch (...)
    {
        stop();
        throw;
    }
}

void RaftWorker::stop() noexcept
{
    if (socket_ >= 0)
    {
        shutdown(socket_, SHUT_RDWR);
        close(socket_);
        socket_ = -1;
    }
    if (child_ <= 0)
    {
        return;
    }
    int status = 0;
    for (int i = 0; i < 40; ++i)
    {
        const auto result = waitpid(child_, &status, WNOHANG);
        if (result == child_ || (result < 0 && errno == ECHILD))
        {
            child_ = -1;
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    kill(child_, SIGKILL);
    while (waitpid(child_, &status, 0) < 0 && errno == EINTR)
    {
    }
    child_ = -1;
}

void RaftWorker::send_bytes(const void* data, std::size_t size)
{
    auto* cursor = static_cast<const unsigned char*>(data);
    while (size)
    {
        wait_ready(socket_, POLLOUT);
        const auto n = send(socket_, cursor, size, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
        {
            continue;
        }
        if (n <= 0)
        {
            throw std::runtime_error("RAFT worker write failed.");
        }
        cursor += n;
        size -= static_cast<std::size_t>(n);
    }
}

void RaftWorker::read_bytes(void* data, std::size_t size)
{
    auto* cursor = static_cast<unsigned char*>(data);
    while (size)
    {
        wait_ready(socket_, POLLIN);
        const auto n = recv(socket_, cursor, size, MSG_DONTWAIT);
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
        {
            continue;
        }
        if (n <= 0)
        {
            throw std::runtime_error("RAFT worker read failed. Check worker log.");
        }
        cursor += n;
        size -= static_cast<std::size_t>(n);
    }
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
        send_bytes(header.data(), sizeof(header));
        send_bytes(previous, pixels * 3);
        send_bytes(current, pixels * 3);

        std::array<std::uint32_t, 2> response{};
        read_bytes(response.data(), sizeof(response));
        if (response[0] != 0)
        {
            if (response[1] > 65536)
            {
                throw std::runtime_error("Invalid RAFT error response.");
            }
            std::string error(response[1], '\0');
            read_bytes(error.data(), error.size());
            throw std::runtime_error("RAFT: " + error);
        }
        if (response[1] != pixels * 4 * sizeof(float))
        {
            throw std::runtime_error("Unexpected RAFT response size.");
        }
        forward.resize(pixels * 2);
        backward.resize(pixels * 2);
        read_bytes(forward.data(), forward.size() * sizeof(float));
        read_bytes(backward.data(), backward.size() * sizeof(float));
    }
    catch (...)
    {
        stop();
        throw;
    }
}
