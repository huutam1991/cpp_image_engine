#pragma once

#include "LocalRegionCorrectionEngine.hpp"
#include "BatchFrameRange.hpp"
#include "VideoTimeRanges.hpp"
#include "SamplingSettings.hpp"
#include "GenerationWorkSettings.hpp"
#include "CharacterGeometryPolicy.hpp"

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
    std::string baseline;
    std::string donor;
    std::vector<LocalRegionSelection> regions;
    double region_threshold = 0.10;
    std::string selected_frame = "all";
    std::size_t max_repairs = 24;
    std::size_t max_flux_calls = 0;
    double fps = 0; // 0 = preserve all decoded source frames
    std::vector<VideoTimeRange> video_ranges;
    double threshold = 0.20;
    std::size_t max_frames = 24;
    std::optional<BatchFrameRange> batch_range;
    int long_edge = 1024;
    int sampling_steps = SamplingSettings::DEFAULT_STEPS;
    GenerationWorkSettings::CooldownSettings cooldown;
    std::size_t max_pairs = 24;
    int analysis_edge = 640;
    double min_score = 80.0;
    double propagation_coverage = 0.93;
    std::string motion_mode = "farneback";
    std::size_t min_anchor_gap = 3;
    std::size_t max_anchor_gap = 8;
    double local_risk_threshold = 0.12;
    double motion_threshold_px = 6.0;
    bool preserve_background = true;
    double foreground_threshold = 0.35;
    int foreground_guard = 8;
    bool reuse_refresh = true;
    bool save_diagnostics = true;
    GeometrySettings geometry;
};

struct JobSnapshot
{
    std::uint64_t id = 0;
    std::string stage;
    std::string project;
    std::string video;
    std::string output;
    std::string baseline;
    std::string state = "queued";
    std::string log;
    std::optional<int> exit_code;
    std::size_t progress_current = 0;
    std::size_t progress_total = 0;
    std::int64_t cooldown_deadline_ms = 0;
    std::size_t cooldown_duration_seconds = 0;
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
        int sampling_steps = SamplingSettings::DEFAULT_STEPS;
        GenerationWorkSettings::CooldownSettings cooldown;
        std::optional<BatchFrameRange> frame_range;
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
