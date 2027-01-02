#include "RaftWorker.hpp"

#include <cassert>
#include <iostream>
#include <stdexcept>
#include <vector>

int main()
{
    RaftWorker worker;
    std::vector<unsigned char> a(160 * 96 * 3, 10);
    std::vector<unsigned char> b(160 * 96 * 3, 20);
    std::vector<float> forward, backward;
    for (int i = 0; i < 2; ++i)
    {
        worker.calculate(160, 96, a.data(), b.data(), forward, backward);
        assert(forward.size() == 160 * 96 * 2);
        assert(forward[0] == 2 && forward[1] == -1);
        assert(backward[0] == -2 && backward[1] == 1);
    }
    a[0] = 255;
    bool caught = false;
    try
    {
        worker.calculate(160, 96, a.data(), b.data(), forward, backward);
    }
    catch (const std::runtime_error&)
    {
        caught = true;
    }
    assert(caught);
    a[0] = 10;
    worker.calculate(160, 96, a.data(), b.data(), forward, backward);
    assert(forward[0] == 2);
    worker.stop();
    std::cout << "PASS: persistent worker, flow direction, error propagation, restart\n";
}
