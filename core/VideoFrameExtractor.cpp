#include "VideoFrameExtractor.hpp"

#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <csignal>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <poll.h>
#include <spawn.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

extern char** environ;

namespace fs = std::filesystem;

namespace
{
using Clock = std::chrono::steady_clock;

std::optional<double> positive_number(std::string_view text)
{
    double value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() ||
        !std::isfinite(value) || value <= 0)
    {
        return std::nullopt;
    }
    return value;
}

std::optional<VideoFrameRate> parse_rate(const std::string& rate, const std::string& kind)
{
    const auto slash = rate.find('/');
    const auto numerator = positive_number(std::string_view(rate).substr(0, slash));
    const auto denominator = slash == std::string::npos ? std::optional<double>(1.0) :
        positive_number(std::string_view(rate).substr(slash + 1));
    if (!numerator || !denominator)
    {
        return std::nullopt;
    }
    const auto fps = *numerator / *denominator;
    if (!std::isfinite(fps) || fps <= 0)
    {
        return std::nullopt;
    }
    return VideoFrameRate{fps, rate, kind};
}

std::string decimal_rate(double fps)
{
    char buffer[64];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), fps);
    if (result.ec != std::errc{})
    {
        throw std::invalid_argument("Cannot format FPS.");
    }
    return std::string(buffer, result.ptr);
}

std::vector<char*> argv_for(std::vector<std::string>& args)
{
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (auto& arg : args)
    {
        argv.push_back(arg.data());
    }
    argv.push_back(nullptr);
    return argv;
}

int wait_for_child(pid_t pid)
{
    int status = 0;
    pid_t result;
    do
    {
        result = waitpid(pid, &status, 0);
    }
    while (result == -1 && errno == EINTR);
    if (result == -1)
    {
        throw std::system_error(errno, std::generic_category(), "waitpid failed");
    }
    return status;
}

struct Fd
{
    int value;
    ~Fd()
    {
        if (value >= 0)
        {
            close(value);
        }
    }
    void close_now()
    {
        if (value >= 0)
        {
            close(value);
            value = -1;
        }
    }
};

struct SpawnActions
{
    posix_spawn_file_actions_t actions;
    SpawnActions()
    {
        const int error = posix_spawn_file_actions_init(&actions);
        if (error)
        {
            throw std::system_error(error, std::generic_category(), "FFmpeg subprocess spawn actions");
        }
    }
    ~SpawnActions()
    {
        posix_spawn_file_actions_destroy(&actions);
    }
};

void check_spawn(int error)
{
    if (error)
    {
        throw std::system_error(error, std::generic_category(), "Cannot configure or start FFmpeg subprocess");
    }
}

