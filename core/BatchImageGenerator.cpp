#include "BatchImageGenerator.hpp"
#include "BatchOutputPolicy.hpp"
#include "SamplingSettings.hpp"
#include "GenerationWorkSettings.hpp"
#include "SceneDetector.hpp"
#include "SharedGeneration.hpp"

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
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <sys/resource.h>

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace
{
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

constexpr int SEED = 42;

using Opt = std::unique_ptr<sd_opt_t, decltype(&sd_opt_free)>;
using Ctx = std::unique_ptr<sd_ctx_t, decltype(&sd_ctx_free)>;
using Tensor = std::unique_ptr<sd_tensor_t, decltype(&sd_tensor_free)>;
using Result = std::unique_ptr<sd_result_t, decltype(&sd_result_free)>;

void validate_long_edge(int long_edge)
{
    if (long_edge < 128 || long_edge > 2048 || long_edge % 32 != 0)
    {
        throw std::invalid_argument("LONG_EDGE must be 128..2048 and divisible by 32.");
    }
}

cv::Mat read_image(const fs::path& path)
{
    cv::Mat image = cv::imread(path.string(), cv::IMREAD_COLOR);

    if (image.empty())
    {
        throw std::runtime_error("Cannot read image: " + path.string());
    }

    return image;
}

cv::Size aligned_size(const cv::Mat& input, int long_edge)
{
    const double scale = double(long_edge) / std::max(input.cols, input.rows);

    const auto align32 = [](double n)
    {
        return std::max(32, static_cast<int>(std::lround(n / 32.0)) * 32);
    };

    return cv::Size(align32(input.cols * scale), align32(input.rows * scale));
}

class FluxImageGenerator
{
    Opt load_{nullptr, sd_opt_free};
    Ctx ctx_{nullptr, sd_ctx_free};
    std::string prompt_;
    int long_edge_;
    std::int64_t seed_;
    int sampling_steps_;

public:
    FluxImageGenerator(const std::string& prompt, int long_edge, std::int64_t seed, int sampling_steps)
        : prompt_(prompt), long_edge_(long_edge), seed_(seed),
          sampling_steps_(SamplingSettings::validate(sampling_steps))
    {
        validate_long_edge(long_edge);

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

        sd_set_log_callback([](sd_log_level_t level, const char* text, void*)
        {
            if (level >= SD_LOG_INFO && text)
            {
                std::fputs(text, stderr);
            }
        }, nullptr, false);

        load_.reset(sd_ctx_opt_create());

        if (!load_)
        {
            throw std::runtime_error("Cannot create context options.");
        }

        const auto set_load = [&](const char* key, const char* value)
        {
            check(sd_opt_set_string(load_.get(), key, value), key);
        };

        set_load("diffusion_model_path", model.c_str());
        set_load("llm_path", llm.c_str());
        set_load("vae_path", vae.c_str());
        set_load("backend", "cuda0");
        set_load("params_backend", env_or("SD_PARAMS_BACKEND", "disk"));
        set_load("max_vram", env_or("SD_MAX_VRAM", "4.5"));
        set_load("max_ram", env_or("SD_MAX_RAM", "2.5"));
        check(sd_opt_set_int(load_.get(), "n_threads", 4), "n_threads");

        const auto start = Clock::now();
        sd_ctx_t* raw = nullptr;
        const auto status = sd_ctx_create(load_.get(), &raw);
        ctx_.reset(raw);
        check(status, "sd_ctx_create");

        if (!ctx_)
        {
            throw std::runtime_error("Context is null.");
        }

        std::cout << std::fixed << std::setprecision(2)
                  << "Context initialization: " << elapsed(start) << " s\n";
    }

    cv::Mat generate(const cv::Mat& source, int runs = 1)
    {
        const cv::Size size = aligned_size(source, long_edge_);

        cv::Mat input;
        cv::resize(source, input, size, 0, 0, cv::INTER_AREA);
        cv::cvtColor(input, input, cv::COLOR_BGR2RGB);

        if (!input.isContinuous())
        {
            input = input.clone();
        }

        const int64_t shape[] = {3, size.width, size.height};

        Tensor reference(sd_tensor_create(SD_TENSOR_U8, 3, shape, input.data,
            input.total() * input.elemSize()), sd_tensor_free);

        if (!reference)
        {
            throw std::runtime_error("Cannot create reference tensor.");
        }

        // Create per-frame options; reuse the same FLUX context.
        Opt gen(sd_img_gen_opt_create(), sd_opt_free);

        if (!gen)
        {
            throw std::runtime_error("Cannot create generation options.");
        }

        const sd_tensor_t* refs[] = {reference.get()};

        check(sd_opt_set_string(gen.get(), "prompt", prompt_.c_str()), "prompt");
        check(sd_opt_set_tensors(gen.get(), "ref_images", refs, 1), "ref_images");
        check(sd_opt_set_int(gen.get(), "width", size.width), "width");
        check(sd_opt_set_int(gen.get(), "height", size.height), "height");
        check(sd_opt_set_int(gen.get(), "seed", seed_), "seed");
        check(sd_opt_set_int(gen.get(), "sample.steps", sampling_steps_), "sample.steps");
        check(sd_opt_set_string(gen.get(), "sample.method", "euler"), "sample.method");
        check(sd_opt_set_float(gen.get(), "sample.guidance.txt_cfg", 1.0), "CFG");
        check(sd_opt_set_bool(gen.get(), "vae_tiling.enabled", true), "VAE tiling");

        std::cout << "FLUX 3 Image Klein Q4_K: " << size.width << "x" << size.height
                  << ", " << sampling_steps_ << " steps, seed " << seed_ << '\n' << std::flush;

        Result result(nullptr, sd_result_free);

        for (int i = 0; i < runs; ++i)
        {
            result.reset();

            sd_result_t* raw = nullptr;
            const auto start = Clock::now();
            const auto status = sd_generate_image(ctx_.get(), gen.get(), &raw);
            result.reset(raw);
            check(status, "sd_generate_image");

            if (!result)
            {
                throw std::runtime_error("Generation returned a null result.");
            }

            std::cout << "Generation " << i + 1 << ": " << elapsed(start) << " s\n";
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

        return bgr;
    }
};

void write_png_atomic(const fs::path& path, const cv::Mat& image)
{
    BatchOutputPolicy::replace_frame(path, [&](const fs::path& temporary)
    {
        if (!cv::imwrite(temporary.string(), image, {cv::IMWRITE_PNG_COMPRESSION, 3}))
        {
            throw std::runtime_error("Cannot save frame: " + temporary.string());
        }
    });
}

std::string batch_settings(const fs::path& input_dir,
                           std::size_t frame_count,
                           int long_edge,
                           const cv::Size& size,
                           const std::string& prompt,
                           const std::vector<SceneRange>& scenes,
                           int sampling_steps)
{
    std::ostringstream out;
    out << "batch_format=1\n"
        << "source=" << std::quoted(fs::canonical(input_dir).string()) << '\n'
        << "frames=" << frame_count << '\n'
        << "long_edge=" << long_edge << '\n'
        << "size=" << size.width << 'x' << size.height << '\n'
        << "seed=" << SEED << '\n'
        << "steps=" << sampling_steps << '\n'
        << "model_dir=" << std::quoted(env_or("MODEL_DIR", "/mnt/d/ai_models")) << '\n'
        << "prompt=" << std::quoted(prompt) << '\n';

    for (const auto& scene : scenes)
    {
        out << "scene=" << scene.first_frame << '-' << scene.last_frame << '\n';
    }

    return out.str();
}

} // namespace

const char* BatchImageGenerator::default_prompt()
{
    return "A polished hand-drawn 2D animated illustration of the same scene "
           "as the reference image, with clean expressive outlines, harmonious "
           "colors, soft cel shading and a detailed painted background. "
           "Preserve the identity, facial features, expressions, pose, clothing, "
           "objects, proportions, camera angle, composition and background layout. "
           "Only change the photographic rendering into a coherent cartoon style.";
}

int BatchImageGenerator::generate_single(
    const fs::path& input, const fs::path& output,
    const std::string& prompt, int long_edge, int runs, std::int64_t seed)
{
    validate_long_edge(long_edge);

    if (runs < 1)
    {
        throw std::invalid_argument("RUNS must be >= 1.");
    }

    const cv::Mat source = read_image(input);
    GpuMonitor monitor;
    FluxImageGenerator generator(prompt, long_edge, seed, SamplingSettings::from_environment());
    const cv::Mat image = generator.generate(source, runs);

    if (output.has_parent_path())
    {
        fs::create_directories(output.parent_path());
    }

    if (!cv::imwrite(output.string(), image))
    {
        throw std::runtime_error("Cannot write output image.");
    }

    monitor.report();

    std::cout << "Saved: " << output << " (" << image.cols
              << "x" << image.rows << ")\n";

    return 0;
}

namespace
{
int generate_frames(
    const fs::path& input_dir, const fs::path& output_dir,
    std::size_t max_frames, int long_edge, const std::string& prompt,
    const std::optional<BatchFrameRange>& requested)
{
    validate_long_edge(long_edge);

    const auto frames = SceneDetector::list_frames(input_dir);
    const auto selected_range = requested ? requested : GenerationWorkSettings::range_from_environment();
    const auto range = resolve_batch_frame_range(frames.size(), max_frames, selected_range);
    const auto cooldown = GenerationWorkSettings::CooldownSettings::from_environment();
    const bool overwrite = selected_range.has_value();
    const auto scenes = SceneDetector::read_manifest(input_dir / "scenes.csv", frames.size());

    const cv::Mat first = read_image(frames[range.first]);
    const cv::Size size = aligned_size(first, long_edge);
    const int sampling_steps = SamplingSettings::from_environment();
    const auto settings = batch_settings(input_dir, frames.size(), long_edge,
                                         size, prompt, scenes, sampling_steps);

    // Preflight selected destinations, without touching any unselected frames.
    for (std::size_t i = range.first; i <= range.last; ++i)
    {
        const auto path = output_dir / frames[i].filename();
        const auto status = fs::symlink_status(path);
        if (status.type() != fs::file_type::not_found && !fs::is_regular_file(status))
        {
            throw std::runtime_error("Invalid output frame path: " + path.string());
        }
    }
    // A batch job must never modify the independent shared propagation CSV.
    // Reserve the whole batch project while this legacy generator writes.
    PropagationOutputPolicy::require_directory_or_missing(output_dir);
    if (PropagationOutputPolicy::overlaps(input_dir, output_dir))
    {
        throw std::invalid_argument("Input and output directories must be separate.");
    }
    auto worker_info = SharedGeneration::hardware();
    worker_info.update({{"feature", "batch"}, {"source", input_dir.filename().string()},
        {"long_edge", long_edge}, {"sampling_steps", sampling_steps}});
    bool uniform_settings = false;
    SharedGeneration::Claim batch_claim(output_dir, {0, frames.size() - 1}, std::move(worker_info), [&]
    {
        if (!SharedGeneration::metadata_path(output_dir).empty())
        {
            throw std::invalid_argument("Use the same propagation feature to continue this shared output.");
        }
        uniform_settings = BatchOutputPolicy::prepare(input_dir, output_dir, settings, range, overwrite);
    });
    const auto limit = range.count();

    std::cout << "Batch: " << limit << "/" << frames.size() << " frames, "
              << scenes.size() << " scenes, " << size.width << "x" << size.height
              << ", " << sampling_steps << " steps, fixed seed " << SEED << '\n'
              << "Frame range: " << range.first << "-" << range.last
              << (overwrite ? " (overwrite existing)" : " (resume missing frames)") << '\n';

    std::unique_ptr<GpuMonitor> monitor;
    std::unique_ptr<FluxImageGenerator> generator;

    std::size_t generated = 0;
    std::size_t skipped = 0;
    std::size_t replaced = 0;
    const auto start = Clock::now();

    for (std::size_t scene_id = 0; scene_id < scenes.size(); ++scene_id)
    {
        const auto& scene = scenes[scene_id];
        const auto selected = intersect_batch_frame_ranges(range, {scene.first_frame, scene.last_frame});
        if (!selected)
        {
            continue;
        }

        std::cout << "Scene " << scene_id << ": frames " << selected->first
                  << "-" << selected->last << '\n';

        for (std::size_t i = selected->first; i <= selected->last; ++i)
        {
            const fs::path output = output_dir / frames[i].filename();
            const bool exists = fs::exists(output);
            if (exists && !overwrite)
            {
                const cv::Mat existing = read_image(output);
                if (existing.cols != size.width || existing.rows != size.height)
                {
                    throw std::runtime_error("Invalid existing frame: " + output.string());
                }
                ++skipped;
                batch_claim.update({{"progress", generated + skipped}});
                std::cout << "[Cache Hit] " << output.filename() << '\n'
                          << "Batch progress: " << generated + skipped << "/" << limit << " frames\n";
                continue;
            }

            const cv::Mat source = i == range.first ? first : read_image(frames[i]);
            if (source.cols != first.cols || source.rows != first.rows)
            {
                throw std::runtime_error("Input frame dimensions changed: " + frames[i].string());
            }

            const bool cooling = cooldown.due(generated, true);
            if (cooling)
            {
                batch_claim.update({{"state", "cooling"}, {"cooldown_deadline_ms",
                    SharedGeneration::now_ms() + static_cast<std::int64_t>(cooldown.seconds) * 1000}});
            }
            cooldown.after_frame(generated, true, [&]
            {
                generator.reset();
            });
            if (cooling)
            {
                batch_claim.update({{"state", "running"}, {"cooldown_deadline_ms", 0}});
            }
            if (!generator)
            {
                if (!monitor)
                {
                    monitor = std::make_unique<GpuMonitor>();
                }
                generator = std::make_unique<FluxImageGenerator>(prompt, long_edge, SEED, sampling_steps);
            }

            std::cout << '[' << (i - range.first + 1) << '/' << limit << "] "
                      << frames[i].filename() << (exists ? " (regenerate)" : "") << '\n';
            const cv::Mat image = generator->generate(source);
            if (image.cols != size.width || image.rows != size.height)
            {
                throw std::runtime_error("Unexpected generated frame dimensions.");
            }

            batch_claim.ensure_active();
            write_png_atomic(output, image);
            ++generated;
            batch_claim.update({{"progress", generated + skipped}});
            if (exists)
            {
                ++replaced;
            }
            std::cout << "Saved: " << output << '\n'
                      << "Batch progress: " << generated + skipped << "/" << limit << " frames\n" << std::flush;
        }
    }

    if (monitor)
    {
        monitor->report();
    }
    if (uniform_settings && overwrite)
    {
        BatchOutputPolicy::record_settings(output_dir, settings);
    }

    std::cout << "Batch complete: " << generated << " generated (" << replaced
              << " overwritten), " << skipped << " skipped, " << elapsed(start) << " s\n";

    return 0;
}
}

int BatchImageGenerator::generate_batch(
    const fs::path& input_dir, const fs::path& output_dir,
    std::size_t max_frames, int long_edge, const std::string& prompt)
{
    return generate_frames(input_dir, output_dir, max_frames, long_edge, prompt, std::nullopt);
}

int BatchImageGenerator::generate_range(
    const fs::path& input_dir, const fs::path& output_dir,
    const BatchFrameRange& range, int long_edge, const std::string& prompt)
{
    return generate_frames(input_dir, output_dir, 0, long_edge, prompt, range);
}
