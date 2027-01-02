#include "PipelineManager.hpp"
#include "AdaptiveKeyframeDefaults.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <charconv>
#include <cmath>
#include <csignal>
#include <fcntl.h>
#include <regex>
#include <spawn.h>
#include <stdexcept>
#include <system_error>
#include <string_view>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace
{
constexpr std::size_t MAX_LOG_BYTES = 64 * 1024;
constexpr std::size_t MAX_QUEUE_SIZE = 32;
constexpr std::size_t MAX_HISTORY = 128;

bool terminal(const std::string& state)
{
    return state == "completed" || state == "failed" || state == "cancelled";
}

void check_spawn(int error, const char* what)
{
    if (error != 0)
    {
        throw std::system_error(error, std::generic_category(), what);
    }
}

struct FileDescriptor
{
    int fd = -1;

    ~FileDescriptor()
    {
        close_now();
    }

    void close_now()
    {
        if (fd >= 0)
        {
            close(fd);
            fd = -1;
        }
    }
};

struct SpawnActions
{
    posix_spawn_file_actions_t value;

    SpawnActions()
    {
        check_spawn(posix_spawn_file_actions_init(&value), "spawn actions init");
    }

    ~SpawnActions()
    {
        posix_spawn_file_actions_destroy(&value);
    }
};

struct SpawnAttributes
{
    posix_spawnattr_t value;

    SpawnAttributes()
    {
        check_spawn(posix_spawnattr_init(&value), "spawn attributes init");
    }

    ~SpawnAttributes()
    {
        posix_spawnattr_destroy(&value);
    }
};

bool is_youtube_video(const std::string& url)
{
    return url.starts_with("https://www.youtube.com/watch?") ||
           url.starts_with("https://youtube.com/watch?") ||
           url.starts_with("https://m.youtube.com/watch?") ||
           url.starts_with("https://www.youtube.com/shorts/") ||
           url.starts_with("https://youtube.com/shorts/") ||
           url.starts_with("https://youtu.be/");
}
}

PipelineManager::PipelineManager(const fs::path& executable, const fs::path& data_root)
    : executable_(fs::canonical(executable))
{
    fs::create_directories(data_root);
    data_root_ = fs::canonical(data_root);

    for (const auto* category : {"input_video", "input_image", "output_image"})
    {
        const fs::path path = data_root_ / category;
        fs::create_directories(path);

        if (fs::is_symlink(fs::symlink_status(path)) || !fs::is_directory(path))
        {
            throw std::runtime_error("Invalid workspace directory: " + path.string());
        }
    }

    worker_ = std::thread(&PipelineManager::worker_loop, this);
}

PipelineManager::~PipelineManager()
{
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;

        for (auto& job : queue_)
        {
            job->cancel_requested = true;
            job->snapshot.state = "cancelled";
        }

        queue_.clear();

        if (active_)
        {
            active_->cancel_requested = true;
        }
    }

    cv_.notify_all();

    if (worker_.joinable())
    {
        worker_.join();
    }
}

const fs::path& PipelineManager::data_root() const noexcept
{
    return data_root_;
}

bool PipelineManager::valid_name(const std::string& name)
{
    if (name.empty() || name.size() > 180 || name.front() == '.')
    {
        return false;
    }

    return std::all_of(name.begin(), name.end(), [](unsigned char ch)
    {
        return (ch >= 'a' && ch <= 'z') ||
               (ch >= 'A' && ch <= 'Z') ||
               (ch >= '0' && ch <= '9') ||
               ch == '_' || ch == '-' || ch == '.';
    });
}

fs::path PipelineManager::workspace_path(const std::string& category,
                                         const std::string& name) const
{
    if ((category != "input_video" && category != "input_image" &&
         category != "output_image") || !valid_name(name))
    {
        throw std::invalid_argument("Invalid workspace path.");
    }

    const fs::path base = data_root_ / category;
    const fs::path path = base / name;

    if (fs::is_symlink(fs::symlink_status(base)) ||
        fs::is_symlink(fs::symlink_status(path)))
    {
        throw std::invalid_argument("Symbolic links are not supported.");
    }

    return path;
}

