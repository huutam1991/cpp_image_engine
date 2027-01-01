#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

struct JobRequest
{
    std::string stage;
    std::string url;
    std::string video;
    std::string project;
    std::string output;
    std::string prompt;
    int fps = 24;
    double threshold = 0.20;
    std::size_t max_frames = 24;
    int long_edge = 1024;
    std::size_t max_pairs = 24;
    int analysis_edge = 640;
    double min_score = 80.0;
    bool save_diagnostics = true;
    std::string selected_frame = "all";
    bool flux_fallback = false;
    double min_gain = 0.5;
    int smoothing_radius = 3;
    double stabilization_strength = 0.85;
};

struct JobSnapshot
{
    std::uint64_t id = 0;
    std::string stage;
    std::string project;
    std::string video;
    std::string output;
    std::string state = "queued";
    std::string log;
    std::optional<int> exit_code;
    std::size_t progress_current = 0;
    std::size_t progress_total = 0;
};

class PipelineManager
{
public:
    PipelineManager(const std::filesystem::path& executable,
                    const std::filesystem::path& data_root);

    ~PipelineManager();

    PipelineManager(const PipelineManager&) = delete;
    PipelineManager& operator=(const PipelineManager&) = delete;

    std::uint64_t submit(const JobRequest& request);
    std::vector<JobSnapshot> list() const;
    std::optional<JobSnapshot> get(std::uint64_t id) const;
    bool cancel(std::uint64_t id);

    const std::filesystem::path& data_root() const noexcept;

    // Only single known file/directory names under the workspace are accepted.
    static bool valid_name(const std::string& name);
    std::filesystem::path workspace_path(const std::string& category,
                                         const std::string& name) const;

private:
    struct Job
    {
        JobSnapshot snapshot;
        std::vector<std::string> args;
        bool cancel_requested = false;
    };

    std::vector<std::string> make_command(const JobRequest& request) const;
    void worker_loop();
    int execute(const std::shared_ptr<Job>& job);
    void append_log(const std::shared_ptr<Job>& job, const std::string& chunk);
    bool cancellation_requested(const std::shared_ptr<Job>& job) const;

    std::filesystem::path executable_;
    std::filesystem::path data_root_;

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::shared_ptr<Job>> queue_;
    std::vector<std::shared_ptr<Job>> jobs_;
    std::shared_ptr<Job> active_;
    std::uint64_t next_id_ = 1;
    bool stopping_ = false;
    std::thread worker_;
};
