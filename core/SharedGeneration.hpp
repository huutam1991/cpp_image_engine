#pragma once

#include "BatchFrameRange.hpp"
#include "PropagationOutputPolicy.hpp"
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <mutex>
#include <thread>

namespace SharedGeneration
{
using Json = nlohmann::json;
namespace fs = std::filesystem;
inline constexpr std::int64_t offline_ms = 45000;

std::int64_t now_ms();
std::string machine_name();
Json hardware();
fs::path workers_path(const fs::path& output);
Json read_json(const fs::path& path);
void atomic_json(const fs::path& path, const Json& value);

// Read-only discovery (including an uncreated output). Offline reservations
// are still reserved until an explicit release succeeds.
Json list(const fs::path& output);
bool conflict(const Json& worker, const BatchFrameRange& range);
void require_available(const fs::path& output, const BatchFrameRange& range);
void release_offline(const fs::path& output, const std::string& id);

// One file-backed lease per executing worker. Registration and final-check
// election use a short server-side filesystem lock. A separate byte-range
// lease protects the assigned frame interval until the process exits.
class Claim
{
public:
    Claim(const fs::path& output, BatchFrameRange range, Json info,
          const std::function<void()>& initialize = {});
    ~Claim();
    Claim(const Claim&) = delete;
    Claim& operator=(const Claim&) = delete;

    const std::string& id() const { return id_; }
    void ensure_active() const;
    void update(const Json& fields);
    // Exactly one last successful generator may recheck the entire output.
    // If others remain, release our reservation without rechecking.
    bool begin_final_check();
    void finish();

private:
    void publish();
    void stop_heartbeat();
    void release_locked();
    fs::path output_, status_;
    std::string id_;
    BatchFrameRange range_;
    int range_fd_ = -1;
    Json info_;
    mutable std::mutex state_mutex_;
    std::mutex sleep_mutex_;
    std::condition_variable wake_;
    std::jthread heartbeat_;
    std::atomic<bool> heartbeat_failed_{false};
    bool released_ = false;
};

// True for a project using the shared generation protocol.
bool managed(const fs::path& output);
fs::path metadata_path(const fs::path& output);
}