std::vector<std::string> PipelineManager::make_command(const JobRequest& r) const
{
    std::vector<std::string> args{executable_.string()};

    if (r.stage == "download")
    {
        if (r.url.size() > 4096 || r.url.find('\0') != std::string::npos ||
            !is_youtube_video(r.url))
        {
            throw std::invalid_argument("Expected a single HTTPS YouTube video URL.");
        }

        args.insert(args.end(), {"download", r.url, (data_root_ / "input_video").string()});
    }
    else if (r.stage == "extract")
    {
        if (!std::isfinite(r.fps) || (r.fps != 0 && (r.fps < 0.01 || r.fps > 240)))
        {
            throw std::invalid_argument("FPS must be source (0) or 0.01..240.");
        }
        char buffer[64];
        const auto formatted = std::to_chars(buffer, buffer + sizeof(buffer), r.fps);
        if (formatted.ec != std::errc{})
        {
            throw std::invalid_argument("Invalid FPS.");
        }

        args.insert(args.end(), {"extract",
            workspace_path("input_video", r.video).string(),
            workspace_path("input_image", r.project).string(),
            r.fps == 0 ? "source" : std::string(buffer, formatted.ptr)});
        if (!r.video_ranges.empty())
        {
            args.push_back(encode_video_ranges(r.video_ranges));
        }
    }
    else if (r.stage == "scene")
    {
        if (!std::isfinite(r.threshold) || r.threshold <= 0.0 || r.threshold > 1.0)
        {
            throw std::invalid_argument("THRESHOLD must be in (0, 1].");
        }

        args.insert(args.end(), {"scene", workspace_path("input_image", r.project).string(),
                                 std::to_string(r.threshold)});
    }
    else if (r.stage == "batch")
    {
        if (r.max_frames > 1000000 || r.long_edge < 128 || r.long_edge > 2048 ||
            r.long_edge % 32 != 0 || r.prompt.size() > 16000 ||
            r.prompt.find('\0') != std::string::npos)
        {
            throw std::invalid_argument("Invalid batch settings.");
        }

        const std::string output = r.output.empty() ? r.project : r.output;

        const auto input_path = workspace_path("input_image", r.project).string();
        const auto output_path = workspace_path("output_image", output).string();

        if (r.batch_range)
        {
            validate_batch_frame_range(*r.batch_range);
            args.insert(args.end(), {"batch_range", input_path, output_path,
                std::to_string(r.batch_range->first), std::to_string(r.batch_range->last),
                std::to_string(r.long_edge)});
        }
        else
        {
            args.insert(args.end(), {"batch", input_path, output_path,
                std::to_string(r.max_frames), std::to_string(r.long_edge)});
        }

        if (!r.prompt.empty())
        {
            args.push_back(r.prompt);
        }
    }
    else if (r.stage == "consistency")
    {
        if (r.max_pairs > 50000 || r.analysis_edge < 160 || r.analysis_edge > 1280 ||
            !std::isfinite(r.min_score) || r.min_score < 0.0 || r.min_score > 100.0)
        {
            throw std::invalid_argument("Invalid consistency analysis settings.");
        }

        const auto input = workspace_path("input_image", r.project);
        const auto output = workspace_path("output_image", r.output);

        if (!fs::is_directory(input) || !fs::is_directory(output))
        {
            throw std::invalid_argument("Source and generated projects must exist.");
        }

        args.insert(args.end(), {"consistency", input.string(), output.string(),
            std::to_string(r.max_pairs), std::to_string(r.analysis_edge),
            std::to_string(r.min_score), r.save_diagnostics ? "1" : "0"});
    }
    else if (r.stage == "propagate" || r.stage == "adaptive" || r.stage == "segmentation")
    {
        if (r.max_frames > 50000 || r.long_edge < 128 || r.long_edge > 2048 ||
            r.long_edge % 32 != 0 || r.analysis_edge < 160 || r.analysis_edge > 1280 ||
            (r.motion_mode != "farneback" && r.motion_mode != "raft" && r.motion_mode != "raft_ebsynth") ||
            (r.motion_mode != "farneback" && r.analysis_edge > 768) ||
            !std::isfinite(r.propagation_coverage) || r.propagation_coverage < 0.0 ||
            r.propagation_coverage > 1.0 ||
            !AdaptiveKeyframeDefaults::valid_flux_budget(r.max_flux_calls, r.stage == "adaptive") ||
            r.prompt.size() > 16000 || r.prompt.find('\0') != std::string::npos)
        {
            throw std::invalid_argument("Invalid propagation settings.");
        }
        if ((r.stage == "adaptive" || r.stage == "segmentation") &&
            (r.motion_mode == "raft_ebsynth" || r.min_anchor_gap < 1 ||
             r.max_anchor_gap < r.min_anchor_gap || r.max_anchor_gap > 240 ||
             !std::isfinite(r.local_risk_threshold) || r.local_risk_threshold < 0.01 ||
             r.local_risk_threshold > 1.0 || !std::isfinite(r.motion_threshold_px) ||
             r.motion_threshold_px < 0.5 || r.motion_threshold_px > 100.0))
        {
            throw std::invalid_argument("Invalid adaptive keyframe settings.");
        }
        if (r.stage == "segmentation" &&
            (r.analysis_edge > 768 || !std::isfinite(r.foreground_threshold) ||
             r.foreground_threshold < 0.10 || r.foreground_threshold > 0.90 ||
             r.foreground_guard < 2 || r.foreground_guard > 32))
        {
            throw std::invalid_argument("Invalid foreground/background settings.");
        }
        const auto input = workspace_path("input_image", r.project);
        const auto output = workspace_path("output_image", r.output);
        const auto baseline = r.baseline.empty() ? fs::path("-") :
            workspace_path("output_image", r.baseline);
        if (!fs::is_directory(input) || fs::exists(output) ||
            (!r.baseline.empty() && !fs::is_directory(baseline)))
        {
            throw std::invalid_argument("Choose existing source/keyframes and a NEW output project.");
        }
        args.insert(args.end(), {r.stage, input.string(), baseline.string(), output.string(),
            std::to_string(r.max_frames), std::to_string(r.long_edge),
            std::to_string(r.analysis_edge), std::to_string(r.propagation_coverage),
            r.max_flux_calls == AdaptiveKeyframeDefaults::UNLIMITED_FLUX_CALLS ? "unlimited" : std::to_string(r.max_flux_calls),
            r.prompt, r.motion_mode});
        if (r.stage == "adaptive" || r.stage == "segmentation")
        {
            args.insert(args.end(), {std::to_string(r.min_anchor_gap), std::to_string(r.max_anchor_gap),
                std::to_string(r.local_risk_threshold), std::to_string(r.motion_threshold_px),
                r.preserve_background ? "1" : "0"});
        }
        if (r.stage == "segmentation")
        {
            args.insert(args.end(), {std::to_string(r.foreground_threshold),
                std::to_string(r.foreground_guard), r.reuse_refresh ? "1" : "0"});
        }
    }
    else if (r.stage == "geometry")
    {
        CharacterGeometryPolicy::validate(r.geometry);
        if (r.max_frames > 50000 || r.analysis_edge < 320 || r.analysis_edge > 768)
        {
            throw std::invalid_argument("Invalid character geometry frame or analysis settings.");
        }
        const auto input = workspace_path("input_image", r.project);
        const auto baseline = workspace_path("output_image", r.baseline);
        const auto output = workspace_path("output_image", r.output);
        if (!fs::is_directory(input) || !fs::is_directory(baseline) || fs::exists(output))
        {
            throw std::invalid_argument("Choose existing source and baseline and a NEW geometry output.");
        }
        args.insert(args.end(), {"geometry", input.string(), baseline.string(), output.string(),
            std::to_string(r.max_frames), std::to_string(r.analysis_edge),
            std::to_string(r.geometry.confidence), std::to_string(r.geometry.min_change),
            std::to_string(r.geometry.max_scale_change), std::to_string(r.geometry.window),
            r.geometry.silhouette ? "1" : "0"});
    }
    else if (r.stage == "local_scan" || r.stage == "local_repair")
    {
        if (r.analysis_edge < 160 || r.analysis_edge > 1280 || r.max_frames > 50000 ||
            !std::isfinite(r.region_threshold) || r.region_threshold < 0.03 || r.region_threshold > 0.5 ||
            r.max_flux_calls > 50 || r.prompt.size() > 16000 || r.prompt.find('\0') != std::string::npos)
        {
            throw std::invalid_argument("Invalid local region settings.");
        }
        const auto input = workspace_path("input_image", r.project);
        const auto output = workspace_path("output_image", r.output);
        if (!fs::is_directory(input))
        {
            throw std::invalid_argument("Original project does not exist.");
        }
        if (r.stage == "local_scan")
        {
            if (!fs::is_directory(output))
            {
                throw std::invalid_argument("Generated project does not exist.");
            }
            args.insert(args.end(), {"local_scan", input.string(), output.string(),
                std::to_string(r.max_frames), std::to_string(r.analysis_edge),
                std::to_string(r.region_threshold)});
        }
        else
        {
            const auto baseline = workspace_path("output_image", r.baseline);
            const auto donor = r.donor.empty() ? fs::path("-") : workspace_path("output_image", r.donor);
            if (!fs::is_directory(baseline) || fs::exists(output) ||
                (!r.donor.empty() && (!fs::is_directory(donor) || donor == baseline)) ||
                r.regions.empty() || r.regions.size() > 128)
            {
                throw std::invalid_argument("Choose a baseline, optional different donor, regions and a NEW preview project.");
            }
            args.insert(args.end(), {"local_repair", input.string(), baseline.string(), donor.string(),
                output.string(), std::to_string(r.analysis_edge), std::to_string(r.max_flux_calls), r.prompt});
            static const std::regex frame_pattern(R"(frame_[0-9]{8}\.png)");
            for (const auto& region : r.regions)
            {
                if (!std::regex_match(region.frame, frame_pattern) || region.x < 0 || region.y < 0 ||
                    region.x > 32768 || region.y > 32768 ||
                    region.width < 4 || region.height < 4 || region.width > 32768 || region.height > 32768)
                {
                    throw std::invalid_argument("Invalid approved rectangle.");
                }
                args.insert(args.end(), {region.frame, std::to_string(region.x), std::to_string(region.y),
                    std::to_string(region.width), std::to_string(region.height)});
            }
        }
    }
    else if (r.stage == "correction")
    {
        static const std::regex frame_pattern(R"(frame_[0-9]{8}\.png)");

        if (r.max_repairs > 50000 || r.max_flux_calls > 50 ||
            (r.selected_frame != "all" && !std::regex_match(r.selected_frame, frame_pattern)) ||
            r.prompt.size() > 16000 || r.prompt.find('\0') != std::string::npos)
        {
            throw std::invalid_argument("Invalid correction settings.");
        }

        const auto input = workspace_path("input_image", r.project);
        const auto baseline = workspace_path("output_image", r.baseline);
        const auto output = workspace_path("output_image", r.output);

        if (!fs::is_directory(input) || !fs::is_directory(baseline) || fs::exists(output))
        {
            throw std::invalid_argument("Choose existing source and baseline, and a NEW corrected project.");
        }

        args.insert(args.end(), {"correction", input.string(), baseline.string(), output.string(),
            r.selected_frame, std::to_string(r.max_repairs), std::to_string(r.max_flux_calls)});

        if (!r.prompt.empty())
        {
            args.push_back(r.prompt);
        }
    }
    else
    {
        throw std::invalid_argument("Unknown pipeline stage.");
    }

    return args;
}

