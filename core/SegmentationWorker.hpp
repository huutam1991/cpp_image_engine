#pragma once

#include "MotionWorkerProcess.hpp"

#include <vector>

class SegmentationWorker
{
public:
    static std::filesystem::path script_path();
    static void check_installation();

    // One byte per pixel, calibrated only as model foreground probability.
    void calculate(int width, int height, const unsigned char* bgr,
        std::vector<unsigned char>& probability);
    void stop() noexcept { process_.stop(); }

private:
    MotionWorkerProcess process_;
};
