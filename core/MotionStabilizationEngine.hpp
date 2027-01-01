#pragma once
#include <filesystem>
class MotionStabilizationEngine {
public:
 static int run(const std::filesystem::path& input,const std::filesystem::path& output,int edge=640,int radius=3,double strength=0.85);
};
