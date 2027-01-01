#include "VideoFrameExtractor.hpp"

#include <cerrno>
#include <iostream>
#include <spawn.h>
#include <stdexcept>
#include <string>
#include <system_error>
#include <sys/wait.h>
#include <vector>

extern char** environ;

namespace fs = std::filesystem;

int VideoFrameExtractor::extract(const fs::path& input_video,
                                 const fs::path& output_dir,
                                 int fps)
{
    if (!fs::is_regular_file(input_video))
    {
        throw std::runtime_error("Video file not found: " + input_video.string());
    }

    if (output_dir.empty() || fps <= 0)
    {
        throw std::invalid_argument("Expected an output directory and FPS > 0.");
    }

    const fs::path target = fs::absolute(output_dir);

    if (target.string().find('%') != std::string::npos)
    {
        throw std::invalid_argument("Output directory cannot contain '%'.");
    }

    fs::create_directories(target);

    // Never mix old frames with a new sequence or overwrite existing files.
    if (!fs::is_empty(target))
    {
        throw std::runtime_error("Output directory must be empty: " + target.string());
    }

    const std::string filter = "fps=" + std::to_string(fps) + ":start_time=0";
    const fs::path pattern = target / "frame_%08d.png";

    // No resizing. PNG is losslessly encoded from the decoded RGB pixels.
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
        "-dn",
        "-vf", filter,
        "-vsync", "0",
        "-c:v", "png",
        "-pix_fmt", "rgb24",
        "-compression_level", "3",
        "-threads", "2",
        "-start_number", "0",
        pattern.string()
    };

    std::vector<char*> argv;
    argv.reserve(args.size() + 1);

    for (auto& arg : args)
    {
        argv.push_back(arg.data());
    }

    argv.push_back(nullptr);

    pid_t pid = 0;

    const int error = posix_spawnp(&pid, argv[0], nullptr, nullptr,
                                   argv.data(), environ);

    if (error != 0)
    {
        throw std::system_error(error, std::generic_category(),
                                "Cannot start ffmpeg");
    }

    int status = 0;
    pid_t result;

    do
    {
        result = waitpid(pid, &status, 0);
    }
    while (result == -1 && errno == EINTR);

    if (result == -1)
    {
        throw std::system_error(errno, std::generic_category(),
                                "waitpid failed");
    }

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

        std::cout << "Extracted " << count << " frames at " << fps
                  << " FPS into " << target << '\n';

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
