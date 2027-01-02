#include "SegmentationWorker.hpp"

#include <cassert>
#include <iostream>
#include <stdexcept>
#include <vector>

int main()
{
    SegmentationWorker worker;
    std::vector<unsigned char> frame(160 * 96 * 3, 20), probability;
    for (int iteration = 0; iteration < 2; ++iteration)
    {
        frame[0] = static_cast<unsigned char>(80 + iteration);
        worker.calculate(160, 96, frame.data(), probability);
        assert(probability.size() == 160 * 96);
        assert(probability[0] == 80 + iteration && probability.back() == 20);
    }
    frame[0] = 255;
    bool caught = false;
    try
    {
        worker.calculate(160, 96, frame.data(), probability);
    }
    catch (const std::runtime_error&)
    {
        caught = true;
    }
    assert(caught);
    frame[0] = 90;
    worker.calculate(160, 96, frame.data(), probability);
    assert(probability[0] == 90);
    worker.stop();
    std::cout << "PASS: segmentation protocol, persistent CPU worker, error/restart\n";
}
