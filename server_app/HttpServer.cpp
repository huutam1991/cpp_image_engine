#include "HttpServer.hpp"
#include "PipelineManager.hpp"
#include "VideoFrameExtractor.hpp"
#include "VideoStream.hpp"
#include "SceneDetector.hpp"
#include "TemporalConsistencyEngine.hpp"
#include "FrameCorrectionEngine.hpp"
#include "AdaptiveImageGenerator.hpp"
#include "PropagationReport.hpp"
#include "SharedGeneration.hpp"
#include "FixedFrameReport.hpp"
#include "AdaptiveKeyframeEngine.hpp"
#include "AdaptiveKeyframeDefaults.hpp"
#include "ForegroundBackgroundEngine.hpp"
#include "CharacterGeometryEngine.hpp"
#include "LocalRegionCorrectionEngine.hpp"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <csignal>
#include <exception>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <utility>

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace
{
volatile std::sig_atomic_t stop_requested = 0;

void on_signal(int)
{
    stop_requested = 1;
}

class SignalGuard
{
    struct sigaction old_int_{};
    struct sigaction old_term_{};

public:
    SignalGuard()
    {
        stop_requested = 0;

        struct sigaction action{};
        action.sa_handler = on_signal;
        sigemptyset(&action.sa_mask);

        if (sigaction(SIGINT, &action, &old_int_) != 0)
        {
            throw std::runtime_error("Cannot install SIGINT handler.");
        }

        if (sigaction(SIGTERM, &action, &old_term_) != 0)
        {
            sigaction(SIGINT, &old_int_, nullptr);
            throw std::runtime_error("Cannot install SIGTERM handler.");
        }
    }

    ~SignalGuard()
    {
        sigaction(SIGINT, &old_int_, nullptr);
        sigaction(SIGTERM, &old_term_, nullptr);
    }
};

void send_json(httplib::Response& res, const Json& value, int status = 200)
{
    res.status = status;
    res.set_header("Cache-Control", "no-store");
    res.set_content(value.dump(-1, ' ', false, Json::error_handler_t::replace),
                    "application/json");
}

void send_error(httplib::Response& res, int status, const std::string& message)
{
    send_json(res, Json{{"error", message}}, status);
}

Json job_json(const JobSnapshot& job, bool include_log)
{
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto deadline = job.state == "running" ? job.cooldown_deadline_ms : 0;
    const auto remaining_ms = std::max<std::int64_t>(0, deadline - now_ms);
    Json result{
        {"id", job.id},
        {"stage", job.stage},
        {"project", job.project},
        {"video", job.video},
        {"baseline", job.baseline},
        {"output", job.output},
        {"state", job.state},
        {"progress_current", job.progress_current},
        {"progress_total", job.progress_total},
        {"cooldown_remaining_seconds", (remaining_ms + 999) / 1000},
        {"cooldown_remaining_ms", remaining_ms},
        {"cooldown_deadline_ms", deadline},
        {"cooldown_duration_seconds", job.cooldown_duration_seconds},
        {"exit_code", nullptr}
    };

    if (job.exit_code)
    {
        result["exit_code"] = *job.exit_code;
    }

    if (include_log)
    {
        result["log"] = job.log;
    }

    return result;
}

std::uint64_t parse_number(std::string_view text)
{
    std::uint64_t value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);

    if (result.ec != std::errc{} || result.ptr != text.data() + text.size())
    {
        throw std::invalid_argument("Invalid non-negative number.");
    }

    return value;
}

std::uint64_t read_number(const Json& body, const char* key,
                          std::uint64_t fallback, std::uint64_t maximum)
{
    if (!body.contains(key))
    {
        return fallback;
    }

    const auto& value = body.at(key);

    if (!value.is_number_integer())
    {
        throw std::invalid_argument(std::string("Expected integer: ") + key);
    }

    const auto number = parse_number(value.dump());

    if (number > maximum)
    {
        throw std::invalid_argument(std::string("Out of range: ") + key);
    }

    return number;
}

