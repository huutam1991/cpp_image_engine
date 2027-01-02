#pragma once

#include "CharacterGeometryPolicy.hpp"
#include "MotionWorkerProcess.hpp"

class PoseWorker
{
public:
    static std::filesystem::path script_path();
    static void check_installation();
    std::vector<GeometryPerson> calculate(int width, int height, const unsigned char* bgr);
    void stop() noexcept { process_.stop(); }

private:
    MotionWorkerProcess process_;
};
