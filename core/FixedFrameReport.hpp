#pragma once

#include "PropagationReport.hpp"
#include <array>
#include <filesystem>

namespace FixedFrameReport
{
namespace fs = std::filesystem;
using PropagationReport::Json;
using PropagationReport::Rows;
inline constexpr std::size_t record_bytes = 2048;

class Store
{
public:
    // The caller initializes under the project registration gate. Existing
    // CSVs are validated and never truncated. Legacy rows are imported once.
    static void initialize(const fs::path& path, std::size_t frames, const Rows& legacy = {});
    Store(const fs::path& path, std::size_t frames, bool writable);
    ~Store();
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;
    void put(std::size_t frame, const Json& row);
    void clear(std::size_t frame);
    Rows read(std::size_t* invalid = nullptr) const;
private:
    int fd_ = -1;
    std::size_t frames_;
    bool writable_;
};

std::string signature(const fs::path& file);
Json project_view(const fs::path& metadata);
}
