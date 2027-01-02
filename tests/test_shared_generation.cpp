#include "SharedGeneration.hpp"
#include "FixedFrameReport.hpp"

#include <cassert>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;
using SharedGeneration::Json;

void signal_pipe(int fd)
{
    const char value = 'x';
    assert(write(fd, &value, 1) == 1);
}

void await_pipe(int fd)
{
    char value{};
    assert(read(fd, &value, 1) == 1);
}

Json row(std::size_t index, double seconds = 1)
{
    return {{"frame", index}, {"name", "frame_" + std::to_string(index) + ".png"},
        {"method", index % 250 == 0 ? "new_keyframe" : "propagated"},
        {"status", "pass"}, {"generation_seconds", seconds}, {"raft_pair_calls", 0},
        {"ebsynth_applied", false}};
}

template <typename Operation>
bool rejected(Operation fn)
{
    try
    {
        fn();
        return false;
    }
    catch (const std::exception&)
    {
        return true;
    }
}

int main()
{
    const auto* shared_test_dir = std::getenv("SD_SHARED_TEST_DIR");
    const auto parent = shared_test_dir ? fs::path(shared_test_dir) : fs::temp_directory_path();
    std::string directory = (parent / "shared-generation-XXXXXX").string();
    assert(mkdtemp(directory.data()));
    const fs::path root(directory);
    const auto project = root / "output", meta = project / ".adaptive";
    const auto csv = meta / "report.csv";
    const auto info = [](const char* name)
    {
        return Json{{"machine", name}, {"feature", "adaptive"}, {"state", "running"}};
    };
    const auto initialize = [&]
    {
        fs::create_directories(meta);
        FixedFrameReport::Store::initialize(csv, 500);
    };
    int ready[2], go[2], done[2], finish[2];
    assert(pipe(ready) == 0 && pipe(go) == 0 && pipe(done) == 0 && pipe(finish) == 0);
    pid_t workers[2]{};
    for (int n = 0; n < 2; ++n)
    {
        workers[n] = fork();
        assert(workers[n] >= 0);
        if (!workers[n])
        {
            try
            {
                const auto start = static_cast<std::size_t>(n) * 250;
                SharedGeneration::Claim claim(project, {start, start + 249}, info(n ? "Machine-B" : "Machine-A"), initialize);
                FixedFrameReport::Store store(csv, 500, true);
                signal_pipe(ready[1]);
                await_pipe(go[0]);
                for (std::size_t i = start; i < start + 250; ++i)
                {
                    claim.ensure_active();
                    auto record = row(i);
                    record["worker_id"] = claim.id();
                    store.put(i, record);
                }
                claim.update({{"progress", 250}, {"state", "cooling"}});
                signal_pipe(done[1]);
                await_pipe(finish[0]);
                if (claim.begin_final_check())
                {
                    std::ofstream(root / "final-check", std::ios::app) << "elected\n";
                    // While checking, block even a disjoint new range.
                    claim.finish();
                }
                _exit(0);
            }
            catch (const std::exception& e)
            {
                std::cerr << e.what() << '\n';
                _exit(1);
            }
        }
    }
    await_pipe(ready[0]);
    await_pipe(ready[0]);
    const auto active = SharedGeneration::list(project);
    assert(active.size() == 2);
    assert(fs::file_size(csv) == 501 * FixedFrameReport::record_bytes);
    assert(rejected([&] { SharedGeneration::Claim overlap(project, {249, 251}, info("overlap")); }));
    assert(rejected([&] { SharedGeneration::Claim check(project, {0, 499}, {{"state", "checking"}}); }));
    signal_pipe(go[1]);
    signal_pipe(go[1]);
    await_pipe(done[0]);
    await_pipe(done[0]);
    const auto cooling_workers = SharedGeneration::list(project);
    assert(cooling_workers.size() == 2);
    std::this_thread::sleep_for(std::chrono::seconds(6));
    for (const auto& worker : SharedGeneration::list(project))
    {
        assert(worker.at("state") == "cooling");
        const auto old = std::find_if(cooling_workers.begin(), cooling_workers.end(), [&](const Json& w)
        {
            return w.at("id") == worker.at("id");
        });
        assert(old != cooling_workers.end() && worker.at("heartbeat_ms") > old->at("heartbeat_ms"));
    }
    FixedFrameReport::Store store(csv, 500, false);
    std::size_t invalid = 0;
    auto rows = store.read(&invalid);
    assert(rows.size() == 500 && invalid == 0);
    const auto a = rows.at(0).at("worker_id"), b = rows.at(250).at("worker_id");
    assert(a != b && rows.at(249).at("worker_id") == a && rows.at(499).at("worker_id") == b);
    signal_pipe(finish[1]);
    signal_pipe(finish[1]);
    for (auto pid : workers)
    {
        int status{};
        assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
    assert(SharedGeneration::list(project).empty());
    std::ifstream election(root / "final-check");
    std::string line;
    assert(std::getline(election, line) && line == "elected" && !std::getline(election, line));

    // Overwrite exactly one fixed-length row (adjacent rows unchanged).
    {
        SharedGeneration::Claim claim(project, {5, 5}, info("overwrite"));
        FixedFrameReport::Store writer(csv, 500, true);
        writer.put(5, row(5, 7));
    }
    auto updated = store.read(&invalid);
    assert(updated.size() == 500 && updated.at(5).at("generation_seconds") == 7 && !invalid);
    assert(updated.at(4) == rows.at(4) && updated.at(6) == rows.at(6));

    // A stale heartbeat alone does NOT release a live worker's filesystem lock.
    int lease_ready[2];
    assert(pipe(lease_ready) == 0);
    const auto crashed = fork();
    assert(crashed >= 0);
    if (!crashed)
    {
        SharedGeneration::Claim claim(project, {10, 20}, info("crash-test"));
        signal_pipe(lease_ready[1]);
        for (;;)
        {
            pause();
        }
    }
    await_pipe(lease_ready[0]);
    auto state = SharedGeneration::list(project).at(0);
    const auto id = state.at("id").get<std::string>();
    state["heartbeat_ms"] = SharedGeneration::now_ms() - SharedGeneration::offline_ms - 1000;
    SharedGeneration::atomic_json(SharedGeneration::workers_path(project) / (id + ".json"), state);
    assert(rejected([&] { SharedGeneration::release_offline(project, id); }));
    assert(kill(crashed, SIGKILL) == 0);
    int status{};
    assert(waitpid(crashed, &status, 0) == crashed);
    assert(rejected([&] { SharedGeneration::Claim conflict(project, {10, 12}, info("blocked")); }));
    SharedGeneration::release_offline(project, id);
    assert(SharedGeneration::list(project).empty());
    {
        SharedGeneration::Claim claim(project, {10, 12}, info("resumed"));
    }

    // Legacy report conversion and missing slot handling.
    const auto legacy = root / "legacy.csv";
    FixedFrameReport::Store::initialize(legacy, 500, {{42, row(42)}});
    FixedFrameReport::Store legacy_store(legacy, 500, true);
    assert(legacy_store.read().size() == 1);
    legacy_store.clear(42);
    assert(legacy_store.read().empty());
    assert(rejected([&] { FixedFrameReport::Store::initialize(legacy, 499); }));
    fs::remove_all(root);
    std::cout << "PASS: two concurrent worker processes, 500 fixed-size CSV rows, overlap rejection, single final check, overwrite, stale lease protection/release and legacy import\n";
}
