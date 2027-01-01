#include "VideoDownloader.hpp"
#include "VideoFrameExtractor.hpp"

#include <stable-diffusion.h>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <sys/resource.h>

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

static const char* env_or(const char* key, const char* fallback)
{
    const char* value = std::getenv(key);
    return value && *value ? value : fallback;
}

static void check(sd_status_t status, const char* operation)
{
    if (status != SD_STATUS_OK)
    {
        const char* error = sd_get_last_error();
        throw std::runtime_error(std::string(operation) + ": " +
                                 (error ? error : "unknown error"));
    }
}

static double elapsed(Clock::time_point start)
{
    return std::chrono::duration<double>(Clock::now() - start).count();
}

// nvidia-smi reports total device memory, not only this process's allocation.
static int gpu_memory_mib()
{
    FILE* pipe = popen("nvidia-smi -i 0 --query-gpu=memory.used "
                       "--format=csv,noheader,nounits 2>/dev/null", "r");
    if (!pipe)
    {
        return -1;
    }
    int used = -1;
    if (std::fscanf(pipe, "%d", &used) != 1)
    {
        used = -1;
    }
    if (pclose(pipe) != 0)
    {
        used = -1;
    }
    return used;
}

class GpuMonitor
{
    int baseline_ = gpu_memory_mib();
    std::atomic<int> peak_{baseline_};
    std::jthread worker_{
        [this](std::stop_token stop)
        {
            if (baseline_ < 0)
            {
                return;
            }
            while (!stop.stop_requested())
            {
                const int used = gpu_memory_mib();
                if (used >= 0)
                {
                    peak_.store(std::max(peak_.load(), used));
                }
                for (int i = 0; i < 10 && !stop.stop_requested(); ++i)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
            }
        }
    };

public:
    void report()
    {
        worker_.request_stop();
        worker_.join();

        if (baseline_ >= 0)
        {
            std::cout << "GPU VRAM baseline: " << baseline_ << " MiB\n"
                      << "GPU VRAM sampled peak (device total): "
                      << peak_.load() << " MiB\n";
        }
        else
        {
            std::cout << "GPU VRAM monitoring unavailable (nvidia-smi).\n";
        }

        rusage usage{};
        if (getrusage(RUSAGE_SELF, &usage) == 0)
        {
            std::cout << "Process peak RSS: " << usage.ru_maxrss / 1024.0
                      << " MiB\n";
        }
    }
};