std::uint64_t PipelineManager::submit(const JobRequest& request)
{
    auto job = std::make_shared<Job>();
    job->sampling_steps = SamplingSettings::validate(request.sampling_steps);
    request.cooldown.validate();
    job->cooldown = request.cooldown;
    job->frame_range = request.batch_range;
    const bool generation_stage = request.stage == "batch" || request.stage == "propagate" ||
        request.stage == "adaptive" || request.stage == "segmentation" || request.stage == "geometry" ||
        request.stage == "correction" || request.stage == "local_scan" || request.stage == "local_repair";
    if (!generation_stage && (job->frame_range || job->cooldown.every_frames))
    {
        throw std::invalid_argument("Frame range/cooldown are only supported for generation and repair jobs.");
    }
    if (job->frame_range)
    {
        validate_batch_frame_range(*job->frame_range);
        if (request.stage != "batch" && job->frame_range->count() > 50000)
        {
            throw std::invalid_argument("Select at most 50,000 frames per run.");
        }
    }
    job->args = make_command(request);
    job->snapshot.stage = request.stage;
    job->snapshot.project = request.project;
    job->snapshot.video = request.video;
    job->snapshot.baseline = request.baseline;
    job->snapshot.output = request.output.empty() ? request.project : request.output;

    std::uint64_t id;

    {
        std::lock_guard lock(mutex_);

        if (stopping_ || queue_.size() >= MAX_QUEUE_SIZE)
        {
            throw std::runtime_error("Job queue is unavailable or full.");
        }

        if (jobs_.size() >= MAX_HISTORY)
        {
            const auto it = std::find_if(jobs_.begin(), jobs_.end(), [](const auto& old)
            {
                return terminal(old->snapshot.state);
            });

            if (it == jobs_.end())
            {
                throw std::runtime_error("Job history is full.");
            }

            jobs_.erase(it);
        }

        id = next_id_++;
        job->snapshot.id = id;
        jobs_.push_back(job);
        queue_.push_back(job);
    }

    cv_.notify_one();
    return id;
}

