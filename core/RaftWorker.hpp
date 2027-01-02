#pragma once

#include "MotionWorkerProcess.hpp"

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

// The persistent PyTorch child only calculates optical flow. C++ owns all
// video, propagation, confidence, and composition logic.
class RaftWorker
{
public:
    RaftWorker() = default;
    ~RaftWorker();

    RaftWorker(const RaftWorker&) = delete;
    RaftWorker& operator=(const RaftWorker&) = delete;

    static std::filesystem::path project_root();
    static std::filesystem::path python_path();
    static std::filesystem::path script_path();
    static std::filesystem::path ebsynth_path();
    static std::string device();
    static void check_installation(bool ebsynth);

    void start();
    void stop() noexcept;

    // Interleaved BGR input. Output fields are interleaved float32 dx,dy.
    void calculate(int width, int height,
                   const unsigned char* previous, const unsigned char* current,
                   std::vector<float>& forward, std::vector<float>& backward);

private:
    MotionWorkerProcess process_;
};