// A bounded ffprobe subprocess without shell interpolation. In particular,
// dashboard requests cannot block indefinitely reading a damaged input file.
std::string probe_output(const fs::path& file)
{
    int pipe_fds[2];
    if (pipe2(pipe_fds, O_CLOEXEC) != 0)
    {
        throw std::system_error(errno, std::generic_category(), "Cannot create ffprobe pipe");
    }
    Fd reader{pipe_fds[0]}, writer{pipe_fds[1]};
    SpawnActions actions;
    check_spawn(posix_spawn_file_actions_adddup2(&actions.actions, writer.value, STDOUT_FILENO));
    check_spawn(posix_spawn_file_actions_addclose(&actions.actions, reader.value));
    check_spawn(posix_spawn_file_actions_addclose(&actions.actions, writer.value));
    std::vector<std::string> args{"ffprobe", "-v", "error", "-select_streams", "V:0",
        "-show_entries", "stream=avg_frame_rate,r_frame_rate",
        "-of", "default=noprint_wrappers=1", fs::absolute(file).string()};
    auto argv = argv_for(args);
    pid_t pid = 0;
    check_spawn(posix_spawnp(&pid, argv[0], &actions.actions, nullptr, argv.data(), environ));
    writer.close_now();
    const auto deadline = Clock::now() + std::chrono::seconds(10);
    std::string output;
    bool reaped = false;
    try
    {
        for (;;)
        {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
            if (remaining <= 0)
            {
                throw std::runtime_error("FFprobe timed out reading source FPS.");
            }
            pollfd fd{reader.value, POLLIN, 0};
            const int ready = poll(&fd, 1, static_cast<int>(remaining));
            if (ready < 0 && errno == EINTR)
            {
                continue;
            }
            if (ready <= 0 || (fd.revents & (POLLERR | POLLNVAL)))
            {
                throw std::runtime_error("Cannot read source FPS from ffprobe.");
            }
            char buffer[512];
            const auto n = read(reader.value, buffer, sizeof(buffer));
            if (n < 0 && errno == EINTR)
            {
                continue;
            }
            if (n < 0)
            {
                throw std::system_error(errno, std::generic_category(), "ffprobe read failed");
            }
            if (n == 0)
            {
                break;
            }
            output.append(buffer, static_cast<std::size_t>(n));
            if (output.size() > 4096)
            {
                throw std::runtime_error("Unexpected ffprobe response size.");
            }
        }
        int status = 0;
        for (;;)
        {
            const auto result = waitpid(pid, &status, WNOHANG);
            if (result == pid)
            {
                reaped = true;
                break;
            }
            if (result < 0 && errno != EINTR)
            {
                throw std::system_error(errno, std::generic_category(), "ffprobe waitpid failed");
            }
            if (Clock::now() >= deadline)
            {
                throw std::runtime_error("FFprobe timed out.");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        {
            throw std::runtime_error("FFprobe could not read the video stream.");
        }
    }
    catch (...)
    {
        if (!reaped)
        {
            kill(pid, SIGKILL);
            try
            {
                (void)wait_for_child(pid);
            }
            catch (...)
            {
            }
        }
        throw;
    }
    return output;
}

// Keep the selection on the source timeline (after optional FPS resampling).
// A tiny tolerance avoids binary roundoff at exact millisecond boundaries.
std::string range_expression(const VideoTimeRange& range)
{
    return "gte(t*1000+0.000001," + std::to_string(range.start_ms) +
        ")*lt(t*1000+0.000001," + std::to_string(range.end_ms) + ")";
}

std::string selection_filter(const std::vector<VideoTimeRange>& ranges,
                             const std::string& fps_filter)
{
    std::string filter = "setpts=PTS-STARTPTS";
    if (!fps_filter.empty())
    {
        filter += "," + fps_filter;
    }
    filter += ",select='";
    for (std::size_t i = 0; i < ranges.size(); ++i)
    {
        if (i)
        {
            filter += '+';
        }
        filter += range_expression(ranges[i]);
    }
    filter += "'";
    // Older FFmpeg (including 4.2 on Ubuntu 20.04) skips metadata=add
    // when a decoded frame has no metadata dictionary. Read the actual
    // selected timestamps instead; no estimation from average FPS.
    if (ranges.size() > 1)
    {
        filter += ",showinfo=checksum=0";
    }
    return filter;
}

struct SelectionCuts
{
    const std::vector<VideoTimeRange>& ranges;
    std::vector<std::size_t> cuts;
    std::size_t frame_count = 0;
    std::size_t segment = 0;
    std::size_t observed_segments = 0;
    double time_base = 0;

    explicit SelectionCuts(const std::vector<VideoTimeRange>& selected_ranges)
        : ranges(selected_ranges)
    {
    }

    // showinfo provides integer PTS and the input timebase, even for
    // metadata-free VP9 frames. Do not use the rounded pts_time field.
    bool consume(std::string_view line)
    {
        const auto prefix = line.find("[Parsed_showinfo_");
        if (prefix == std::string_view::npos)
        {
            return false;
        }
        const auto header = line.find("] ", prefix);
        if (header == std::string_view::npos)
        {
            return false;
        }
        line.remove_prefix(header + 2);
        constexpr std::string_view config = "config in time_base: ";
        if (line.starts_with(config))
        {
            line.remove_prefix(config.size());
            const auto rate = parse_rate(std::string(line.substr(0, line.find(','))), "timebase");
            if (!rate)
            {
                throw std::runtime_error("Invalid extraction timestamp timebase.");
            }
            time_base = rate->fps;
        }
        else if (line.starts_with("n:"))
        {
            const auto field = line.find(" pts:");
            if (field == std::string_view::npos || time_base <= 0)
            {
                throw std::runtime_error("Missing extraction timestamp or timebase.");
            }
            line.remove_prefix(field + 5);
            const auto first = line.find_first_not_of(' ');
            if (first == std::string_view::npos)
            {
                throw std::runtime_error("Missing extraction timestamp.");
            }
            line.remove_prefix(first);
            std::int64_t pts = 0;
            const auto parsed = std::from_chars(line.data(), line.data() + line.size(), pts);
            if (parsed.ec != std::errc{} || parsed.ptr == line.data() + line.size() || *parsed.ptr != ' ')
            {
                throw std::runtime_error("Invalid extraction timestamp.");
            }

            // Apply the same half-open interval expression as FFmpeg select.
            const double ms = static_cast<double>(pts) * time_base * 1000.0 + 0.000001;
            const auto previous = segment;
            while (segment < ranges.size() && ms >= ranges[segment].end_ms)
            {
                ++segment;
            }
            if (segment == ranges.size() || ms < ranges[segment].start_ms)
            {
                throw std::runtime_error("Extracted timestamp outside the selected intervals.");
            }
            if (frame_count == 0 || segment != previous)
            {
                ++observed_segments;
                if (frame_count != 0)
                {
                    cuts.push_back(frame_count);
                }
            }
            ++frame_count;
        }
        // Suppress per-frame showinfo diagnostics, not FFmpeg progress.
        return true;
    }
};

int run_extraction(std::vector<char*>& argv, SelectionCuts* selection)
{
    pid_t pid = 0;
    if (!selection)
    {
        check_spawn(posix_spawnp(&pid, argv[0], nullptr, nullptr, argv.data(), environ));
        return wait_for_child(pid);
    }

    int pipe_fds[2];
    if (pipe2(pipe_fds, O_CLOEXEC) != 0)
    {
        throw std::system_error(errno, std::generic_category(), "Cannot create extraction timestamp pipe");
    }
    Fd reader{pipe_fds[0]}, writer{pipe_fds[1]};
    SpawnActions actions;
    check_spawn(posix_spawn_file_actions_adddup2(&actions.actions, writer.value, STDERR_FILENO));
    check_spawn(posix_spawn_file_actions_addclose(&actions.actions, reader.value));
    check_spawn(posix_spawn_file_actions_addclose(&actions.actions, writer.value));
    check_spawn(posix_spawnp(&pid, argv[0], &actions.actions, nullptr, argv.data(), environ));
    writer.close_now();
    try
    {
        std::string pending;
        const auto process_line = [&](std::string_view line, char delimiter)
        {
            if (!selection->consume(line))
            {
                std::cerr << line << delimiter;
            }
        };
        for (;;)
        {
            char buffer[8192];
            const auto n = read(reader.value, buffer, sizeof(buffer));
            if (n < 0 && errno == EINTR)
            {
                continue;
            }
            if (n < 0)
            {
                throw std::system_error(errno, std::generic_category(), "Cannot read extraction timestamps");
            }
            if (n == 0)
            {
                break;
            }
            pending.append(buffer, static_cast<std::size_t>(n));
            std::size_t start = 0;
            for (;;)
            {
                const auto end = pending.find_first_of("\r\n", start);
                if (end == std::string::npos)
                {
                    break;
                }
                process_line(std::string_view(pending).substr(start, end - start), pending[end]);
                start = end + 1;
            }
            pending.erase(0, start);
            if (pending.size() > 1024 * 1024)
            {
                throw std::runtime_error("Unexpectedly long extraction log line.");
            }
        }
        if (!pending.empty())
        {
            process_line(pending, '\n');
        }
    }
    catch (...)
    {
        kill(pid, SIGKILL);
        try
        {
            (void)wait_for_child(pid);
        }
        catch (...)
        {
        }
        throw;
    }
    return wait_for_child(pid);
}

void save_selection_cuts(const fs::path& target, const SelectionCuts& selection,
                         std::size_t frame_count)
{
    if (selection.ranges.size() > 1)
    {
        if (selection.frame_count != frame_count)
        {
            throw std::runtime_error("Extraction timestamp count (" + std::to_string(selection.frame_count) +
                ") does not match output frame count (" + std::to_string(frame_count) + ").");
        }
        if (selection.observed_segments < selection.ranges.size())
        {
            std::cout << "Selected intervals without frames: " <<
                selection.ranges.size() - selection.observed_segments << '\n';
        }
    }
    // A single interval has no internal edit boundary.
    std::ofstream out(target / ".frame_cuts");
    for (const auto cut : selection.cuts)
    {
        out << cut << '\n';
    }
    out.close();
    if (!out)
    {
        throw std::runtime_error("Cannot save extraction cuts.");
    }
}

void save_rate(const fs::path& target, const VideoFrameRate& rate)
{
    // Keep a simple sidecar with the exact rational/decimal string. Existing
    // frame listing and scene detection only inspect frame_*.png files.
    const auto path = target / ".frame_rate";
    if (fs::exists(path) || fs::is_symlink(fs::symlink_status(path)))
    {
        throw std::runtime_error("Unexpected existing frame rate sidecar.");
    }
    std::ofstream out(path, std::ios::trunc);
    out << rate.rate << '\n' << rate.kind << '\n';
    out.close();
    if (!out)
    {
        throw std::runtime_error("Cannot save frame rate metadata.");
    }
}
}

std::optional<VideoFrameRate> VideoFrameExtractor::probe(const fs::path& input_video)
{
    if (fs::is_symlink(fs::symlink_status(input_video)) || !fs::is_regular_file(input_video))
    {
        throw std::invalid_argument("Video file not found or is a symbolic link: " + input_video.string());
    }
    const auto output = probe_output(input_video);
    std::optional<VideoFrameRate> average, nominal;
    std::size_t start = 0;
    while (start < output.size())
    {
        const auto end = output.find('\n', start);
        const auto line = output.substr(start, end == std::string::npos ? end : end - start);
        if (line.starts_with("avg_frame_rate="))
        {
            average = parse_rate(line.substr(15), "average");
        }
        else if (line.starts_with("r_frame_rate="))
        {
            nominal = parse_rate(line.substr(13), "nominal");
        }
        if (end == std::string::npos)
        {
            break;
        }
        start = end + 1;
    }
    return average ? average : nominal;
}

std::optional<VideoFrameRate> VideoFrameExtractor::extracted_rate(const fs::path& output_dir)
{
    const auto path = output_dir / ".frame_rate";
    if (fs::is_symlink(fs::symlink_status(output_dir)) || fs::is_symlink(fs::symlink_status(path)) ||
        !fs::is_regular_file(path) || fs::file_size(path) > 128)
    {
        return std::nullopt;
    }
    std::ifstream in(path);
    std::string rate, kind;
    std::getline(in, rate);
    std::getline(in, kind);
    if (kind != "average" && kind != "nominal" && kind != "requested")
    {
        return std::nullopt;
    }
    return parse_rate(rate, kind);
}

int VideoFrameExtractor::extract(const fs::path& input_video,
                                 const fs::path& output_dir,
                                 double fps, const std::vector<VideoTimeRange>& requested_ranges)
{
    const auto ranges = normalize_video_ranges(requested_ranges);
    if (!fs::is_regular_file(input_video))
    {
        throw std::runtime_error("Video file not found: " + input_video.string());
    }

    if (output_dir.empty() || !std::isfinite(fps) || (fps != 0 && (fps < 0.01 || fps > 240)))
    {
        throw std::invalid_argument("Expected an output directory and source FPS (0) or a rate of 0.01..240.");
    }

    const fs::path target = fs::absolute(output_dir);

    if (target.string().find('%') != std::string::npos ||
        fs::is_symlink(fs::symlink_status(target)))
    {
        throw std::invalid_argument("Output directory cannot contain '%' or be a symbolic link.");
    }

    fs::create_directories(target);

    // Never mix old frames with a new sequence or overwrite existing files.
    if (!fs::is_empty(target))
    {
        throw std::runtime_error("Output directory must be empty: " + target.string());
    }

    std::optional<VideoFrameRate> rate;
    if (fps == 0)
    {
        try
        {
            rate = probe(input_video);
        }
        catch (const std::exception& error)
        {
            std::cerr << "FPS metadata unavailable; preserving all source frames: " << error.what() << '\n';
        }
    }
    else
    {
        rate = VideoFrameRate{fps, decimal_rate(fps), "requested"};
    }

    const fs::path pattern = target / "frame_%08d.png";

    // Native mode deliberately has no fps filter: it preserves every decoded
    // frame, including variable-rate input, without rounding NTSC rates.
    std::vector<std::string> args
    {
        "ffmpeg",
        "-hide_banner",
        "-nostdin",
        "-n",
        "-noautorotate",
        "-i", fs::absolute(input_video).string(),
        "-map", "0:V:0",
        "-an",
        "-sn",
        "-dn"
    };
    const std::string fps_filter = fps != 0 ? "fps=" + rate->rate + ":start_time=0" : "";
    if (!ranges.empty())
    {
        args.insert(args.end(), {"-vf", selection_filter(ranges, fps_filter)});
        std::cout << "Extracting " << ranges.size() << " selected intervals.\n";
    }
    else if (!fps_filter.empty())
    {
        args.insert(args.end(), {"-vf", fps_filter});
    }
    args.insert(args.end(), {
        "-vsync", "0", "-c:v", "png", "-pix_fmt", "rgb24", "-compression_level", "3",
        "-threads", "2", "-start_number", "0", pattern.string()
    });
    auto argv = argv_for(args);
    SelectionCuts selection{ranges};
    const int status = run_extraction(argv, ranges.size() > 1 ? &selection : nullptr);
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
    {
        std::size_t count = 0;
        for (const auto& entry : fs::directory_iterator(target))
        {
            if (entry.is_regular_file() && entry.path().extension() == ".png")
            {
                ++count;
            }
        }
        if (count == 0)
        {
            throw std::runtime_error("FFmpeg produced no frames.");
        }
        if (!ranges.empty())
        {
            save_selection_cuts(target, selection, count);
        }
        if (rate)
        {
            save_rate(target, *rate);
        }
        std::cout << "Extracted " << count << " frames at "
                  << (rate ? rate->rate : "native (unknown FPS)") << " FPS into " << target << '\n';
        return 0;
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
