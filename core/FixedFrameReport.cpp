#include "FixedFrameReport.hpp"
#include "SharedGeneration.hpp"
#include "PropagationOutputPolicy.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <fcntl.h>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string_view>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>

namespace FixedFrameReport
{
namespace
{
struct Column
{
    const char* name;
    bool text;
};
// Actual CSV columns, not JSON embedded in a CSV field. All textual values
// are short engine identifiers. Empty cells represent unavailable metrics.
constexpr Column columns[] = {
    {"frame", false}, {"name", true}, {"scene", false}, {"anchor_frame", false},
    {"method", true}, {"coverage", false}, {"anchor_coverage", false},
    {"history_coverage", false}, {"background_lock", false}, {"camera_dx", false},
    {"camera_dy", false}, {"ebsynth_applied", false}, {"synthesis_fraction", false},
    {"status", true}, {"motion_mode", true}, {"analysis_edge", false},
    {"new_anchor_sampling_steps", false}, {"raft_pair_calls", false},
    {"ebsynth_seconds", false}, {"anchor_age", false}, {"age_before", false},
    {"trigger", true}, {"local_risk", false}, {"risk_fraction", false},
    {"local_motion", false}, {"pre_refresh_anchor_coverage", false},
    {"retained_background", false}, {"budget_limited", false}, {"anchor_deferred", false},
    {"foreground_fraction", false}, {"protected_fraction", false}, {"layer_conflict", false},
    {"mask_preview", false}, {"segmentation_calls", false}, {"segmentation_seconds", false},
    {"generation_seconds", false}, {"worker_id", true}
};

std::uint64_t hash(std::string_view value, std::uint64_t initial = 14695981039346656037ull)
{
    for (const unsigned char ch : value)
    {
        initial = (initial ^ ch) * 1099511628211ull;
    }
    return initial;
}

std::string hex(std::uint64_t value)
{
    std::ostringstream out;
    out << std::hex << std::setfill('0') << std::setw(16) << value;
    return out.str();
}

std::string pad(std::string line)
{
    if (line.size() >= record_bytes)
    {
        throw std::runtime_error("Frame report record exceeds fixed width");
    }
    line.resize(record_bytes - 1, ' ');
    line.push_back('\n');
    return line;
}

std::string header()
{
    std::string line;
    for (const auto& col : columns)
    {
        line += std::string(col.name) + ',';
    }
    return pad(line + "checksum,padding");
}

std::string encode(std::size_t frame, const Json& row)
{
    std::string line;
    for (const auto& col : columns)
    {
        if (std::string_view(col.name) == "frame")
        {
            line += std::to_string(frame);
        }
        else if (const auto it = row.find(col.name); it != row.end() && !it->is_null())
        {
            if (col.text)
            {
                const auto value = it->get<std::string>();
                if (value.find_first_of(",\r\n\"") != std::string::npos)
                {
                    throw std::runtime_error("Invalid CSV text column");
                }
                line += value;
            }
            else
            {
                if (!it->is_number() && !it->is_boolean())
                {
                    throw std::runtime_error("Invalid CSV numeric column");
                }
                line += it->dump();
            }
        }
        line.push_back(',');
    }
    return pad(line + hex(hash(line)) + ',');
}

Json decode(std::string_view line, std::size_t frame)
{
    if (line.size() != record_bytes || line.back() != '\n')
    {
        throw std::runtime_error("Incomplete CSV record");
    }
    Json row = Json::object();
    std::size_t pos = 0;
    for (const auto& col : columns)
    {
        const auto end = line.find(',', pos);
        if (end == std::string_view::npos)
        {
            throw std::runtime_error("Invalid CSV record");
        }
        const auto value = line.substr(pos, end - pos);
        if (!value.empty())
        {
            if (col.text)
            {
                row[col.name] = std::string(value);
            }
            else
            {
                row[col.name] = Json::parse(value);
                if (!row[col.name].is_number() && !row[col.name].is_boolean())
                {
                    throw std::runtime_error("Invalid CSV value");
                }
            }
        }
        pos = end + 1;
    }
    if (pos + 17 > line.size() || line.substr(pos, 16) != hex(hash(line.substr(0, pos))) ||
        line[pos + 16] != ',' || row.at("frame").get<std::size_t>() != frame)
    {
        throw std::runtime_error("CSV checksum or index mismatch");
    }
    return row;
}

void io_write(int fd, std::string_view bytes, off_t offset)
{
    while (!bytes.empty())
    {
        const auto n = pwrite(fd, bytes.data(), bytes.size(), offset);
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n <= 0)
        {
            throw std::system_error(n < 0 ? errno : EIO, std::generic_category(), "Write report CSV");
        }
        bytes.remove_prefix(static_cast<std::size_t>(n));
        offset += n;
    }
}

void io_read(int fd, char* data, std::size_t size, off_t offset)
{
    while (size)
    {
        const auto n = pread(fd, data, size, offset);
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n <= 0)
        {
            throw std::system_error(n < 0 ? errno : EIO, std::generic_category(), "Read report CSV");
        }
        data += n;
        size -= static_cast<std::size_t>(n);
        offset += n;
    }
}

void sync(int fd)
{
    if (fdatasync(fd) != 0)
    {
        throw std::system_error(errno, std::generic_category(), "Flush report CSV");
    }
}
}

