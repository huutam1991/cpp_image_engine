#include "VideoDownloader.hpp"

#include <cerrno>
#include <spawn.h>
#include <stdexcept>
#include <system_error>
#include <sys/wait.h>
#include <vector>

extern char** environ;

int VideoDownloader::download(const std::string& url,
                              const std::filesystem::path& output_dir)
{
    if (!url.starts_with("https://www.youtube.com/watch?") &&
        !url.starts_with("https://youtube.com/watch?") &&
        !url.starts_with("https://m.youtube.com/watch?") &&
        !url.starts_with("https://www.youtube.com/shorts/") &&
        !url.starts_with("https://youtube.com/shorts/") &&
        !url.starts_with("https://youtu.be/"))
    {
        throw std::invalid_argument("Expected a single YouTube video URL.");
    }

    if (output_dir.empty())
    {
        throw std::invalid_argument("Output directory cannot be empty.");
    }

    std::filesystem::create_directories(output_dir);

    // Download only the best available video stream, without transcoding.
    std::vector<std::string> args
    {
        "yt-dlp",
        "--ignore-config",
        "--js-runtimes", "node",
        "--no-playlist",
        "--no-overwrites",
        "--format", "bestvideo",
        "--format-sort", "res,fps",
        "--paths", std::filesystem::absolute(output_dir).string(),
        "--output", "%(id)s.%(ext)s",
        "--no-simulate",
        "--print", "after_move:filepath",
        "--progress",
        "--",
        url
    };

    std::vector<char*> argv;
    argv.reserve(args.size() + 1);

    for (auto& arg : args)
    {
        argv.push_back(arg.data());
    }

    argv.push_back(nullptr);

    pid_t pid = 0;

    // Each argument is passed directly; no shell expansion.
    const int error = posix_spawnp(&pid, argv[0], nullptr, nullptr,
                                   argv.data(), environ);

    if (error != 0)
    {
        throw std::system_error(error, std::generic_category(),
                                "Cannot start yt-dlp");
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