JobRequest parse_job(const std::string& text)
{
    const auto body = Json::parse(text);

    if (!body.is_object())
    {
        throw std::invalid_argument("Expected a JSON object.");
    }

    JobRequest job;
    job.stage = body.at("stage").get<std::string>();
    const bool adaptive_only = job.stage == "adaptive";
    job.url = body.value("url", std::string{});
    job.video = body.value("video", std::string{});
    job.project = body.value("project", std::string{});
    job.output = body.value("output", std::string{});
    job.prompt = body.value("prompt", std::string{});
    if (body.contains("fps") && !body.at("fps").is_number())
    {
        throw std::invalid_argument("Expected numeric FPS (0 = source).");
    }
    job.fps = body.value("fps", 0.0);
    if (body.contains("ranges"))
    {
        const auto& ranges = body.at("ranges");
        if (job.stage != "extract" || !ranges.is_array() || ranges.size() > MAX_VIDEO_RANGES)
        {
            throw std::invalid_argument("Expected up to 128 extraction intervals.");
        }
        for (const auto& range : ranges)
        {
            if (!range.is_object() || !range.contains("start_ms") || !range.contains("end_ms"))
            {
                throw std::invalid_argument("Each interval requires start_ms and end_ms.");
            }
            job.video_ranges.push_back({read_number(range, "start_ms", 0, MAX_VIDEO_TIME_MS),
                read_number(range, "end_ms", 0, MAX_VIDEO_TIME_MS)});
        }
        job.video_ranges = normalize_video_ranges(std::move(job.video_ranges));
    }
    job.threshold = body.value("threshold", 0.20);
    job.max_frames = static_cast<std::size_t>(read_number(body, "max_frames", 24, 1000000));
    if (body.contains("first_frame") || body.contains("last_frame"))
    {
        if (!body.contains("first_frame") || !body.contains("last_frame"))
        {
            throw std::invalid_argument("Both first_frame and last_frame are required.");
        }
        job.batch_range = BatchFrameRange{
            static_cast<std::size_t>(read_number(body, "first_frame", 0, 99999999)),
            static_cast<std::size_t>(read_number(body, "last_frame", 0, 99999999))};
        validate_batch_frame_range(*job.batch_range);
    }
    job.cooldown = {static_cast<std::size_t>(read_number(body, "cooldown_every_frames", 0,
        GenerationWorkSettings::MAX_COOLDOWN_FRAMES)), static_cast<std::size_t>(read_number(body,
        "cooldown_seconds", 0, GenerationWorkSettings::MAX_COOLDOWN_SECONDS))};
    job.cooldown.validate();
    job.long_edge = static_cast<int>(read_number(body, "long_edge", 1024, 2048));
    job.sampling_steps = SamplingSettings::validate(static_cast<int>(read_number(body,
        "sampling_steps", SamplingSettings::DEFAULT_STEPS, SamplingSettings::MAX_STEPS)));

    job.max_pairs = static_cast<std::size_t>(read_number(body, "max_pairs", 24, 50000));
    job.analysis_edge = static_cast<int>(read_number(body, "analysis_edge", adaptive_only ? AdaptiveKeyframeDefaults::ANALYSIS_EDGE : 640, 1280));
    job.min_score = body.value("min_score", 80.0);
    job.propagation_coverage = body.value("propagation_coverage", 0.93);
    job.motion_mode = body.value("motion_mode", std::string("farneback"));
    job.min_anchor_gap = static_cast<std::size_t>(read_number(body, "min_anchor_gap", adaptive_only ? AdaptiveKeyframeDefaults::MIN_GAP : 3, 240));
    job.max_anchor_gap = static_cast<std::size_t>(read_number(body, "max_anchor_gap", adaptive_only ? AdaptiveKeyframeDefaults::MAX_GAP : 8, 240));
    job.local_risk_threshold = body.value("local_risk_threshold", 0.12);
    job.motion_threshold_px = body.value("motion_threshold_px", 6.0);
    job.preserve_background = body.value("preserve_background", true);
    job.foreground_threshold = body.value("foreground_threshold", 0.35);
    job.foreground_guard = static_cast<int>(read_number(body, "foreground_guard", 8, 32));
    job.reuse_refresh = body.value("reuse_refresh", true);
    job.save_diagnostics = body.value("save_diagnostics", true);
    job.geometry.confidence = body.value("geometry_confidence", 0.65);
    job.geometry.min_change = body.value("geometry_min_change", 0.04);
    job.geometry.max_scale_change = body.value("geometry_max_scale_change", 0.15);
    job.geometry.window = static_cast<int>(read_number(body, "geometry_window", 4, 12));
    job.geometry.silhouette = body.value("geometry_silhouette", true);
    job.baseline = body.value("baseline", std::string{});
    job.selected_frame = body.value("selected_frame", std::string{"all"});
    job.max_repairs = static_cast<std::size_t>(read_number(body, "max_repairs", 24, 50000));
    if (adaptive_only && (!body.contains("max_flux_calls") || body.at("max_flux_calls") == "unlimited"))
    {
        job.max_flux_calls = AdaptiveKeyframeDefaults::UNLIMITED_FLUX_CALLS;
    }
    else
    {
        job.max_flux_calls = static_cast<std::size_t>(read_number(body, "max_flux_calls", 0,
            adaptive_only ? AdaptiveKeyframeDefaults::MAX_EXPLICIT_FLUX_CALLS : 50));
    }

    job.donor = body.value("donor", std::string{});
    job.region_threshold = body.value("region_threshold", 0.10);
    if (body.contains("regions"))
    {
        const auto& regions = body.at("regions");
        if (!regions.is_array() || regions.size() > 128)
        {
            throw std::invalid_argument("Expected up to 128 rectangles.");
        }
        for (const auto& region : regions)
        {
            job.regions.push_back({region.at("frame").get<std::string>(),
                static_cast<int>(read_number(region, "x", 32769, 32768)),
                static_cast<int>(read_number(region, "y", 32769, 32768)),
                static_cast<int>(read_number(region, "width", 0, 32768)),
                static_cast<int>(read_number(region, "height", 0, 32768))});
        }
    }
    return job;
}