std::vector<JobSnapshot> PipelineManager::list() const
{
    std::lock_guard lock(mutex_);
    std::vector<JobSnapshot> snapshots;

    for (const auto& job : jobs_)
    {
        snapshots.push_back(job->snapshot);
        snapshots.back().log.clear();
    }

    return snapshots;
}

std::optional<JobSnapshot> PipelineManager::get(std::uint64_t id) const
{
    std::lock_guard lock(mutex_);

    for (const auto& job : jobs_)
    {
        if (job->snapshot.id == id)
        {
            return job->snapshot;
        }
    }

    return std::nullopt;
}

bool PipelineManager::cancel(std::uint64_t id)
{
    std::lock_guard lock(mutex_);

    for (const auto& job : jobs_)
    {
        if (job->snapshot.id != id || terminal(job->snapshot.state))
        {
            continue;
        }

        job->cancel_requested = true;

        if (job->snapshot.state == "queued")
        {
            job->snapshot.state = "cancelled";
            std::erase(queue_, job);
        }
        else
        {
            job->snapshot.state = "cancelling";
        }

        return true;
    }

    return false;
}

bool PipelineManager::cancellation_requested(const std::shared_ptr<Job>& job) const
{
    std::lock_guard lock(mutex_);
    return job->cancel_requested;
}

