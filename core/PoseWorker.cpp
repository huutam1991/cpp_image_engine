#include "PoseWorker.hpp"
#include "RaftWorker.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace fs = std::filesystem;

fs::path PoseWorker::script_path()
{
    if (const char* value = std::getenv("IMAGE_ENGINE_POSE_SCRIPT"); value && *value)
    {
        return fs::absolute(value);
    }
    return RaftWorker::project_root() / "tools/pose_worker.py";
}

void PoseWorker::check_installation()
{
    if (!fs::is_regular_file(script_path()) || !fs::is_regular_file(RaftWorker::python_path()) ||
        access(RaftWorker::python_path().c_str(), X_OK) != 0)
    {
        throw std::runtime_error("Missing pose worker or motion venv. Run bash install_library.sh.");
    }
}

std::vector<GeometryPerson> PoseWorker::calculate(int width, int height, const unsigned char* bgr)
{
    if (width < 8 || height < 8 || width > 768 || height > 768 || !bgr)
    {
        throw std::invalid_argument("Pose input dimensions must be 8..768 pixels.");
    }
    if (!process_.running())
    {
        check_installation();
        process_.start(RaftWorker::python_path(), script_path(), "cpu",
            RaftWorker::project_root() / "third_party/motion/torch_cache", "KP01");
        std::cout << "Keypoint R-CNN ready on CPU\n";
    }
    constexpr std::size_t fields = 5 + 17 * 3;
    try
    {
        const std::array<std::uint32_t,2> request{static_cast<std::uint32_t>(width),static_cast<std::uint32_t>(height)};
        process_.send_bytes(request.data(),sizeof(request));
        process_.send_bytes(bgr,static_cast<std::size_t>(width)*height*3);
        std::array<std::uint32_t,2> reply{};
        process_.read_bytes(reply.data(),sizeof(reply));
        if (reply[0])
        {
            if (reply[1] > 65536)
            {
                throw std::runtime_error("Invalid pose error response.");
            }
            std::string message(reply[1],'\0');
            process_.read_bytes(message.data(),message.size());
            throw std::runtime_error("Pose: " + message);
        }
        if (reply[1] % (fields * sizeof(float)) || reply[1] > 32 * fields * sizeof(float))
        {
            throw std::runtime_error("Invalid pose response size.");
        }
        std::vector<float> values(reply[1]/sizeof(float));
        if (!values.empty())
        {
            process_.read_bytes(values.data(),reply[1]);
        }
        std::vector<GeometryPerson> result;
        for (std::size_t i=0;i<values.size();i+=fields)
        {
            for (std::size_t j=0;j<fields;++j)
            {
                if (!std::isfinite(values[i+j]))
                {
                    throw std::runtime_error("Nonfinite pose response.");
                }
            }
            GeometryPerson p{values[i],values[i+1],values[i+2],values[i+3],values[i+4],{}};
            if (p.x1 < -1 || p.y1 < -1 || p.x2 > width+1 || p.y2 > height+1 ||
                p.x2 <= p.x1 || p.y2 <= p.y1 || p.score < 0 || p.score > 1)
            {
                throw std::runtime_error("Invalid pose detection bounds.");
            }
            for (std::size_t j=0;j<17;++j)
            {
                const auto k=i+5+j*3;
                p.points[j]={values[k],values[k+1],values[k+2]};
            }
            result.push_back(p);
        }
        return result;
    }
    catch (...)
    {
        process_.stop();
        throw;
    }
}