std::vector<std::string> directory_names(const fs::path& dir, bool directories)
{
    std::vector<std::string> names;

    for (const auto& entry : fs::directory_iterator(dir))
    {
        const std::string name = entry.path().filename().string();

        if (!PipelineManager::valid_name(name) || entry.is_symlink())
        {
            continue;
        }

        if (directories ? entry.is_directory() : entry.is_regular_file())
        {
            if (!directories)
            {
                const auto ext = entry.path().extension().string();

                if (ext != ".mp4" && ext != ".webm" && ext != ".mkv" &&
                    ext != ".mov" && ext != ".avi")
                {
                    continue;
                }
            }

            names.push_back(name);
        }
    }

    std::sort(names.begin(), names.end());
    return names;
}

bool frame_name(const std::string& name)
{
    return name.size() == 18 && name.starts_with("frame_") && name.ends_with(".png") &&
        std::all_of(name.begin() + 6, name.begin() + 14, [](char ch)
        {
            return ch >= '0' && ch <= '9';
        });
}

std::string frame_category(const std::string& kind)
{
    if (kind == "input")
    {
        return "input_image";
    }

    if (kind == "output")
    {
        return "output_image";
    }

    throw std::invalid_argument("Unknown frame category.");
}

std::vector<std::string> frame_names(const fs::path& dir)
{
    if (!fs::is_directory(dir))
    {
        throw std::invalid_argument("Frame directory not found.");
    }

    std::vector<std::string> frames;

    for (const auto& entry : fs::directory_iterator(dir))
    {
        const std::string name = entry.path().filename().string();

        if (!entry.is_symlink() && entry.is_regular_file() && frame_name(name))
        {
            frames.push_back(name);
        }
    }

    std::sort(frames.begin(), frames.end());
    return frames;
}

std::string read_file(const fs::path& path, std::uintmax_t max_bytes)
{
    if (!fs::is_regular_file(path) || fs::is_symlink(fs::symlink_status(path)) ||
        fs::file_size(path) > max_bytes)
    {
        throw std::invalid_argument("File missing or exceeds preview size limit.");
    }

    std::ifstream in(path, std::ios::binary);

    if (!in)
    {
        throw std::runtime_error("Cannot open file.");
    }

    std::string contents((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());

    if (in.bad() || contents.size() > max_bytes)
    {
        throw std::runtime_error("Cannot read file.");
    }

    return contents;
}
}