void PipelineManager::append_log(const std::shared_ptr<Job>& job, const std::string& chunk)
{
    std::lock_guard lock(mutex_);
    auto& info = job->snapshot;
    info.log += chunk;

    if (info.log.size() > MAX_LOG_BYTES)
    {
        info.log.erase(0, info.log.size() - MAX_LOG_BYTES);
    }

    // Read complete cooldown markers even if a pipe read splits a line.
    static const std::regex cooldown_marker(R"(Cooldown deadline: ([0-9]{1,16}) ms\n)");
    for (auto it = std::sregex_iterator(info.log.begin(), info.log.end(), cooldown_marker);
         it != std::sregex_iterator(); ++it)
    {
        info.cooldown_deadline_ms = std::stoll((*it)[1].str());
    }

    // The last matching progress record in the bounded log wins.
    static const std::regex scene_progress(R"(Scanned ([0-9]+)/([0-9]+) frames)");
    static const std::regex batch_progress(R"(Batch progress: ([0-9]+)/([0-9]+) frames)");

    if (info.stage == "batch")
    {
        static const std::regex batch_total(R"(Batch: ([0-9]+)/[0-9]+ frames)");
        std::smatch match;

        if (std::regex_search(info.log, match, batch_total))
        {
            info.progress_total = std::stoull(match[1].str());
        }
    }

    if (info.stage == "scene")
    {
        static const std::regex scene_done(R"(Detected [0-9]+ scenes in ([0-9]+) frames)");
        std::smatch match;

        if (std::regex_search(info.log, match, scene_done))
        {
            info.progress_total = std::stoull(match[1].str());
        }
    }

    static const std::regex consistency_progress(R"(Analyzed ([0-9]+)/([0-9]+) pairs)");
    static const std::regex correction_progress(R"(Corrected ([0-9]+)/([0-9]+) targets)");
    static const std::regex propagation_progress(R"(Propagated ([0-9]+)/([0-9]+) frames)");
    static const std::regex local_scan_progress(R"(Local scan ([0-9]+)/([0-9]+) frames)");
    static const std::regex local_repair_progress(R"(Local repair ([0-9]+)/([0-9]+) frames)");
    static const std::regex geometry_progress(R"(Geometry ([0-9]+)/([0-9]+) steps)");
    const auto* pattern = info.stage == "geometry" ? &geometry_progress :
                          info.stage == "local_scan" ? &local_scan_progress :
                          info.stage == "local_repair" ? &local_repair_progress :
                          (info.stage == "propagate" || info.stage == "adaptive" || info.stage == "segmentation") ? &propagation_progress :
                          info.stage == "scene" ? &scene_progress :
                          info.stage == "batch" ? &batch_progress :
                          info.stage == "consistency" ? &consistency_progress :
                          info.stage == "correction" ? &correction_progress : nullptr;

    if (pattern)
    {
        for (auto it = std::sregex_iterator(info.log.begin(), info.log.end(), *pattern);
             it != std::sregex_iterator(); ++it)
        {
            const auto current = std::stoull((*it)[1].str());
            info.progress_total = std::stoull((*it)[2].str());
            info.progress_current = current;
        }
    }
}

