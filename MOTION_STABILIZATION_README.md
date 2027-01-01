# Optical Flow Motion Stabilization (C++ / Vue)

This is an **additional** pipeline stage. Existing FLUX and FrameCorrectionEngine code remains intact.

## Build

```bash
./build_bash.sh
cd web_data/vuejs_ui && npm install && npm run build
```

Restart the C++ server after building. In the **Frame correction** dashboard, choose the generated project, set smoothing radius (default 3), strength (default 0.85), and click **Stabilize All Frames**. Tick **Show stabilized instead of corrected** in the playback panel to compare.

Standalone C++ CLI:

```bash
./build/image_generation_cpp stabilize /mnt/d/image_gen/output_image/video_1 /mnt/d/image_gen/output_image/video_1_stabilized 640 3 0.85
```

The binary path may differ depending on `build_bash.sh`.

Output: `output_image/video_1_stabilized/frame_XXXXXXXX.png` plus `stabilization_report.json`. Recheck Consistency can target the stabilized sequence by ticking the playback checkbox.

## Algorithm

1. Dense Farneback optical flow at reduced resolution between every pair of frames.
2. Robust median flow estimates **global X/Y translation** (not independent actor motion).
3. Detect large discontinuities and reset trajectory at likely scene cuts.
4. Smooth camera trajectory over a symmetric radius within each shot.
5. Apply inverse trajectory correction via OpenCV `warpAffine` with reflected borders.
6. Preserve every original PNG and emit per-frame correction vectors in JSON.

**Limitations:** Global stabilization is intended for unwanted camera shake / global frame shifts. It cannot guarantee that animated characters stay aligned, cannot correct inconsistent faces or anatomy, and may reduce intentional pans. Motion magnitude is *not* a rigorous jitter score. A larger radius or strength can over-stabilize. Compare visually at 24 FPS; consider starting with radius 3, strength 0.5 for scenes with intentional camera motion. This implementation is not a learned per-object motion synthesizer.