int HttpServer::run(int port, const fs::path& executable,
                    const fs::path& data_root, const fs::path& client_dir)
{
    if (port < 1 || port > 65535)
    {
        throw std::invalid_argument("Port must be 1..65535.");
    }

    SignalGuard signals;
    PipelineManager pipeline(executable, data_root);
    httplib::Server server;

    server.set_payload_max_length(64 * 1024);

    const std::string localhost = "localhost:" + std::to_string(port);
    const std::string loopback = "127.0.0.1:" + std::to_string(port);

    // Protect this loopback-only local control API from cross-origin web pages.
    // Remote access, authentication and TLS are deliberately not enabled.
    server.set_pre_routing_handler([&](const httplib::Request& req, httplib::Response& res)
    {
        const auto host = req.get_header_value("Host");
        const auto origin = req.get_header_value("Origin");

        if (host != localhost && host != loopback &&
            !(port == 80 && (host == "localhost" || host == "127.0.0.1")))
        {
            send_error(res, 403, "Only the local dashboard is allowed.");
            return httplib::Server::HandlerResponse::Handled;
        }

        if (!origin.empty() && origin != "http://" + host)
        {
            send_error(res, 403, "Cross-origin requests are not allowed.");
            return httplib::Server::HandlerResponse::Handled;
        }

        if (req.method == "POST" &&
            (!req.get_header_value("Content-Type").starts_with("application/json") ||
             req.get_header_value("X-Image-Engine") != "1"))
        {
            send_error(res, 415, "Expected JSON and X-Image-Engine: 1.");
            return httplib::Server::HandlerResponse::Handled;
        }

        return httplib::Server::HandlerResponse::Unhandled;
    });

    server.set_exception_handler([](const httplib::Request&, httplib::Response& res,
                                    std::exception_ptr error)
    {
        try
        {
            std::rethrow_exception(error);
        }
        catch (const Json::exception& e)
        {
            send_error(res, 400, e.what());
        }
        catch (const std::invalid_argument& e)
        {
            send_error(res, 400, e.what());
        }
        catch (const std::exception& e)
        {
            send_error(res, 500, e.what());
        }
        catch (...)
        {
            send_error(res, 500, "Unexpected server error.");
        }
    });

    const fs::path dist = fs::absolute(client_dir);
    const fs::path index = dist / "index.html";
    const bool frontend_ready = fs::is_regular_file(index) &&
                                server.set_mount_point("/", dist.string());

    if (!frontend_ready)
    {
        std::cout << "Vue dist is not built yet. REST API remains available.\n";
    }

    server.Get("/api/health", [&](const httplib::Request&, httplib::Response& res)
    {
        send_json(res, Json{{"status", "ok"}, {"frontend_ready", frontend_ready},
                            {"data_root", pipeline.data_root().string()}});
    });

    server.Get("/api/workspace", [&](const httplib::Request&, httplib::Response& res)
    {
        const auto& root = pipeline.data_root();

        send_json(res, Json{
            {"videos", directory_names(root / "input_video", false)},
            {"input_projects", directory_names(root / "input_image", true)},
            {"output_projects", directory_names(root / "output_image", true)}
        });
    });

    server.Get(R"(/api/video-info/([A-Za-z0-9_.-]+))",
        [&](const httplib::Request& req, httplib::Response& res)
        {
            const auto path = pipeline.workspace_path("input_video", req.matches[1].str());
            if (!fs::is_regular_file(path))
            {
                send_error(res, 404, "Video not found.");
                return;
            }
            const auto rate = VideoFrameExtractor::probe(path);
            send_json(res, Json{{"fps", rate ? Json(rate->fps) : Json(nullptr)},
                {"rate", rate ? Json(rate->rate) : Json(nullptr)},
                {"kind", rate ? Json(rate->kind) : Json(nullptr)}});
        });

    // Serve only local input video files. The fixed-length provider allows
    // cpp-httplib to answer byte Range requests without buffering entire videos.
    server.Get(R"(/api/video/([A-Za-z0-9_.-]+))",
        [&](const httplib::Request& req, httplib::Response& res)
        {
            const auto path = pipeline.workspace_path("input_video", req.matches[1].str());
            const auto status = stream_video_file(path, res);
            if (status != 200)
            {
                send_error(res, status, "Video not available.");
            }
        });

    server.Get(R"(/api/frame-rate/([A-Za-z0-9_.-]+))",
        [&](const httplib::Request& req, httplib::Response& res)
        {
            const auto dir = pipeline.workspace_path("input_image", req.matches[1].str());
            const auto rate = VideoFrameExtractor::extracted_rate(dir);
            send_json(res, Json{{"fps", rate ? Json(rate->fps) : Json(nullptr)},
                {"rate", rate ? Json(rate->rate) : Json(nullptr)},
                {"kind", rate ? Json(rate->kind) : Json(nullptr)}});
        });

    server.Get("/api/jobs", [&](const httplib::Request&, httplib::Response& res)
    {
        Json jobs = Json::array();

        for (const auto& job : pipeline.list())
        {
            jobs.push_back(job_json(job, false));
        }

        send_json(res, jobs);
    });

    server.Get(R"(/api/jobs/([0-9]+))", [&](const httplib::Request& req, httplib::Response& res)
    {
        const auto job = pipeline.get(parse_number(req.matches[1].str()));

        if (!job)
        {
            send_error(res, 404, "Job not found.");
            return;
        }

        send_json(res, job_json(*job, true));
    });

    server.Post("/api/jobs", [&](const httplib::Request& req, httplib::Response& res)
    {
        const auto request = parse_job(req.body);
        if (request.stage == "propagate" || request.stage == "adaptive" || request.stage == "segmentation")
        {
            const auto output = pipeline.workspace_path("output_image", request.output);
            if (request.batch_range)
            {
                SharedGeneration::require_available(output, *request.batch_range);
            }
        }
        if (request.stage == "correction" || request.stage == "geometry" ||
            request.stage == "local_scan" || request.stage == "local_repair")
        {
            if (!request.baseline.empty() && !SharedGeneration::list(
                    pipeline.workspace_path("output_image", request.baseline)).empty())
            {
                throw std::invalid_argument("Wait until all workers finish on the baseline project.");
            }
        }
        const auto id = pipeline.submit(request);
        send_json(res, Json{{"id", id}, {"state", "queued"}}, 202);
    });

    server.Post(R"(/api/jobs/([0-9]+)/cancel)", [&](const httplib::Request& req, httplib::Response& res)
    {
        const auto id = parse_number(req.matches[1].str());

        if (!pipeline.cancel(id))
        {
            send_error(res, 409, "Job does not exist or has already finished.");
            return;
        }

        const auto job = pipeline.get(id);

        if (!job)
        {
            send_json(res, Json{{"id", id}, {"state", "cancelled"}});
            return;
        }

        send_json(res, job_json(*job, false));
    });

    server.Get(R"(/api/scenes/([A-Za-z0-9_.-]+))",
        [&](const httplib::Request& req, httplib::Response& res)
        {
            const auto dir = pipeline.workspace_path("input_image", req.matches[1].str());
            const auto manifest = dir / "scenes.csv";

            if (!fs::is_regular_file(manifest) || fs::is_symlink(fs::symlink_status(manifest)))
            {
                send_error(res, 404, "Scene manifest not found. Run scene detection first.");
                return;
            }

            const auto frames = SceneDetector::list_frames(dir);
            const auto scenes = SceneDetector::read_manifest(manifest, frames.size());
            Json result = Json::array();

            for (std::size_t i = 0; i < scenes.size(); ++i)
            {
                const auto& scene = scenes[i];

                result.push_back(Json{{"scene_id", i}, {"start_frame", scene.first_frame},
                    {"end_frame", scene.last_frame},
                    {"frame_count", scene.last_frame - scene.first_frame + 1},
                    {"cut_score", scene.cut_score}});
            }

            send_json(res, result);
        });

    server.Get(R"(/api/frames/(input|output)/([A-Za-z0-9_.-]+))",
        [&](const httplib::Request& req, httplib::Response& res)
        {
            const std::string kind = req.matches[1].str();
            const std::string project = req.matches[2].str();
            const auto dir = pipeline.workspace_path(frame_category(kind), project);
            const auto names = frame_names(dir);

            const auto offset = req.has_param("offset") ? parse_number(req.get_param_value("offset")) : 0;
            const auto limit = req.has_param("limit") ? parse_number(req.get_param_value("limit")) : 48;

            const auto first = std::min<std::uint64_t>(offset, names.size());
            const auto end = std::min<std::uint64_t>(names.size(), first + std::min<std::uint64_t>(limit, 200));

            Json items = Json::array();

            for (auto i = first; i < end; ++i)
            {
                items.push_back(Json{{"name", names[i]},
                    {"url", "/api/frame/" + kind + "/" + project + "/" + names[i]}});
            }

            send_json(res, Json{{"total", names.size()}, {"items", items}});
        });

    server.Get(R"(/api/frame/(input|output)/([A-Za-z0-9_.-]+)/(frame_[0-9]{8}\.png))",
        [&](const httplib::Request& req, httplib::Response& res)
        {
            const auto dir = pipeline.workspace_path(frame_category(req.matches[1].str()),
                                                     req.matches[2].str());

            const auto path = dir / req.matches[3].str();

            if (!fs::is_regular_file(path) || fs::is_symlink(fs::symlink_status(path)))
            {
                send_error(res, 404, "Frame not found.");
                return;
            }

            res.set_header("Cache-Control", "no-store");
            res.set_content(read_file(path, 32 * 1024 * 1024), "image/png");
        });

    server.Get(R"(/api/consistency/([A-Za-z0-9_.-]+)/([A-Za-z0-9_.-]+))",
        [&](const httplib::Request& req, httplib::Response& res)
        {
            const auto input = pipeline.workspace_path("input_image", req.matches[1].str());
            const auto output = pipeline.workspace_path("output_image", req.matches[2].str());
            const auto dir = TemporalConsistencyEngine::report_directory(input, output);
            const auto path = dir / "report.json";

            if (!fs::is_regular_file(path) || fs::is_symlink(fs::symlink_status(path)))
            {
                send_error(res, 404, "No consistency report yet. Run analysis first.");
                return;
            }

            const auto offset = req.has_param("offset") ? parse_number(req.get_param_value("offset")) : 0;
            const auto limit = req.has_param("limit") ? parse_number(req.get_param_value("limit")) : 50;
            const auto filter = req.has_param("filter") ? req.get_param_value("filter") : "all";

            if (limit == 0 || limit > 200 ||
                (filter != "all" && filter != "pass" && filter != "review" && filter != "uncertain"))
            {
                throw std::invalid_argument("Invalid report page or filter.");
            }

            auto report = Json::parse(read_file(path, 64 * 1024 * 1024));
            Json page = Json::array();
            std::uint64_t count = 0;

            for (const auto& row : report.at("rows"))
            {
                if (filter != "all" && row.at("status") != filter)
                {
                    continue;
                }

                if (count >= offset && page.size() < limit)
                {
                    page.push_back(row);
                }

                ++count;
            }

            report["filtered_total"] = count;
            report["rows"] = std::move(page);
            send_json(res, report);
        });

    server.Get(R"(/api/consistency/([A-Za-z0-9_.-]+)/([A-Za-z0-9_.-]+)/preview/([0-9]+-[0-9]+)/(frame_[0-9]{8}\.png))",
        [&](const httplib::Request& req, httplib::Response& res)
        {
            const auto input = pipeline.workspace_path("input_image", req.matches[1].str());
            const auto output = pipeline.workspace_path("output_image", req.matches[2].str());
            const auto run = TemporalConsistencyEngine::report_directory(input, output) / req.matches[3].str();
            const auto path = run / req.matches[4].str();

            if (fs::is_symlink(fs::symlink_status(run)) || !fs::is_regular_file(path) ||
                fs::is_symlink(fs::symlink_status(path)))
            {
                send_error(res, 404, "Diagnostic not found.");
                return;
            }

            res.set_header("Cache-Control", "no-store");
            res.set_content(read_file(path, 32 * 1024 * 1024), "image/png");
        });

    server.Get(R"(/api/segmentation/([A-Za-z0-9_.-]+)/mask/(frame_[0-9]{8}\.png))",
        [&](const httplib::Request& req, httplib::Response& res)
        {
            const auto output = pipeline.workspace_path("output_image", req.matches[1].str());
            const auto path = ForegroundBackgroundEngine::mask_path(output, req.matches[2].str());
            if (!fs::is_regular_file(path))
            {
                send_error(res, 404, "Segmentation mask not found.");
                return;
            }
            res.set_header("Cache-Control", "no-store");
            res.set_content(read_file(path, 32 * 1024 * 1024), "image/png");
        });

    server.Get(R"(/api/workers/([A-Za-z0-9_.-]+))", [&](const httplib::Request& req, httplib::Response& res)
    {
        const auto output = pipeline.workspace_path("output_image", req.matches[1].str());
        send_json(res, Json{{"local_machine", SharedGeneration::machine_name()},
            {"workers", SharedGeneration::list(output)}});
    });

    server.Post(R"(/api/workers/([A-Za-z0-9_.-]+)/([0-9a-f-]+)/release)", [&](const httplib::Request& req, httplib::Response& res)
    {
        const auto output = pipeline.workspace_path("output_image", req.matches[1].str());
        SharedGeneration::release_offline(output, req.matches[2].str());
        send_json(res, Json{{"released", true}});
    });

    server.Get(R"(/api/(propagation|adaptive|segmentation|geometry)/([A-Za-z0-9_.-]+))",
        [&](const httplib::Request& req, httplib::Response& res)
        {
            const auto output = pipeline.workspace_path("output_image", req.matches[2].str());
            const auto path = req.matches[1].str() == "geometry" ?
                CharacterGeometryEngine::report_path(output) : req.matches[1].str() == "segmentation" ?
                ForegroundBackgroundEngine::report_path(output) : req.matches[1].str() == "adaptive" ?
                AdaptiveKeyframeEngine::report_path(output) : AdaptiveImageGenerator::report_path(output);

            if (!fs::is_regular_file(path) || fs::is_symlink(fs::symlink_status(path)))
            {
                send_error(res, 404, "Propagation report not found.");
                return;
            }

            const auto offset = req.has_param("offset") ? parse_number(req.get_param_value("offset")) : 0;
            const auto limit = req.has_param("limit") ? parse_number(req.get_param_value("limit")) : 50;

            if (limit == 0 || limit > 200)
            {
                throw std::invalid_argument("Invalid report page.");
            }

            auto report = req.matches[1].str() != "geometry" && fs::is_regular_file(path.parent_path() / "report.csv") ?
                FixedFrameReport::project_view(path) : Json::parse(read_file(path, 64 * 1024 * 1024));
            // Legacy reports are normalized for display even before the next
            // generation rewrites them. Geometry has its own report schema.
            if (req.matches[1].str() != "geometry" && !report.contains("project_report_version"))
            {
                const auto rows = PropagationReport::read_rows(report,
                    [](std::size_t, const Json&) { return true; });
                report = PropagationReport::snapshot(report, rows);
            }
            auto rows = std::move(report.at("rows"));
            const auto first = std::min<std::uint64_t>(offset, rows.size());
            const auto end = std::min<std::uint64_t>(rows.size(), first + limit);
            Json items = Json::array();

            for (auto i = first; i < end; ++i)
            {
                items.push_back(rows[i]);
            }

            report["row_total"] = rows.size();
            report["rows"] = std::move(items);
            send_json(res, report);
        });

    server.Get(R"(/api/corrections/([A-Za-z0-9_.-]+))",
        [&](const httplib::Request& req, httplib::Response& res)
        {
            const auto output = pipeline.workspace_path("output_image", req.matches[1].str());
            const auto path = FrameCorrectionEngine::report_path(output);

            if (!fs::is_regular_file(path) || fs::is_symlink(fs::symlink_status(path)))
            {
                send_error(res, 404, "Correction report not found.");
                return;
            }

            const auto offset = req.has_param("offset") ? parse_number(req.get_param_value("offset")) : 0;
            const auto limit = req.has_param("limit") ? parse_number(req.get_param_value("limit")) : 50;

            if (limit == 0 || limit > 200)
            {
                throw std::invalid_argument("Invalid report page.");
            }

            auto report = Json::parse(read_file(path, 64 * 1024 * 1024));
            const auto& rows = report.at("rows");
            const auto first = std::min<std::uint64_t>(offset, rows.size());
            const auto end = std::min<std::uint64_t>(rows.size(), first + limit);
            Json items = Json::array();

            for (auto i = first; i < end; ++i)
            {
                items.push_back(rows[i]);
            }

            report["row_total"] = rows.size();
            report["rows"] = std::move(items);
            send_json(res, report);
        });

    const auto local_report = [&](const httplib::Request& req, httplib::Response& res, const fs::path& path)
    {
        if (!fs::is_regular_file(path) || fs::is_symlink(fs::symlink_status(path)))
        {
            send_error(res, 404, "No local region report yet.");
            return;
        }
        const auto offset = req.has_param("offset") ? parse_number(req.get_param_value("offset")) : 0;
        const auto limit = req.has_param("limit") ? parse_number(req.get_param_value("limit")) : 100;
        const auto filter = req.has_param("filter") ? req.get_param_value("filter") : "all";
        if (!limit || limit > 200 || (filter != "all" && filter != "flagged"))
        {
            throw std::invalid_argument("Invalid local region report page.");
        }
        auto report = Json::parse(read_file(path, 64 * 1024 * 1024));
        std::size_t count = 0;
        Json page = Json::array();
        for (const auto& row : report.at("rows"))
        {
            if (filter == "flagged" && (!row.contains("regions") || row.at("regions").empty()))
            {
                continue;
            }
            if (count >= offset && page.size() < limit)
            {
                page.push_back(row);
            }
            ++count;
        }
        report["row_total"] = count;
        report["rows"] = std::move(page);
        send_json(res, report);
    };
    server.Get(R"(/api/local-regions/([A-Za-z0-9_.-]+)/([A-Za-z0-9_.-]+))",
        [&](const httplib::Request& req, httplib::Response& res)
        {
            const auto input = pipeline.workspace_path("input_image", req.matches[1].str());
            const auto baseline = pipeline.workspace_path("output_image", req.matches[2].str());
            local_report(req, res, LocalRegionCorrectionEngine::scan_report_path(input, baseline));
        });
    server.Get(R"(/api/local-correction/([A-Za-z0-9_.-]+))",
        [&](const httplib::Request& req, httplib::Response& res)
        {
            const auto output = pipeline.workspace_path("output_image", req.matches[1].str());
            local_report(req, res, LocalRegionCorrectionEngine::correction_report_path(output));
        });

    server.Get("/", [&](const httplib::Request&, httplib::Response& res)
    {
        if (frontend_ready)
        {
            res.set_content(read_file(index, 4 * 1024 * 1024), "text/html; charset=utf-8");
        }
        else
        {
            res.set_content("Image Engine API is running. Build Vue with npm run build.",
                            "text/plain; charset=utf-8");
        }
    });

    // SPA history fallback, never for API routes or missing asset files.
    server.set_error_handler([&](const httplib::Request& req, httplib::Response& res)
    {
        if (res.status == 404 && frontend_ready && req.method == "GET" &&
            !req.path.starts_with("/api") && fs::path(req.path).extension().empty())
        {
            try
            {
                res.set_content(read_file(index, 4 * 1024 * 1024), "text/html; charset=utf-8");
                res.status = 200;
            }
            catch (const std::exception&)
            {
                res.status = 404;
                res.set_content("Frontend not found.", "text/plain");
            }
        }
        else if (res.body.empty() && req.path.starts_with("/api"))
        {
            send_error(res, res.status, "Request failed.");
        }
    });

    if (!server.bind_to_port("127.0.0.1", port))
    {
        throw std::runtime_error("Cannot bind local HTTP port " + std::to_string(port));
    }

    std::jthread watcher([&](std::stop_token stop)
    {
        while (!stop.stop_requested())
        {
            if (stop_requested && server.is_running())
            {
                server.stop();
                return;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    });

    std::cout << "Image Engine server: http://localhost:" << port
              << "\nFrontend: " << dist << "\n" << std::flush;

    const bool ok = server.listen_after_bind();

    watcher.request_stop();
    watcher.join();

    return ok || stop_requested ? 0 : 1;
}