int main(int argc, char** argv) try
{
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
        if (argc < 3 || argc > 5)
        {
            std::cerr << "Usage: " << argv[0]
                      << " extract VIDEO [OUTPUT_DIR] [FPS]\n";
            return 1;
        }

        const fs::path input_video = argv[2];

        const fs::path output_dir = argc > 3
            ? fs::path(argv[3])
            : fs::path("/mnt/d/image_gen/input_image") / input_video.stem();

        const int fps = argc > 4 ? std::stoi(argv[4]) : 24;

        return VideoFrameExtractor::extract(input_video, output_dir, fps);
    }

    if (argc < 3 || argc > 6)
    {
        std::cerr << "Usage: " << argv[0]
                  << " INPUT OUTPUT [PROMPT] [LONG_EDGE] [RUNS]\n";
        return 1;
    }

    const fs::path root = env_or("MODEL_DIR", "/mnt/d/ai_models");
    const auto model = (root / "diffusion_models/flux3-image-klein-Q4_K.gguf").string();
    const auto llm = (root / "text_encoders/Qwen3VL-4B-Instruct-Q4_K_M.gguf").string();
    const auto vae = (root / "vae/flux2_ae.safetensors").string();

    for (const auto* path : {&model, &llm, &vae})
    {
        if (!fs::is_regular_file(*path))
        {
            throw std::runtime_error("Model file not found: " + *path);
        }
    }

    const std::string prompt = argc > 3 ? argv[3] :
        "A polished hand-drawn 2D animated illustration of the same scene "
        "as the reference image, with clean expressive outlines, harmonious "
        "colors, soft cel shading and a detailed painted background. "
        "Preserve the identity, facial features, expressions, pose, clothing, "
        "objects, proportions, camera angle, composition and background layout. "
        "Only change the photographic rendering into a coherent cartoon style.";

    const int long_edge = argc > 4 ? std::stoi(argv[4]) : 512;
    const int runs = argc > 5 ? std::stoi(argv[5]) : 1;
    if (long_edge < 128 || long_edge > 2048 || long_edge % 32 != 0 || runs < 1)
    {
        throw std::runtime_error("LONG_EDGE must be 128..2048 and divisible by 32; RUNS >= 1.");
    }

    // OpenCV BGR -> packed RGB U8, preserving approximate aspect ratio.
    cv::Mat input = cv::imread(argv[1], cv::IMREAD_COLOR);
    if (input.empty())
    {
        throw std::runtime_error("Cannot read input image: " + std::string(argv[1]));
    }

    const double scale = double(long_edge) / std::max(input.cols, input.rows);
    auto align32 = [](double n)
    {
        return std::max(32, static_cast<int>(std::lround(n / 32.0)) * 32);
    };
    const int width = align32(input.cols * scale);
    const int height = align32(input.rows * scale);
    cv::resize(input, input, cv::Size(width, height), 0, 0, cv::INTER_AREA);
    cv::cvtColor(input, input, cv::COLOR_BGR2RGB);
    if (!input.isContinuous())
    {
        input = input.clone();
    }

    // RAII: the library owns all allocations and exposes matching free functions.
    using Opt = std::unique_ptr<sd_opt_t, decltype(&sd_opt_free)>;
    using Ctx = std::unique_ptr<sd_ctx_t, decltype(&sd_ctx_free)>;
    using Tensor = std::unique_ptr<sd_tensor_t, decltype(&sd_tensor_free)>;
    using Result = std::unique_ptr<sd_result_t, decltype(&sd_result_free)>;

    const int64_t shape[] = {3, width, height};
    Tensor reference(sd_tensor_create(SD_TENSOR_U8, 3, shape, input.data,
                                      input.total() * input.elemSize()), sd_tensor_free);
    if (!reference)
    {
        throw std::runtime_error("Cannot create reference tensor.");
    }

    sd_set_log_callback([](sd_log_level_t level, const char* text, void*)
    {
        if (level >= SD_LOG_INFO && text)
        {
            std::fputs(text, stderr);
        }
    }, nullptr, false);

    // A ~6 GiB WSL2 VM cannot comfortably hold all model weights in host RAM.
    // Disk-backed weights plus managed RAM/VRAM budgets permit staged execution.
    Opt load(sd_ctx_opt_create(), sd_opt_free);
    if (!load)
    {
        throw std::runtime_error("Cannot create context options.");
    }
    auto set_load = [&](const char* key, const char* value)
    {
        check(sd_opt_set_string(load.get(), key, value), key);
    };
    set_load("diffusion_model_path", model.c_str());
    set_load("llm_path", llm.c_str());
    set_load("vae_path", vae.c_str());
    set_load("backend", "cuda0");
    set_load("params_backend", env_or("SD_PARAMS_BACKEND", "disk"));
    set_load("max_vram", env_or("SD_MAX_VRAM", "4.5"));
    set_load("max_ram", env_or("SD_MAX_RAM", "2.5"));
    check(sd_opt_set_int(load.get(), "n_threads", 4), "n_threads");

    Opt gen(sd_img_gen_opt_create(), sd_opt_free);
    if (!gen)
    {
        throw std::runtime_error("Cannot create generation options.");
    }
    check(sd_opt_set_string(gen.get(), "prompt", prompt.c_str()), "prompt");
    const sd_tensor_t* refs[] = {reference.get()};
    // FLUX editing uses reference-image conditioning rather than init_image.
    check(sd_opt_set_tensors(gen.get(), "ref_images", refs, 1), "ref_images");
    check(sd_opt_set_int(gen.get(), "width", width), "width");
    check(sd_opt_set_int(gen.get(), "height", height), "height");
    check(sd_opt_set_int(gen.get(), "seed", 42), "seed");
    check(sd_opt_set_int(gen.get(), "sample.steps", 16), "sample.steps");
    check(sd_opt_set_string(gen.get(), "sample.method", "euler"), "sample.method");
    check(sd_opt_set_float(gen.get(), "sample.guidance.txt_cfg", 1.0), "CFG");
    check(sd_opt_set_bool(gen.get(), "vae_tiling.enabled", true), "VAE tiling");

    std::cout << "FLUX 3 Image Klein Q4_K: " << width << "x" << height
              << ", 16 steps, seed 42\n" << std::flush;

    GpuMonitor monitor;
    auto start = Clock::now();
    sd_ctx_t* ctx_raw = nullptr;
    check(sd_ctx_create(load.get(), &ctx_raw), "sd_ctx_create");
    Ctx ctx(ctx_raw, sd_ctx_free);
    std::cout << std::fixed << std::setprecision(2)
              << "Context initialization: " << elapsed(start) << " s\n";

    Result result(nullptr, sd_result_free);
    for (int i = 0; i < runs; ++i)
    {
        result.reset();
        sd_result_t* raw = nullptr;
        start = Clock::now();
        check(sd_generate_image(ctx.get(), gen.get(), &raw), "sd_generate_image");
        result.reset(raw);

        // First inference includes model loading; subsequent runs reuse the context.
        std::cout << "Generation " << i + 1 << ": " << elapsed(start)
                  << " s" << (i == 0 ? " (cold, includes lazy loading)" : " (warm context)")
                  << '\n';
    }

    if (sd_result_get_image_count(result.get()) == 0)
    {
        throw std::runtime_error("No image returned.");
    }

    const auto* image = sd_result_get_image(result.get(), 0);
    if (!image || sd_tensor_type(image) != SD_TENSOR_U8 ||
        sd_tensor_rank(image) != 3 || sd_tensor_dim(image, 0) != 3)
    {
        throw std::runtime_error("Unexpected output tensor format.");
    }

    const int out_w = static_cast<int>(sd_tensor_dim(image, 1));
    const int out_h = static_cast<int>(sd_tensor_dim(image, 2));
    const void* pixels = sd_tensor_data(image);
    if (!pixels || out_w <= 0 || out_h <= 0)
    {
        throw std::runtime_error("Invalid output image.");
    }

    cv::Mat rgb(out_h, out_w, CV_8UC3, const_cast<void*>(pixels));
    cv::Mat bgr;
    cv::cvtColor(rgb, bgr, cv::COLOR_RGB2BGR);

    const fs::path output = argv[2];
    if (output.has_parent_path())
    {
        fs::create_directories(output.parent_path());
    }
    if (!cv::imwrite(output.string(), bgr))
    {
        throw std::runtime_error("Cannot write output image.");
    }

    monitor.report();
    std::cout << "Saved: " << output << " (" << out_w << "x" << out_h << ")\n";
    return 0;
}
catch (const std::exception& e)
{
    std::cerr << "ERROR: " << e.what() << '\n';
    return 1;
}
