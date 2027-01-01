# Keyframe propagation update

Adds a separate C++ generation path to the existing cpp_image_engine C++/Vue dashboard. It does not overwrite original frames, prior output projects, correction modules or the existing stabilization dashboard.

## Install

From the repository root (stop the server first):

    unzip -o keyframe_propagation_update.zip
    python3 apply_keyframe_update.py
    ./build_bash.sh
    (cd web_data/vuejs_ui && npm run build)
    ./run_bash.sh serve

The merge script backs up modified existing sources in .keyframe_update_backup/. It refuses unfamiliar source anchors before editing any existing files. Existing CMake uses source globs and already links OpenCV video/imgproc/imgcodecs; no new libraries or AI downloads are needed. If Vue dependencies aren't installed, run npm ci in web_data/vuejs_ui before the build.

## First test (no new FLUX calls)

Dashboard → **Keyframe propagation**:

- Original project: video_1
- Reuse FLUX keyframes: video_1
- New output: video_1_propagated (must not exist)
- Max frames: 24
- Motion analysis edge: 640
- Coverage threshold: 93
- Max new FLUX calls: 0

Select a baseline with the same source and matching geometry. This test reads only frame_00000000.png from the baseline; the first 24 source frames are in scene 0. Expected: 1 reused keyframe, 23 propagated frames, 0 new FLUX calls. Use Compare playback after completion. Inspect the report, then View consistency & correction. The original batch and the new propagation output stay separate.

Equivalent CLI:

    ./run_bash.sh propagate \
        /mnt/d/image_gen/input_image/video_1 \
        /mnt/d/image_gen/output_image/video_1 \
        /mnt/d/image_gen/output_image/video_1_propagated \
        24 1024 640 0.93 0

CLI signature:
    propagate INPUT KEYFRAME_DIR_OR_DASH NEW_OUTPUT [MAX_FRAMES=24] [LONG_EDGE=1024] [ANALYSIS_EDGE=640] [MIN_COVERAGE=.93] [MAX_FLUX_CALLS=0] [PROMPT]

For a new anchor, supply - instead of the keyframe directory and budget at least 1 call per scene. With a reused anchor, output dimensions are copied from the anchor; long edge applies only to new FLUX anchors. All anchors must have the same render dimensions. Use long edge 1920 and a matching HD anchor project if desired; if the reused HD anchor has 1920x1088, output stays 1920x1088. Use a new output name for every run.

## How it works

- Each scene starts with a fixed AI illustration, reused or newly generated with the existing FLUX generator.
- Compute bidirectional source optical flow directly from scene anchor to current input. Estimate dominant translation from textured, consistent source points. Where the source appearance and dense flow agree, lock the illustrated background to that translation (including zero for static background). Actual camera movement is preserved.
- Warp the original illustrated anchor at render resolution using scaled source displacement, rather than chaining warped frames. This avoids repeated image distortion/resampling in reliable regions.
- Fill gaps only from verified previous-frame history where source flow, appearance and prior confidence support it. Exact duplicates keep the previous output. Unresolved regions use an approximate bounded warp, remain untrusted, and are reviewed; the engine does not synthesize new objects there.
- Recheck temporal consistency, skipping scene cuts, using the existing evaluator. Use the existing correction dashboard for flagged pairs if needed. If using the correction module's FLUX fallback, provide the original prompt explicitly (also recorded in the propagation report). No automatic independent AI regeneration within a scene in this version: it could reintroduce the jitter being removed.

Reports: output/.propagation/report.json and output/.consistency/<input_project>/report.json. Coverage is only a heuristic fraction of pixels deemed reliable; not a guarantee of true scene geometry or aesthetic quality. Warping assumes approximate spatial correspondence between source and illustration; new content, occlusions, large pose changes and long scenes can still distort. Source motion under the analysis resolution may be lost. Rapid changes and cuts should be inspected. Choose the first short scene for validation before processing a whole video. FLUX budgets are validated before the new output is created.

## Verification

The merge was exercised on the existing source snapshot, CLI/queue source syntax checked with g++, Vue production build and mock API before/after playback tested. Real C++ optical flow/FLUX execution cannot be tested in the delivery environment (missing OpenCV development headers and model/GPU). Run the included regression on your compiled engine:

    python3 tests/test_propagation.py

The test creates temporary synthetic input/baseline PNGs with two scenes, moving foreground and intentionally jittery baseline frames; checks no FLUX calls, unchanged stationary frames, separate scene anchors, resolution, and source/baseline immutability. Run your actual 24-frame comparison next.
