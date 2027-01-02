#include "SharedGeneration.hpp"

#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <fstream>
#include <iomanip>
#include <random>
#include <sstream>
#include <system_error>
#include <sys/stat.h>
#include <unistd.h>

namespace SharedGeneration
{
namespace
{
std::mutex gate_mutex;

void checked_directory(const fs::path& dir)
{
    PropagationOutputPolicy::require_directory_or_missing(dir);
    fs::create_directories(dir);
    PropagationOutputPolicy::require_directory_or_missing(dir);
}

int open_lock(const fs::path& file)
{
    PropagationOutputPolicy::require_regular_or_missing(file);
    const int fd = open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0660);
    if (fd < 0)
    {
        throw std::system_error(errno, std::generic_category(), "Open shared filesystem lock");
    }
    return fd;
}

bool lock_bytes(int fd, off_t first, off_t length, bool wait)
{
    struct flock lock{};
    lock.l_type = F_WRLCK;
    lock.l_whence = SEEK_SET;
    lock.l_start = first;
    lock.l_len = length;
    while (fcntl(fd, wait ? F_SETLKW : F_SETLK, &lock) < 0)
    {
        if (errno == EINTR)
        {
            continue;
        }
        if (!wait && (errno == EACCES || errno == EAGAIN))
        {
            return false;
        }
        throw std::system_error(errno, std::generic_category(), "Shared filesystem byte lock");
    }
    return true;
}

// fcntl locks are process-scoped, so also serialize HTTP threads locally.
class Gate
{
    std::unique_lock<std::mutex> local_{gate_mutex};
    int fd_ = -1;
public:
    explicit Gate(const fs::path& output)
    {
        checked_directory(output);
        checked_directory(workers_path(output));
        fd_ = open_lock(workers_path(output) / "control.lock");
        try
        {
            lock_bytes(fd_, 0, 1, true);
        }
        catch (...)
        {
            close(fd_);
            throw;
        }
    }
    ~Gate() { close(fd_); }
};

std::string new_id()
{
    std::random_device random;
    std::ostringstream id;
    id << std::hex << now_ms() << '-' << getpid() << '-' << random() << random();
    return id.str();
}

bool valid_id(const std::string& id)
{
    return !id.empty() && id.size() < 100 && id.find_first_not_of("0123456789abcdef-") == std::string::npos;
}

Json decorate(Json state)
{
    const auto age = now_ms() - state.at("heartbeat_ms").get<std::int64_t>();
    state["offline"] = age > offline_ms;
    return state;
}

BatchFrameRange claimed_range(const Json& state)
{
    BatchFrameRange range{state.at("first_frame").get<std::size_t>(), state.at("last_frame").get<std::size_t>()};
    validate_batch_frame_range(range);
    return range;
}
}

std::int64_t now_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string machine_name()
{
    char name[256]{};
    return gethostname(name, sizeof(name) - 1) == 0 ? name : "unknown";
}

Json hardware()
{
    std::string cpu = "Unknown CPU", gpu;
    std::ifstream in("/proc/cpuinfo");
    for (std::string line; std::getline(in, line);)
    {
        if (line.starts_with("model name") && line.find(':') != std::string::npos)
        {
            cpu = line.substr(line.find(':') + 1);
            while (!cpu.empty() && cpu.front() == ' ')
            {
                cpu.erase(cpu.begin());
            }
            break;
        }
    }
    if (FILE* pipe = popen("timeout 4s nvidia-smi --query-gpu=name,memory.total --format=csv,noheader 2>/dev/null", "r"))
    {
        char line[512]{};
        while (fgets(line, sizeof(line), pipe) && gpu.size() < 1024)
        {
            gpu += line;
        }
        pclose(pipe);
    }
    while (!gpu.empty() && (gpu.back() == '\n' || gpu.back() == '\r'))
    {
        gpu.pop_back();
    }
    return {{"machine", machine_name()}, {"cpu", cpu}, {"gpu", gpu.empty() ? "GPU not reported" : gpu}};
}

fs::path workers_path(const fs::path& output)
{
    PropagationOutputPolicy::require_directory_or_missing(output);
    const auto path = output / ".workers";
    PropagationOutputPolicy::require_directory_or_missing(path);
    return path;
}

