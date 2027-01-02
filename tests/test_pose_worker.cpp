#include "PoseWorker.hpp"
#include <cassert>
#include <iostream>
#include <stdexcept>

int main()
{
    PoseWorker worker;
    std::vector<unsigned char> data(160*96*3,1);
    auto result=worker.calculate(160,96,data.data());
    assert(result.size()==1 && result[0].points[0].x==80 && result[0].points[0].confidence==8);
    data[0]=0;
    assert(worker.calculate(160,96,data.data()).empty());
    data[0]=255;
    bool failed=false;
    try
    {
        worker.calculate(160,96,data.data());
    }
    catch (const std::runtime_error&)
    {
        failed=true;
    }
    assert(failed);
    data[0]=1;
    assert(worker.calculate(160,96,data.data()).size()==1);
    worker.stop();
    std::cout<<"PASS: pose protocol, empty detections, error propagation and restart\n";
}