void PipelineManager::worker_loop()
{
    for (;;)
    {
        std::shared_ptr<Job> job;

        {
            std::unique_lock lock(mutex_);

            cv_.wait(lock, [&]()
            {
                return stopping_ || !queue_.empty();
            });

            if (stopping_)
            {
                return;
            }

            job = queue_.front();
            queue_.pop_front();
            active_ = job;
            job->snapshot.state = "running";
        }

        int exit_code = 1;

        try
        {
            exit_code = execute(job);
        }
        catch (const std::exception& e)
        {
            append_log(job, std::string("\nERROR: ") + e.what() + "\n");
        }

        {
            std::lock_guard lock(mutex_);
            auto& info = job->snapshot;
            info.exit_code = exit_code;
            info.cooldown_deadline_ms = 0;

            if (job->cancel_requested)
            {
                info.state = "cancelled";
            }
            else if (exit_code == 0)
            {
                info.state = "completed";
                info.progress_current = info.progress_total;
            }
            else
            {
                info.state = "failed";
            }

            active_.reset();
        }
    }
}

int PipelineManager::execute(const std::shared_ptr<Job>& job)
{
    if (cancellation_requested(job))
    {
        return 130;
    }

    int pipe_fds[2];

    if (pipe2(pipe_fds, O_CLOEXEC) != 0)
    {
        throw std::system_error(errno, std::generic_category(), "pipe2");
    }

    FileDescriptor read_end{pipe_fds[0]};
    FileDescriptor write_end{pipe_fds[1]};

    const int flags = fcntl(read_end.fd, F_GETFL);

    if (flags < 0 || fcntl(read_end.fd, F_SETFL, flags | O_NONBLOCK) < 0)
    {
        throw std::system_error(errno, std::generic_category(), "fcntl");
    }

    SpawnActions actions;
    check_spawn(posix_spawn_file_actions_adddup2(&actions.value, write_end.fd, STDOUT_FILENO), "dup stdout");
    check_spawn(posix_spawn_file_actions_adddup2(&actions.value, write_end.fd, STDERR_FILENO), "dup stderr");
    check_spawn(posix_spawn_file_actions_addclose(&actions.value, read_end.fd), "close read pipe");
    check_spawn(posix_spawn_file_actions_addclose(&actions.value, write_end.fd), "close write pipe");
    check_spawn(posix_spawn_file_actions_addopen(&actions.value, STDIN_FILENO,
                                               "/dev/null", O_RDONLY, 0), "redirect stdin");

    SpawnAttributes attrs;
    check_spawn(posix_spawnattr_setpgroup(&attrs.value, 0), "set process group");
    check_spawn(posix_spawnattr_setflags(&attrs.value, POSIX_SPAWN_SETPGROUP), "set spawn flags");

    std::vector<char*> argv;

    for (auto& arg : job->args)
    {
        argv.push_back(arg.data());
    }

    argv.push_back(nullptr);

    // Each queued job owns its own sampling setting. Do not mutate the
    // server process environment, which is shared with other threads/jobs.
    const std::vector<std::string> prefixes{
        std::string(SamplingSettings::ENV_NAME) + "=",
        std::string(GenerationWorkSettings::FIRST_ENV) + "=",
        std::string(GenerationWorkSettings::LAST_ENV) + "=",
        std::string(GenerationWorkSettings::COOLDOWN_FRAMES_ENV) + "=",
        std::string(GenerationWorkSettings::COOLDOWN_SECONDS_ENV) + "="};
    std::vector<std::string> settings{
        prefixes[0] + std::to_string(job->sampling_steps),
        prefixes[3] + std::to_string(job->cooldown.every_frames),
        prefixes[4] + std::to_string(job->cooldown.seconds)};
    if (job->frame_range)
    {
        settings.push_back(prefixes[1] + std::to_string(job->frame_range->first));
        settings.push_back(prefixes[2] + std::to_string(job->frame_range->last));
    }
    std::vector<char*> worker_env;
    for (char** entry = environ; *entry; ++entry)
    {
        if (std::none_of(prefixes.begin(), prefixes.end(), [&](const auto& prefix)
            { return std::string_view(*entry).starts_with(prefix); }))
        {
            worker_env.push_back(*entry);
        }
    }
    for (auto& setting : settings)
    {
        worker_env.push_back(setting.data());
    }
    worker_env.push_back(nullptr);

    pid_t pid = 0;
    check_spawn(posix_spawn(&pid, argv[0], &actions.value, &attrs.value,
                            argv.data(), worker_env.data()), "start engine worker");

    write_end.close_now();

    bool terminating = false;
    auto terminate_time = Clock::now();
    int status = 0;
    bool reaped = false;

    const auto drain = [&]()
    {
        char buffer[4096];

        // Bound each drain so a very noisy process cannot delay cancellation.
        for (int i = 0; i < 32; ++i)
        {
            const auto n = read(read_end.fd, buffer, sizeof(buffer));

            if (n > 0)
            {
                append_log(job, std::string(buffer, static_cast<std::size_t>(n)));
            }
            else if (n < 0 && errno == EINTR)
            {
                continue;
            }
            else
            {
                break;
            }
        }
    };

    try
    {
        for (;;)
        {
            if (cancellation_requested(job))
            {
                if (!terminating)
                {
                    kill(-pid, SIGTERM);
                    terminating = true;
                    terminate_time = Clock::now();
                }
                else if (Clock::now() - terminate_time > std::chrono::seconds(2))
                {
                    kill(-pid, SIGKILL);
                }
            }

            drain();

            const pid_t result = waitpid(pid, &status, WNOHANG);

            if (result == pid)
            {
                reaped = true;

                if (terminating)
                {
                    kill(-pid, SIGKILL);
                }

                drain();
                break;
            }

            if (result < 0 && errno != EINTR)
            {
                throw std::system_error(errno, std::generic_category(), "waitpid");
            }

            // A fixed sleep avoids a busy loop after the log pipe reaches EOF.
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    catch (...)
    {
        if (!reaped)
        {
            kill(-pid, SIGKILL);

            while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
            {
            }
        }

        throw;
    }

    if (WIFEXITED(status))
    {
        return WEXITSTATUS(status);
    }

    if (WIFSIGNALED(status))
    {
        return 128 + WTERMSIG(status);
    }

    return 1;
}