Json read_json(const fs::path& path)
{
    PropagationOutputPolicy::require_regular_or_missing(path);
    if (!fs::is_regular_file(path) || fs::file_size(path) > 64 * 1024 * 1024)
    {
        throw std::runtime_error("Invalid shared metadata: " + path.string());
    }
    std::ifstream stream(path);
    return Json::parse(stream);
}

void atomic_json(const fs::path& path, const Json& value)
{
    PropagationOutputPolicy::require_regular_or_missing(path);
    std::string name = (path.parent_path() / ".metadata.XXXXXX").string();
    const int fd = mkstemp(name.data());
    if (fd < 0)
    {
        throw std::system_error(errno, std::generic_category(), "Create shared metadata");
    }
    if (fchmod(fd, 0660) != 0)
    {
        const auto error = errno;
        close(fd);
        fs::remove(name);
        throw std::system_error(error, std::generic_category(), "Set shared metadata permissions");
    }
    close(fd);
    try
    {
        std::ofstream stream(name, std::ios::binary | std::ios::trunc);
        stream << value.dump() << '\n';
        stream.close();
        if (!stream)
        {
            throw std::runtime_error("Write shared metadata failed");
        }
        fs::rename(name, path);
    }
    catch (...)
    {
        std::error_code ec;
        fs::remove(name, ec);
        throw;
    }
}

Json list(const fs::path& output)
{
    Json result = Json::array();
    const auto dir = workers_path(output);
    if (!fs::is_directory(dir))
    {
        return result;
    }
    for (const auto& entry : fs::directory_iterator(dir))
    {
        if (entry.path().extension() != ".json" || !valid_id(entry.path().stem().string()))
        {
            continue;
        }
        try
        {
            auto state = read_json(entry.path());
            if (state.at("id") != entry.path().stem().string())
            {
                throw std::runtime_error("Mismatched shared worker ID");
            }
            (void)claimed_range(state);
            result.push_back(decorate(std::move(state)));
        }
        catch (...)
        {
            // A successfully finished worker can remove its file during a read.
            if (fs::exists(entry.path()))
            {
                throw; // Fail closed on corrupted status files.
            }
        }
    }
    return result;
}

bool conflict(const Json& worker, const BatchFrameRange& range)
{
    return worker.value("state", std::string{}) == "checking" ||
        intersect_batch_frame_ranges(claimed_range(worker), range).has_value();
}

void require_available(const fs::path& output, const BatchFrameRange& range)
{
    for (const auto& worker : list(output))
    {
        if (conflict(worker, range))
        {
            throw std::invalid_argument("Output reservation overlaps " +
                worker.value("machine", std::string("another worker")) + " (frames " +
                std::to_string(worker.at("first_frame").get<std::size_t>()) + "-" +
                std::to_string(worker.at("last_frame").get<std::size_t>()) +
                "). Wait or release a confirmed offline worker.");
        }
    }
}

void release_offline(const fs::path& output, const std::string& id)
{
    if (!valid_id(id) || !fs::is_directory(workers_path(output)))
    {
        throw std::invalid_argument("Unknown worker");
    }
    Gate gate(output);
    const auto path = workers_path(output) / (id + ".json");
    const auto state = decorate(read_json(path));
    if (state.at("id") != id || !state.at("offline").get<bool>())
    {
        throw std::invalid_argument("Worker heartbeat is still active.");
    }
    const auto range = claimed_range(state);
    const int fd = open_lock(workers_path(output) / "ranges.lock");
    try
    {
        if (!lock_bytes(fd, range.first, range.count(), false))
        {
            throw std::invalid_argument("Worker still owns its filesystem lease; stop it first.");
        }
        // Check again after acquiring the lease, in case heartbeat resumed.
        if (!decorate(read_json(path)).at("offline").get<bool>())
        {
            throw std::invalid_argument("Worker heartbeat resumed.");
        }
        fs::remove(path);
        const auto metadata = metadata_path(output);
        if (!metadata.empty())
        {
            std::error_code ignored;
            fs::remove_all(metadata.parent_path() / ("worker-" + id), ignored);
        }
    }
    catch (...)
    {
        close(fd);
        throw;
    }
    close(fd);
}

