# TemporalConsistencyEngine V1

This is an overlay for the existing cpp_image_engine project (C++23,
OpenCV 4.x, cpp-httplib, nlohmann/json, Vue 3 + Vite).
No additional dependencies, model downloads or changes to CMake are required
if the existing CMakeLists already globs core/*.cpp and includes OpenCV video.

## Install

Stop the existing server after its active jobs finish. Unzip this archive into
the cpp_image_engine repository root, replacing the listed source files.
Do not replace your third_party folder, model files, existing frame folders or
run/build scripts. Back up any local edits to main.cpp, HttpServer.cpp,
PipelineManager.cpp/.hpp and Vue files before overwriting.

    ./build_bash.sh
    ./run_bash.sh serve

Open http://localhost:8080 and select **Consistency** from the sidebar.
Choose the original project and the generated project. The generated project
must contain frames with matching frame_XXXXXXXX.png names.
Run SceneDetector first if the original folder has no scenes.csv.
The bundled Vue dist is ready to serve; rebuilding it is optional:

    cd web_data/vuejs_ui
    npm ci
    npm run build

The old dashboard, pipeline and frame playback remain in place.

## Run directly on the CLI

    ./run_bash.sh consistency \
        /mnt/d/image_gen/input_image/video_1 \
        /mnt/d/image_gen/output_image/video_1 \
        24 640 80 1

Arguments: MAX_PAIRS (24 default; 0 = all available up to 50,000),
ANALYSIS_EDGE (640 default, 160..1280), MIN_SCORE (80 default, 0..100),
DIAGNOSTICS_0_OR_1 (1 default). If only 24 consecutive frames are generated,
there are at most 23 transitions, not 24. Missing generated frames and scene
boundaries are excluded. A project with one generated frame has no pairs.

Do not run CLI analysis simultaneously with another analysis or generation
for the same projects. The dashboard queue executes jobs sequentially.

## Implementation

* OpticalFlowEngine: dense bidirectional Farneback on consecutive source
  frames and generated frames. Forward/backward validation plus texture mask
  control unreliable regions. Source motion is used to motion-warp the
  previous cartoon without generating a new image.
* ConsistencyEvaluator: compare flow vectors and color differences after
  warping, accounting for the original video residual. Score is a
  tunable heuristic, not a validated human-quality or accuracy percentage.
* TemporalConsistencyEngine: match frames by name, use the existing scene
  manifest, run analysis, save snapshots atomically, print progress, store
  diagnostics and summary metrics. Source/generated PNGs remain unchanged.
  Pixel displacement is normalized to a 640-pixel long edge. Analysis can
  slightly resize output whose aspect ratio differs by up to 3% (e.g.
  1920x1088 vs 1920x1080); originals are not resized on disk.

Score = 100 * (0.55 * exp(-flow_error_px / 2)
              + 0.45 * exp(-excess_residual / 0.06))
where excess_residual = max(0, generated_residual - source_residual).
Residuals are average absolute BGR channel differences divided by 255.
If valid warp coverage < 35% or common reliable textured motion coverage
< 3%, the score is null and status is uncertain. Otherwise score >= threshold
is pass, below it is review. Coverage describes reliable matching support,
not how much of the scene is moving. Mean score omits uncertain pairs.
Positive drift is extra motion right/down relative to original, negative left/up.

Farneback can misestimate complex/fast motion, occlusion, flat areas, camera
motion and large differences between photo and cartoon geometry.
Global means may conceal small local face/hand inconsistencies. A steady
spatial offset, unchanged wrong identity, poor single-frame rendering,
or loss of detail can escape this temporal score. It does not verify
95–98% consistency. Tune against visual inspection of representative clips.
No correction, stabilization, inpainting, automatic regeneration, or export
is performed in this version.

## Saved data and API

    output_image/<generated_project>/.consistency/<original_project>/report.json
    output_image/<generated_project>/.consistency/<original_project>/<run_id>/frame_XXXXXXXX.png

The latest report is replaced on each successful start; diagnostics of old runs
remain on disk to avoid invalidating previews. Disable diagnostics for long
jobs if disk space matters. Cancelled or failed analyses may leave partial
snapshots (complete=false). If a job fails before writing a new report, the
previous report remains available. The frontend shows live worker state
separately from latest saved report.

    curl 'http://localhost:8080/api/consistency/video_1/video_1?offset=0&limit=25&filter=review'

The diagnostic image combines original/generated motion arrows, previous
cartoon warped with original flow, and a heatmap of residuals. Black regions
are invalid warp locations. The browser gets paginated records and polls
every two seconds; job log/current and total counts are from the native worker.

## Tests

The updated Vue production build and browser-based mock-API interaction test
passed; also compiled and executed the C++ PipelineManager with a mock native
worker to verify command arguments, progress and completion. main.cpp
was syntax checked with existing project headers.

The build environment does not contain OpenCV development headers, httplib
or nlohmann/json headers, so the optical-flow implementation and new HTTP
routes could not be compiled or benchmarked in this environment.
Run the following smoke test on WSL after building (Python stdlib only):

    python3 tests/test_consistency.py build/image_generation_cpp

It creates synthetic temporary PNGs and checks the results for matching
motion, added drift, flat-texture uncertainty, skipped cuts, missing frames
and diagnostics. It does not modify your own projects. Then run the CLI
example on your actual generated frames and visually verify the report.
