# Character Geometry Stabilization

Independent C++ post-processing feature for reducing artificial scale and position
changes between stylized frames. It uses an existing generated baseline, requires
original frames and scenes.csv, and never invokes FLUX or changes the baseline.

## Architecture

- CPU Keypoint R-CNN (torchvision COCO_V1) estimates person boxes and 17 joints on
  original and generated frames. The existing motion virtualenv and worker
  transport are reused; no new pip packages are needed. The new checkpoint is
  approximately 226 MB and is downloaded only by install_library.sh if missing
  or invalid. Actual pose inference runs on CPU, not VRAM.
- Mutual assignment with ambiguity rejection associates source characters with
  nearby source detections and generated detections. Tracks restart on scene
  cuts, gaps, and uncertain assignment. No biometric identification or face
  recognition is performed.
- Robust median of corresponding visible face/shoulder/torso joint distances
  estimates the generated/source scale ratio. A scene-local reference window
  uses at least three observations of the same track. Relative geometry is
  normalized to the source so real source zoom/motion is not simply frozen.
- Candidate local similarity transforms are bounded. A contour-preserving warp
  is limited to the eroded intersection of the cartoon foreground and source
  support, excluding other detected people. Its inverse displacement tapers to
  identity at the boundary. It cannot shrink the outer silhouette.
- Optional silhouette correction requires an isolated full foreground component,
  source-supported expansion, and no overlap with other protected people.
  Shrink/shift that reveals background requires a nearby matching illustrated
  clean plate: source and cartoon segmentation, static original color agreement,
  and agreement in surrounding artwork are checked. No real-photo pixels are
  pasted into the cartoon. Sprite-only interpolation avoids old backdrop bleed.
  If those checks fail, only the conservative interior warp is attempted.
- Re-estimate pose on the candidate. All proposed corrections must improve
  source-relative geometry; changes in other matched people or person count
  veto the candidate. Each changed region must also pass a source-flow-based
  adjacent temporal residual check with reliable support. Otherwise the
  original generated PNG is copied byte-for-byte.
- Preserve all pixels outside approved local supports. Run the existing
  temporal consistency report after saving the preview. No existing project or
  feature is overwritten.

These are conservative heuristics, not a guarantee of visual accuracy. Pose and
semantic masks can be unreliable on drawings, profiles, occlusion or tiny
subjects; the system can intentionally reject all corrections when it lacks
evidence. Overlapping characters and hidden background are not reconstructed.
Even accepted local warps can contain artifacts; inspect playback and use Local
Region Correction where needed. CPU pose analysis (two model calls per matched
frame, plus candidate verification) can be slow; no new FLUX calls are made.

## Run

After pulling, stop the old server and run:

```bash
bash install_library.sh
./build_bash.sh
./run_bash.sh serve
```

Open **Character geometry** in the sidebar. Select the original video project
and your best existing foreground/background or locally corrected baseline.
Use a new output name. Start with 24 frames, analysis edge 640, person
confidence 65%, minimum drift 4%, maximum scale change 15%, reference window 4
frames on each side, and silhouette correction enabled.

The report contains track boxes, source-relative scale, reference ratio,
proposed transform, accepted post-inference geometry errors, changed pixel
fraction, temporal residual delta, and rejection reasons. Review frames are
not deleted; corrected frames with other unresolved people remain marked for
review. Playback compares baseline against the new output; compare scores
only with identical analysis settings and frame pairs.

CLI:

```bash
./run_bash.sh geometry /mnt/d/image_gen/input_image/video_1 \
    /mnt/d/image_gen/output_image/video_1_segmented \
    /mnt/d/image_gen/output_image/video_1_segmented_geometry \
    24 640 0.65 0.04 0.15 4 1
```

Max frames 0 means all matched generated frames. Output contains the selected
matched frames only. Changing the baseline requires a new output directory.

## Tests

```bash
g++ -std=c++23 -Icore tests/test_character_geometry_policy.cpp \
    core/CharacterGeometryPolicy.cpp -o /tmp/test_geometry_policy
/tmp/test_geometry_policy

g++ -std=c++23 -pthread -Icore tests/test_pose_worker.cpp \
    core/PoseWorker.cpp core/RaftWorker.cpp core/MotionWorkerProcess.cpp -o /tmp/test_pose_worker
IMAGE_ENGINE_PROJECT_ROOT="$PWD" IMAGE_ENGINE_RAFT_PYTHON="$(command -v python3)" \
IMAGE_ENGINE_POSE_SCRIPT="$PWD/tests/mock_pose_worker.py" /tmp/test_pose_worker

g++ -std=c++23 -Icore tests/test_character_geometry_warp.cpp \
    core/CharacterGeometryWarp.cpp $(pkg-config --cflags --libs opencv4) -o /tmp/test_geometry_warp
/tmp/test_geometry_warp
```

The final test needs native OpenCV development headers. The pose protocol test
uses a mock, not a pretrained model. Benchmark actual scenes before claiming
a percentage improvement.
