#include "MotionWorkerProcess.hpp"

#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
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
void checked(int code, const char* label)
{
    if (code)
    {
        throw std::system_error(code, std::generic_category(), label);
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
        throw std::runtime_error("motion worker timed out after 300 seconds.");
    }
    if (n < 0)
    {
        throw std::system_error(errno, std::generic_category(), "poll motion worker");
    }
    if (!(pfd.revents & events))
    {
        throw std::runtime_error("motion worker closed its connection. Check worker log.");
    }
}
}

MotionWorkerProcess::~MotionWorkerProcess()
{
    stop();
}

void MotionWorkerProcess::start(const fs::path& python_path, const fs::path& script_path,
    const std::string& target, const fs::path& cache_path, const std::string& magic)
{
    if (child_ > 0)
    {
        return;
    }
    if (magic.size() != 4)
    {
        throw std::invalid_argument("Motion worker handshake must contain four bytes.");
    }
    const std::string python = python_path.string();
    const std::string script = script_path.string();
    const std::string cache = cache_path.string();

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
        checked(init, "motion spawn actions");
    }
    try
    {
        checked(posix_spawn_file_actions_adddup2(&actions, pair[1], STDIN_FILENO), "motion stdin");
        checked(posix_spawn_file_actions_adddup2(&actions, pair[1], STDOUT_FILENO), "motion stdout");
        checked(posix_spawn_file_actions_addclose(&actions, pair[0]), "motion close parent socket");
        checked(posix_spawn_file_actions_addclose(&actions, pair[1]), "motion close child socket");
        std::array<char*, 8> argv{
            const_cast<char*>(python.c_str()), const_cast<char*>("-u"),
            const_cast<char*>(script.c_str()), const_cast<char*>("--device"),
            const_cast<char*>(target.c_str()), const_cast<char*>("--cache"),
            const_cast<char*>(cache.c_str()), nullptr
        };
        pid_t pid = -1;
        checked(posix_spawn(&pid, python.c_str(), &actions, nullptr, argv.data(), environ), "start motion worker");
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
        if (std::memcmp(hello.data(), magic.data(), hello.size()) != 0)
        {
            throw std::runtime_error("Invalid motion worker handshake.");
        }
    }
    catch (...)
    {
        stop();
        throw;
    }
}

void MotionWorkerProcess::stop() noexcept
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

void MotionWorkerProcess::send_bytes(const void* data, std::size_t size)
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
            throw std::runtime_error("motion worker write failed.");
        }
        cursor += n;
        size -= static_cast<std::size_t>(n);
    }
}

void MotionWorkerProcess::read_bytes(void* data, std::size_t size)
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
            throw std::runtime_error("motion worker read failed. Check worker log.");
        }
        cursor += n;
        size -= static_cast<std::size_t>(n);
    }
}