std::string signature(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    if (!in)
    {
        throw std::runtime_error("Cannot read source scene manifest");
    }
    std::uint64_t digest = 14695981039346656037ull;
    std::array<char, 16384> bytes{};
    while (in.read(bytes.data(), bytes.size()) || in.gcount())
    {
        digest = hash(std::string_view(bytes.data(), static_cast<std::size_t>(in.gcount())), digest);
    }
    if (in.bad())
    {
        throw std::runtime_error("Cannot read source scene manifest");
    }
    return hex(digest);
}

void Store::initialize(const fs::path& path, std::size_t frames, const Rows& legacy)
{
    if (frames == 0 || frames > 100000000)
    {
        throw std::invalid_argument("Invalid source frame count for CSV report");
    }
    PropagationOutputPolicy::require_regular_or_missing(path);
    if (fs::is_regular_file(path))
    {
        Store existing(path, frames, false);
        return;
    }
    std::string temp = (path.parent_path() / ".report.XXXXXX").string();
    int fd = mkstemp(temp.data());
    if (fd < 0)
    {
        throw std::system_error(errno, std::generic_category(), "Initialize report CSV");
    }
    try
    {
        // Shared mount permissions must allow every worker to edit this file.
        if (fchmod(fd, 0660) != 0)
        {
            throw std::system_error(errno, std::generic_category(), "Set report permissions");
        }
        io_write(fd, header(), 0);
        std::string block;
        block.reserve(128 * record_bytes);
        off_t offset = record_bytes;
        for (std::size_t i = 0; i < frames; ++i)
        {
            const auto it = legacy.find(i);
            block += encode(i, it == legacy.end() ? Json::object() : it->second);
            if (block.size() == 128 * record_bytes || i + 1 == frames)
            {
                io_write(fd, block, offset);
                offset += static_cast<off_t>(block.size());
                block.clear();
            }
        }
        sync(fd);
        close(fd);
        fd = -1;
        fs::rename(temp, path);
    }
    catch (...)
    {
        if (fd >= 0)
        {
            close(fd);
        }
        std::error_code ec;
        fs::remove(temp, ec);
        throw;
    }
}

Store::Store(const fs::path& path, std::size_t frames, bool writable)
    : frames_(frames), writable_(writable)
{
    PropagationOutputPolicy::require_regular_or_missing(path);
    fd_ = open(path.c_str(), (writable ? O_RDWR : O_RDONLY) | O_CLOEXEC | O_NOFOLLOW);
    if (fd_ < 0)
    {
        throw std::system_error(errno, std::generic_category(), "Open report CSV");
    }
    try
    {
        struct stat st{};
        std::array<char, record_bytes> line{};
        if (fstat(fd_, &st) != 0 || st.st_size != static_cast<off_t>((frames + 1) * record_bytes))
        {
            throw std::runtime_error("Report CSV size differs from source inventory");
        }
        io_read(fd_, line.data(), line.size(), 0);
        if (std::string_view(line.data(), line.size()) != header())
        {
            throw std::runtime_error("Unsupported report CSV schema");
        }
    }
    catch (...)
    {
        close(fd_);
        throw;
    }
}

Store::~Store() { close(fd_); }

void Store::put(std::size_t frame, const Json& row)
{
    if (!writable_ || frame >= frames_)
    {
        throw std::invalid_argument("CSV record outside source inventory");
    }
    io_write(fd_, encode(frame, row), static_cast<off_t>((frame + 1) * record_bytes));
    sync(fd_);
}

void Store::clear(std::size_t frame)
{
    put(frame, Json::object());
}

Rows Store::read(std::size_t* invalid) const
{
    Rows result;
    if (invalid)
    {
        *invalid = 0;
    }
    // Read blocks for the UI, not a network round trip for each individual row.
    constexpr std::size_t batch = 128;
    std::string block(batch * record_bytes, '\0');
    for (std::size_t first = 0; first < frames_; first += batch)
    {
        const auto count = std::min(batch, frames_ - first);
        io_read(fd_, block.data(), count * record_bytes, static_cast<off_t>((first + 1) * record_bytes));
        for (std::size_t i = 0; i < count; ++i)
        {
            try
            {
                auto row = decode(std::string_view(block.data() + i * record_bytes, record_bytes), first + i);
                if (row.contains("method"))
                {
                    result.emplace(first + i, std::move(row));
                }
            }
            catch (...)
            {
                // A torn/crashed write is never advertised as a valid frame.
                if (invalid)
                {
                    ++*invalid;
                }
            }
        }
    }
    return result;
}

Json project_view(const fs::path& metadata)
{
    auto work = SharedGeneration::read_json(metadata);
    const auto total = work.at("source_frames").get<std::size_t>();
    Store store(metadata.parent_path() / "report.csv", total, false);
    std::size_t invalid = 0;
    auto rows = store.read(&invalid);
    auto report = PropagationReport::snapshot(work, rows);
    report["project_report_version"] = 3;
    report["invalid_report_rows"] = invalid;
    const auto workers = SharedGeneration::list(metadata.parent_path().parent_path());
    report["workers"] = workers;
    if (!workers.empty() || invalid)
    {
        report["complete"] = false;
        report.erase("consistency");
    }
    if (!workers.empty())
    {
        const auto checking = std::any_of(workers.begin(), workers.end(), [](const Json& worker)
        {
            return worker.value("state", std::string{}) == "checking";
        });
        report["phase"] = checking ? "checking" : "propagating";
    }
    else if (!report.value("complete", false))
    {
        report["phase"] = "awaiting_consistency";
    }
    return report;
}
}
