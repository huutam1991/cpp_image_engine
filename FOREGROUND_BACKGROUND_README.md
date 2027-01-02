# Foreground / Background Segmentation

Independent dashboard feature; new projects are recommended, but explicit ranges can continue a compatible existing output.
The `segmentation` stage shares the proven adaptive scheduler and propagation code,
but adds CPU semantic masks, a separate camera-only background warp, and layer-aware
confidence checks.

## How it works

1. LR-ASPP MobileNetV3 (torchvision) predicts foreground on each original frame
   at a long edge of at most 640. It also predicts the rendered silhouette.
   Person and common movable VOC classes are protected; source motion still
   checks other objects. The union of the source and rendered masks is dilated
   to account for stylized contours.
2. RAFT-Small (or Farneback) estimates source motion. Camera translation uses
   only reliable background samples. Valid background pixels come from a
   camera-only warp, not a dense warp of nearby moving people.
3. Semantic mismatches invalidate correspondences across occlusion boundaries;
   previous reliable history can fill holes. When risk rises, the existing
   adaptive policy refreshes an anchor. If enabled, an available matching
   same-frame illustrated donor is used before spending a new FLUX call.
   The fresh silhouette vetoes background preservation around moving objects.
4. Outputs, per-frame mask previews and metrics are saved to the new project.
   The existing temporal consistency check runs automatically. Compare
   playback against an adaptive project and use Local Region Correction
   for any remaining visual errors.

This is semantic segmentation, not per-person instance tracking or a
complete reconstruction of hidden background. A mask can miss small hands,
faces or stylized contours. It cannot guarantee zero distortion, ghosting,
or flicker. Coverage and consistency scores are heuristic; they are not
visual accuracy. Use playback and matching consistency reports to measure
the actual improvement on your scenes.

## Install and first run

```bash
git pull
bash install_library.sh
./build_bash.sh
./run_bash.sh serve
```

The installer checks the existing RAFT Python environment and downloads the
LR-ASPP checkpoint only when missing/invalid. Segmentation inference runs on
CPU; the worker never downloads a model at runtime. RAFT still uses its
configured device and stops before FLUX calls.

In the sidebar choose **Foreground / background**:
- Source: `video_1`
- FLUX donor project: `video_1` (a matching previously generated frame set)
- Max frames: 24
- Motion engine: RAFT-Small
- Max new FLUX calls: 0
- Analysis edge: 640
- Min/max anchor gap: 3/8
- Foreground confidence: 35%; silhouette guard: 8 px at edge 640
- Enable donor refresh and preservation of stable background.

Choose a new output project (recommended), or continue an existing layered output with the same source, resolution and explicit frame range. Only selected frame files and masks are replaced. One fixed-width CSV report updates rows by frame index and recalculates project totals. See [Distributed generation](DISTRIBUTED_GENERATION_README.md) for disjoint LAN workers. Reused scene starts and refreshes do not consume
the new FLUX budget, but were previously generated. All donor frames must
match source frame indices and resolution. A missing scene start requires
FLUX budget; a missing refresh donor with no budget can leave artifacts and
will be flagged for review. For a comparison without cached refreshes,
disable donor refresh and allocate a suitable FLUX budget.

For CLI usage:

```bash
./run_bash.sh segmentation /mnt/d/image_gen/input_image/video_1 \
    /mnt/d/image_gen/output_image/video_1 \
    /mnt/d/image_gen/output_image/video_1_segmented \
    24 1024 640 0.93 0 "" raft 3 8 0.12 6 1 0.35 8 1
```

The preview overlay shows green semantic foreground, amber protection margin,
and blue reliable background candidates. The actual retained-background
fraction is reported separately after each anchor refresh.

## Tests

Protocol-only tests (no model downloads or GPU required):

```bash
g++ -std=c++23 -pthread -Icore tests/test_segmentation_worker.cpp \
    core/SegmentationWorker.cpp core/RaftWorker.cpp core/MotionWorkerProcess.cpp \
    -o /tmp/test_segmentation_worker
IMAGE_ENGINE_PROJECT_ROOT="$PWD" IMAGE_ENGINE_RAFT_PYTHON="$(command -v python3)" \
IMAGE_ENGINE_SEGMENTATION_SCRIPT="$PWD/tests/mock_segmentation_worker.py" \
    /tmp/test_segmentation_worker
```

Synthetic native motion test (requires OpenCV development headers):

```bash
g++ -std=c++23 -Icore tests/test_layered_motion.cpp \
    core/MotionPropagationEngine.cpp core/OpticalFlowEngine.cpp \
    $(pkg-config --cflags --libs opencv4) -o /tmp/test_layered_motion
/tmp/test_layered_motion
```
