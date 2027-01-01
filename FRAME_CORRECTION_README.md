# FrameCorrectionEngine V1

This update overlays the existing cpp_image_engine after installing
consistency_update.zip. It preserves the previous CLI commands, SceneDetector,
OpticalFlowEngine, ConsistencyEvaluator, TemporalConsistencyEngine, job queue,
and frame explorer. No new libraries or AI models. The Vue production dist is
included. C++ code uses Allman braces and explicit control-flow blocks.

## Install

Stop the old server after its active jobs finish. Back up locally modified C++
and Vue files before overwriting. Extract into the repository root:

    unzip -o frame_correction_update.zip
    ./build_bash.sh
    ./run_bash.sh serve

The archive has:
- core/FrameCorrectionEngine.cpp and .hpp
- core/BatchImageGenerator.cpp and .hpp (one optional seed parameter for fallback)
- image_app/main.cpp
- server_app/PipelineManager.cpp, .hpp, HttpServer.cpp
- web_data/vuejs_ui (complete source and production dist, no node_modules)
- tests/test_correction.py

No CMakeLists or install_library.sh changes are needed if the existing CMake
globs core/*.cpp and includes core, OpenCV video/imgproc/imgcodecs, cpp-httplib
and nlohmann/json. This archive depends on the previously delivered consistency
module files and SceneDetector; it does not replace them.

If the old Vue dist has stale hashed assets, they can be left in place. The
new index.html loads the new hashes. To rebuild Vue yourself:

    cd web_data/vuejs_ui
    npm ci
    npm run build

## Dashboard

At http://localhost:8080, first run a fresh Consistency analysis on the
baseline. The report must be complete and have at least one Review pair.
Then either click Auto Fix All or Fix Selected Frame in Consistency, or
choose Frame correction in the sidebar.

Select:
- Original project (e.g. video_1)
- Baseline project (e.g. video_1; generated frames)
- New corrected project (e.g. video_1_corrected)
- All Review frames, or a selected later frame from a Review pair.

The default UI uses all review targets with a configurable limit (0 means
all, at most 50,000 from the report). FLUX fallback is OFF by default. The
worker first tries motion compensation and keeps the old frame when it cannot
find a reliable improvement. If fallback is enabled, the maximum number of
FLUX calls is explicitly limited (2 by default when enabled, 50 maximum).
It uses the original batch prompt where available; otherwise provide a
prompt override. One alternate deterministic seed per attempted frame is used.
Fallback does not guarantee a different or prettier image.

After the job completes:
- Correction report displays accepted edits, unchanged targets, FLUX calls,
  and before/after mean score and review pair counts from the same analysis scope.
- Before / After Playback compares two output projects at 24 FPS from paired
  PNG streams. Play from frame jumps to a selected target. No MP4 encoding.
- View recheck opens the Consistency page for the corrected project.
  The full analyzed scope is automatically rechecked after repairs (without
  writing diagnostic PNGs to save space); Run analysis can re-run with diagnostics.

The table's per-frame local before/after score is the worst available adjacent
pair score at the time that target was processed. This can differ from the
final aggregate because adjacent targets can be corrected afterwards. A local
status "improved" means accepted but still below threshold; "review" means
unchanged below threshold; "uncertain" means insufficient evidence.
The frame correction stage does not implement adaptive keyframe generation
for the original ungenerated frames. It only repairs an already generated
baseline. That is a separate optimization.

## CLI examples

CPU-only, all review targets from existing completed report:

    ./run_bash.sh correction \
        /mnt/d/image_gen/input_image/video_1 \
        /mnt/d/image_gen/output_image/video_1 \
        /mnt/d/image_gen/output_image/video_1_corrected \
        all 0 0

Single target with a maximum of one FLUX fallback call:

    ./run_bash.sh correction \
        /mnt/d/image_gen/input_image/video_1 \
        /mnt/d/image_gen/output_image/video_1 \
        /mnt/d/image_gen/output_image/video_1_corrected_single \
        frame_00000023.png 1 1

CLI syntax:
    correction INPUT_DIR BASELINE_DIR NEW_OUTPUT_DIR [all|FRAME_NAME] [MAX_REPAIRS] [MAX_FLUX_CALLS] [PROMPT]

CLI default max repairs = 24; zero means all Review rows. One alternate FLUX
generation attempt at most per target. Max total FLUX calls default zero.

The destination must not exist. Choose another name for retries. Existing
baseline/input frames are never deleted or replaced. All matched PNGs are
copied byte-for-byte first (not hardlinked, so this requires extra disk space).
Missing generated frames are not invented. Cancellation may leave a partial
output and report with complete=false. Use a fresh name for a new run.
Do not run CLI writing/modifying the same projects concurrently.

## Algorithm and limitations

- For every Review pair, target the later frame. Never cross a scene cut
  or use a nonconsecutive frame. Recompute baseline local consistency using
  the current corrected neighbors instead of blindly trusting old scores.
- Compute original photo optical flow from each available neighbor toward
  the target. Use the original forward/backward mask plus source prediction
  residual <= 0.08 as a confidence gate, erode the mask, warp the corresponding
  full-resolution cartoon via scaled flow, preserve current pixels outside
  supported areas. Try 65% and 100% motion blend per available neighbor.
- Recompute both adjacent temporal pair scores for each candidate. Reject
  uncertain scores, candidates with normalized image change > 0.10,
  those that turn an existing pass into review, or whose worst and average
  score do not improve by >= 0.5. Each side may lose at most 0.05 points
  (numerical tolerance).
- If still below threshold and allowed, propose a new entire-frame FLUX
  generation at the baseline output long edge, without overwriting the
  generated frame. Original batch generation remains fixed seed 42.
  Reject size mismatch or candidate that fails the same guards.
- If accepted, write a PNG atomically into the new corrected project.
  Recheck the entire originally analyzed scope after processing all targets.

Confidence gating, thresholds, and blending weights are conservative V1
heuristics. The score does not prove identity preservation, semantic
correctness, aesthetic quality or temporal accuracy. Motion transfer assumes
the stylized frame geometry approximately aligns with the source. Occlusion,
fast motion, faces and hands can remain imperfect; a healthy score may
mask local defects, and a poor score can reflect legitimate motion.
Do not treat improved score as proof the playback is better. Inspect visually.
Source/baseline report validity is checked by inventory and scene rows but
not by content hashes, so rerun baseline analysis after changing any frames.
No inpainting or separate learned video model is introduced.

## Reports

    output_image/video_1_corrected/.correction/report.json
    output_image/video_1_corrected/.consistency/video_1/report.json

    curl 'http://localhost:8080/api/corrections/video_1_corrected?offset=0&limit=25'

The report is updated atomically; phase: copying, correcting, rechecking,
complete or failed. Cancellation can leave the last partial phase. CPU copy,
local candidates, optional GPU calls and final recheck are real worker jobs.

## Verification

The Vue production build passed and browser tests exercise mock API
submission from a Review row, report polling, before/after matched playback
and recheck navigation. The native C++ PipelineManager compiled and ran a
mock correction worker with progress parsing and rejection of an existing
destination. main.cpp syntax-check passed.

The execution environment lacks OpenCV development, nlohmann/json, httplib,
and stable-diffusion development headers, so the new algorithm, native HTTP
routes, FLUX fallback and actual quality improvement have not been compiled
or executed here. Run the synthetic test after your WSL build:

    python3 tests/test_correction.py build/image_generation_cpp

It generates four synthetic frames with one added shift, runs consistency
and correction with zero FLUX calls, asserts improved score, checks byte-exact
preservation of baseline/input and unchanged non-targets, and checks that an
existing destination cannot be overwritten. The synthetic test is included
for validation, but has not been run here against the native engine.
