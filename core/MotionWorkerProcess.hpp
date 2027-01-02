#pragma once

#include <cstddef>
#include <filesystem>
#include <string>

// Shared binary child-process transport. The individual workers own their
// request/response protocols; no model or image processing happens here.
class MotionWorkerProcess
{
public:
    MotionWorkerProcess() = default;
    ~MotionWorkerProcess();
    MotionWorkerProcess(const MotionWorkerProcess&) = delete;
    MotionWorkerProcess& operator=(const MotionWorkerProcess&) = delete;

    bool running() const noexcept { return child_ > 0; }
    void start(const std::filesystem::path& python, const std::filesystem::path& script,
        const std::string& device, const std::filesystem::path& cache, const std::string& magic);
    void stop() noexcept;
    void send_bytes(const void* data, std::size_t size);
    void read_bytes(void* data, std::size_t size);

private:
    int socket_ = -1;
    int child_ = -1;
};