Claim::Claim(const fs::path& output, BatchFrameRange range, Json info,
             const std::function<void()>& initialize)
    : output_(output), id_(new_id()), range_(range), info_(std::move(info))
{
    validate_batch_frame_range(range_);
    Gate gate(output_);
    // An exclusive check must wait for every reservation, not just its interval.
    require_available(output_, range_);
    if (info_.value("state", std::string{}) == "checking" && !list(output_).empty())
    {
        throw std::invalid_argument("Wait until all shared workers finish before consistency analysis.");
    }
    status_ = workers_path(output_) / (id_ + ".json");
    range_fd_ = open_lock(workers_path(output_) / "ranges.lock");
    try
    {
        if (!lock_bytes(range_fd_, range_.first, range_.count(), false))
        {
            throw std::invalid_argument("Selected frame range is already leased by another worker.");
        }
        if (initialize)
        {
            initialize();
        }
        info_["id"] = id_;
        info_["pid"] = getpid();
        info_["first_frame"] = range_.first;
        info_["last_frame"] = range_.last;
        if (!info_.contains("state"))
        {
            info_["state"] = "running";
        }
        info_["progress"] = 0;
        publish();
        heartbeat_ = std::jthread([this](std::stop_token stop)
        {
            std::unique_lock wait(sleep_mutex_);
            while (!stop.stop_requested())
            {
                if (wake_.wait_for(wait, std::chrono::seconds(5), [&] { return stop.stop_requested(); }))
                {
                    break;
                }
                try
                {
                    std::lock_guard guard(state_mutex_);
                    ensure_active();
                    publish();
                }
                catch (...)
                {
                    heartbeat_failed_.store(true);
                    break;
                }
            }
        });
    }
    catch (...)
    {
        std::error_code ec;
        fs::remove(status_, ec);
        close(range_fd_);
        range_fd_ = -1;
        throw;
    }
}

void Claim::publish()
{
    info_["heartbeat_ms"] = now_ms();
    atomic_json(status_, info_);
}

void Claim::ensure_active() const
{
    if (heartbeat_failed_.load() || !fs::is_regular_file(status_))
    {
        throw std::runtime_error("Shared worker lease or heartbeat lost; stop generation.");
    }
}

void Claim::update(const Json& fields)
{
    std::lock_guard guard(state_mutex_);
    ensure_active();
    info_.update(fields);
    publish();
}

void Claim::stop_heartbeat()
{
    heartbeat_.request_stop();
    wake_.notify_all();
    if (heartbeat_.joinable())
    {
        heartbeat_.join();
    }
}

void Claim::release_locked()
{
    // Control gate held. Do not leave a visible free range until writes stop.
    fs::remove(status_);
    close(range_fd_);
    range_fd_ = -1;
    released_ = true;
}

bool Claim::begin_final_check()
{
    ensure_active();
    Gate gate(output_);
    for (const auto& other : list(output_))
    {
        if (other.at("id") != id_)
        {
            stop_heartbeat();
            release_locked();
            return false;
        }
    }
    update({{"state", "checking"}});
    return true;
}

void Claim::finish()
{
    if (released_)
    {
        return;
    }
    stop_heartbeat();
    Gate gate(output_);
    release_locked();
}

Claim::~Claim()
{
    try
    {
        finish();
    }
    catch (...)
    {
        // On I/O failure preserve the status as a stale reservation, rather
        // than pretending the range is available.
        if (range_fd_ >= 0)
        {
            close(range_fd_);
        }
    }
}

fs::path metadata_path(const fs::path& output)
{
    for (const auto* name : {".adaptive", ".propagation", ".segmentation"})
    {
        const auto path = output / name;
        PropagationOutputPolicy::require_directory_or_missing(path);
        PropagationOutputPolicy::require_regular_or_missing(path / "report.csv");
        if (fs::is_regular_file(path / "report.csv"))
        {
            return path / "report.json";
        }
    }
    return {};
}

bool managed(const fs::path& output)
{
    return !metadata_path(output).empty() || fs::is_directory(workers_path(output));
}
}
