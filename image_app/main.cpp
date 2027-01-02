#include "VideoDownloader.hpp"
#include "VideoFrameExtractor.hpp"
#include "SceneDetector.hpp"
#include "BatchImageGenerator.hpp"
#include "AdaptiveImageGenerator.hpp"
#include "AdaptiveKeyframeEngine.hpp"
#include "AdaptiveKeyframeDefaults.hpp"
#include "ForegroundBackgroundEngine.hpp"
#include "CharacterGeometryEngine.hpp"
#include "HttpServer.hpp"
#include "TemporalConsistencyEngine.hpp"
#include "FrameCorrectionEngine.hpp"
#include "LocalRegionCorrectionEngine.hpp"

#include <charconv>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace fs = std::filesystem;

static std::size_t parse_count(std::string_view value)
{
    std::size_t result = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);

    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size())
    {
        throw std::invalid_argument("Expected a non-negative frame count.");
    }

    return result;
}

int main(int argc, char** argv) try
{
    // Flush progress messages promptly when a worker is controlled by the web server.
    std::cout << std::unitbuf;

    if (argc >= 2 && std::string(argv[1]) == "serve")
    {
        if (argc > 5)
        {
            std::cerr << "Usage: " << argv[0]
                      << " serve [PORT] [DATA_ROOT] [CLIENT_DIR]\n";
            return 1;
        }

        const int port = argc > 2 ? std::stoi(argv[2]) : 8080;
        const fs::path data_root = argc > 3 ? argv[3] : "/mnt/d/image_gen";
        const fs::path client_dir = argc > 4 ? argv[4] : "web_data/vuejs_ui/dist";

        return HttpServer::run(port, fs::canonical("/proc/self/exe"),
                               data_root, client_dir);
    }

    if (argc >= 2 && std::string(argv[1]) == "download")
    {
        if (argc < 3 || argc > 4)
        {
            std::cerr << "Usage: " << argv[0]
                      << " download URL [OUTPUT_DIR]\n";
            return 1;
        }

        const fs::path output_dir = argc > 3
            ? argv[3]
            : "/mnt/d/image_gen/input_video";

        return VideoDownloader::download(argv[2], output_dir);
    }

    if (argc >= 2 && std::string(argv[1]) == "extract")
    {
        if (argc < 3 || argc > 6)
        {
            std::cerr << "Usage: " << argv[0]
                      << " extract VIDEO [OUTPUT_DIR] [FPS|source] [START_MS:END_MS,...]\n";
            return 1;
        }

        const fs::path input_video = argv[2];

        const fs::path output_dir = argc > 3
            ? fs::path(argv[3])
            : fs::path("/mnt/d/image_gen/input_image") / input_video.stem();

        double fps = 0;
        if (argc > 4 && std::string(argv[4]) != "source" && std::string(argv[4]) != "auto")
        {
            const std::string value = argv[4];
            std::size_t used = 0;
            fps = std::stod(value, &used);
            if (used != value.size())
            {
                throw std::invalid_argument("Invalid FPS: " + value);
            }
        }

        return VideoFrameExtractor::extract(input_video, output_dir, fps,
            argc > 5 ? parse_video_ranges(argv[5]) : std::vector<VideoTimeRange>{});
    }

    if (argc >= 2 && std::string(argv[1]) == "scene")
    {
        if (argc < 3 || argc > 4)
        {
            std::cerr << "Usage: " << argv[0]
                      << " scene INPUT_DIR [THRESHOLD]\n";
            return 1;
        }

        return SceneDetector::run(argv[2], argc > 3 ? std::stod(argv[3]) : 0.25);
    }

    if (argc >= 2 && std::string(argv[1]) == "batch")
    {
        if (argc < 4 || argc > 7)
        {
            std::cerr << "Usage: " << argv[0]
                      << " batch INPUT_DIR OUTPUT_DIR [MAX_FRAMES] [LONG_EDGE] [PROMPT]\n";
            return 1;
        }

        const std::size_t max_frames = argc > 4 ? parse_count(argv[4]) : 24;
        const int long_edge = argc > 5 ? std::stoi(argv[5]) : 1024;
        const std::string prompt = argc > 6 ? argv[6] : BatchImageGenerator::default_prompt();

        return BatchImageGenerator::generate_batch(argv[2], argv[3],
                                                   max_frames, long_edge, prompt);
    }

    if (argc >= 2 && std::string(argv[1]) == "batch_range")
    {
        if (argc < 7 || argc > 8)
        {
            std::cerr << "Usage: " << argv[0]
                      << " batch_range INPUT_DIR OUTPUT_DIR FIRST_FRAME LAST_FRAME LONG_EDGE [PROMPT]\n";
            return 1;
        }

        const BatchFrameRange range{parse_count(argv[4]), parse_count(argv[5])};
        const int long_edge = std::stoi(argv[6]);
        const std::string prompt = argc > 7 ? argv[7] : BatchImageGenerator::default_prompt();
        return BatchImageGenerator::generate_range(argv[2], argv[3], range, long_edge, prompt);
    }

    if (argc >= 2 && std::string(argv[1]) == "consistency")
    {
        if (argc < 4 || argc > 8)
        {
            std::cerr << "Usage: " << argv[0]
                      << " consistency INPUT_DIR OUTPUT_DIR [MAX_PAIRS] [ANALYSIS_EDGE] [MIN_SCORE] [DIAGNOSTICS_0_OR_1]\n";
            return 1;
        }

        const auto max_pairs = argc > 4 ? parse_count(argv[4]) : 24;
        const auto analysis_edge = argc > 5 ? parse_count(argv[5]) : 640;
        const double min_score = argc > 6 ? std::stod(argv[6]) : 80.0;
        const std::string diagnostics = argc > 7 ? argv[7] : "1";

        if (analysis_edge > 1280 || (diagnostics != "0" && diagnostics != "1"))
        {
            throw std::invalid_argument("Invalid analysis edge or diagnostics flag.");
        }

        return TemporalConsistencyEngine::run(argv[2], argv[3], max_pairs,
            static_cast<int>(analysis_edge), min_score, diagnostics == "1");
    }

    if (argc >= 2 && std::string(argv[1]) == "propagate")
    {
        if (argc < 5 || argc > 12)
        {
            std::cerr << "Usage: " << argv[0]
                      << " propagate INPUT KEYFRAME_DIR_OR_DASH OUTPUT [MAX_FRAMES] [LONG_EDGE] [ANALYSIS_EDGE] [MIN_COVERAGE] [MAX_FLUX_CALLS] [PROMPT] [farneback|raft|raft_ebsynth]\n";
            return 1;
        }

        return AdaptiveImageGenerator::run(argv[2], argv[3], argv[4],
            argc > 5 ? parse_count(argv[5]) : 24,
            argc > 6 ? std::stoi(argv[6]) : 1024,
            argc > 7 ? std::stoi(argv[7]) : 640,
            argc > 8 ? std::stod(argv[8]) : 0.93,
            argc > 9 ? parse_count(argv[9]) : 0,
            argc > 10 ? argv[10] : "",
            argc > 11 ? argv[11] : "farneback");
    }

    if (argc >= 2 && (std::string(argv[1]) == "adaptive" || std::string(argv[1]) == "segmentation"))
    {
        const bool layered = std::string(argv[1]) == "segmentation";
        if (argc < 5 || argc > (layered ? 20 : 17))
        {
            std::cerr << "Usage: " << argv[0]
                      << " " << argv[1] << " INPUT KEYFRAME_DIR_OR_DASH OUTPUT [MAX_FRAMES] [LONG_EDGE] [ANALYSIS_EDGE] [MIN_COVERAGE] [MAX_FLUX_CALLS] [PROMPT] [farneback|raft] [MIN_GAP] [MAX_GAP] [LOCAL_RISK] [MOTION_PX] [PRESERVE_BACKGROUND_0_OR_1]"
                      << (layered ? " [FOREGROUND_THRESHOLD] [GUARD_PX] [REUSE_REFRESH_0_OR_1]" : " (MAX_FLUX_CALLS: unlimited or a non-negative integer)") << "\n";
            return 1;
        }

        AdaptiveKeyframeSettings settings;
        settings.min_gap = argc > 12 ? parse_count(argv[12]) : (layered ? 3 : AdaptiveKeyframeDefaults::MIN_GAP);
        settings.max_gap = argc > 13 ? parse_count(argv[13]) : (layered ? 8 : AdaptiveKeyframeDefaults::MAX_GAP);
        settings.local_risk_threshold = argc > 14 ? std::stod(argv[14]) : 0.12;
        settings.motion_threshold_px = argc > 15 ? std::stod(argv[15]) : 6.0;
        const std::string preserve = argc > 16 ? argv[16] : "1";
        if (preserve != "0" && preserve != "1")
        {
            throw std::invalid_argument("Preserve background must be 0 or 1.");
        }
        settings.preserve_background = preserve == "1";
        if (layered)
        {
            SegmentationSettings segmentation;
            segmentation.threshold = argc > 17 ? std::stod(argv[17]) : 0.35;
            segmentation.guard_px = argc > 18 ? std::stoi(argv[18]) : 8;
            const std::string reuse = argc > 19 ? argv[19] : "1";
            if (reuse != "0" && reuse != "1")
            {
                throw std::invalid_argument("Reuse refresh must be 0 or 1.");
            }
            segmentation.reuse_refresh = reuse == "1";
            return ForegroundBackgroundEngine::run(argv[2], argv[3], argv[4],
                argc > 5 ? parse_count(argv[5]) : 24,
                argc > 6 ? std::stoi(argv[6]) : 1024,
                argc > 7 ? std::stoi(argv[7]) : 640,
                argc > 8 ? std::stod(argv[8]) : 0.93,
                argc > 9 ? parse_count(argv[9]) : 8,
                argc > 10 ? argv[10] : "",
                argc > 11 ? argv[11] : "raft", settings, segmentation);
        }
        return AdaptiveKeyframeEngine::run(argv[2], argv[3], argv[4],
            argc > 5 ? parse_count(argv[5]) : 24,
            argc > 6 ? std::stoi(argv[6]) : 1024,
            argc > 7 ? std::stoi(argv[7]) : AdaptiveKeyframeDefaults::ANALYSIS_EDGE,
            argc > 8 ? std::stod(argv[8]) : 0.93,
            argc > 9 && std::string_view(argv[9]) != "unlimited"
                ? parse_count(argv[9]) : AdaptiveKeyframeDefaults::UNLIMITED_FLUX_CALLS,
            argc > 10 ? argv[10] : "",
            argc > 11 ? argv[11] : "raft", settings);
    }

    if (argc >= 2 && std::string(argv[1]) == "geometry")
    {
        if (argc < 5 || argc > 12)
        {
            std::cerr << "Usage: " << argv[0]
                << " geometry INPUT BASELINE OUTPUT [MAX_FRAMES] [ANALYSIS_EDGE] [CONFIDENCE] [MIN_CHANGE] [MAX_SCALE_CHANGE] [WINDOW] [SILHOUETTE_0_OR_1]\n";
            return 1;
        }
        GeometrySettings settings;
        settings.confidence = argc > 7 ? std::stod(argv[7]) : 0.65;
        settings.min_change = argc > 8 ? std::stod(argv[8]) : 0.04;
        settings.max_scale_change = argc > 9 ? std::stod(argv[9]) : 0.15;
        settings.window = argc > 10 ? std::stoi(argv[10]) : 4;
        const std::string silhouette = argc > 11 ? argv[11] : "1";
        if (silhouette != "0" && silhouette != "1")
        {
            throw std::invalid_argument("Silhouette must be 0 or 1.");
        }
        settings.silhouette = silhouette == "1";
        return CharacterGeometryEngine::run(argv[2], argv[3], argv[4],
            argc > 5 ? parse_count(argv[5]) : 24, argc > 6 ? std::stoi(argv[6]) : 640, settings);
    }

    if (argc >= 2 && std::string(argv[1]) == "local_scan")
    {
        if (argc != 7)
        {
            std::cerr << "Usage: " << argv[0]
                << " local_scan INPUT BASELINE MAX_FRAMES ANALYSIS_EDGE THRESHOLD\n";
            return 1;
        }
        return LocalRegionCorrectionEngine::scan(argv[2], argv[3], parse_count(argv[4]),
            std::stoi(argv[5]), std::stod(argv[6]));
    }

    if (argc >= 2 && std::string(argv[1]) == "local_repair")
    {
        if (argc < 14 || (argc - 9) % 5 != 0 || (argc - 9) / 5 > 128)
        {
            std::cerr << "Usage: " << argv[0]
                << " local_repair INPUT BASELINE DONOR_OR_DASH OUTPUT ANALYSIS_EDGE FLUX_BUDGET PROMPT FRAME X Y WIDTH HEIGHT [...]\n";
            return 1;
        }
        const auto coordinate = [](const char* value)
        {
            const auto n = parse_count(value);
            if (n > 32768)
            {
                throw std::invalid_argument("Region coordinate out of range.");
            }
            return static_cast<int>(n);
        };
        std::vector<LocalRegionSelection> regions;
        for (int i = 9; i < argc; i += 5)
        {
            regions.push_back({argv[i], coordinate(argv[i + 1]), coordinate(argv[i + 2]),
                coordinate(argv[i + 3]), coordinate(argv[i + 4])});
        }
        return LocalRegionCorrectionEngine::repair(argv[2], argv[3], argv[4], argv[5], regions,
            std::stoi(argv[6]), parse_count(argv[7]), argv[8]);
    }

    if (argc >= 2 && std::string(argv[1]) == "correction")
    {
        if (argc < 5 || argc > 9)
        {
            std::cerr << "Usage: " << argv[0]
                      << " correction INPUT_DIR BASELINE_DIR NEW_OUTPUT_DIR [all|FRAME_NAME] [MAX_REPAIRS] [MAX_FLUX_CALLS] [PROMPT]\n";
            return 1;
        }

        const std::string selected = argc > 5 ? argv[5] : "all";
        const auto max_repairs = argc > 6 ? parse_count(argv[6]) : 24;
        const auto max_flux_calls = argc > 7 ? parse_count(argv[7]) : 0;
        const std::string prompt = argc > 8 ? argv[8] : "";

        return FrameCorrectionEngine::run(argv[2], argv[3], argv[4], selected,
                                          max_repairs, max_flux_calls, prompt);
    }

    if (argc < 3 || argc > 6)
    {
        std::cerr << "Usage: " << argv[0]
                  << " INPUT OUTPUT [PROMPT] [LONG_EDGE] [RUNS]\n";
        return 1;
    }

    const std::string prompt = argc > 3 ? argv[3] : BatchImageGenerator::default_prompt();
    const int long_edge = argc > 4 ? std::stoi(argv[4]) : 512;
    const int runs = argc > 5 ? std::stoi(argv[5]) : 1;

    return BatchImageGenerator::generate_single(argv[1], argv[2], prompt, long_edge, runs);
}
catch (const std::exception& e)
{
    std::cerr << "ERROR: " << e.what() << '\n';
    return 1;
}
