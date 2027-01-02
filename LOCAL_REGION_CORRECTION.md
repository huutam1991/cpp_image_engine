# Local Region Correction

Standalone C++ feature and dashboard tab. Existing Adaptive Keyframes, Consistency and Frame Correction are unchanged. No additional packages are required.

## Workflow

1. Select the original input project and the illustrated baseline (e.g. `video_1_adaptive_4`).
2. Scan regions (0 frames = all, max 50,000; analysis edge 640 by default).
3. Review red rectangles, approve individual suggestions or all suggestions (up to 128 per job). Select any matched frame and draw a rectangle on the baseline image to repair missed defects. Edit pixel bounds or remove approvals in the list.
4. Choose an independently generated FLUX donor project with matching frame names and resolution (e.g. `video_1`). Set the new FLUX budget to 0 for reuse only. If donor frames are unavailable, explicitly allow new calls; the existing model renders a donor internally, then only the approved regions enter the output.
5. Click Fix selected regions, approve the job, and review the new preview project. Compare still frames or synchronized playback. Run Full consistency check to analyze the entire preview sequence if desired. Never use a flagged preview without reviewing it.

The scanner uses source-driven bidirectional Farneback optical flow, extra color residuals and local motion disagreement. Connected components are padded to suggest regions. It does not recognize anatomy or guarantee detection of persistent distortion. Both neighbors are considered where available; scene cuts and missing adjacent frames are excluded. Risk is a heuristic, not probability.

The repair keeps the baseline read-only, copies all generated PNGs into a new project, and changes only approved rectangles. A small integer translation is permitted when surrounding donor context is substantially better aligned. Feather width is 1–5 pixels **inside** the rectangle. Include a little healthy context around the actual defect. The interior uses the donor directly, not a weighted overlap of old and new limbs. No inference is performed for existing donors. Cached donor frames must match the baseline dimensions.

After all approved patches have been written, the worker measures before/after local source-motion warp residuals and local motion-vector error against final adjacent frames. Low support is uncertain; substantial regression triggers review. The new project is a **preview**, including flagged patches, not an automatic replacement. Optical flow cannot guarantee absence of ghosting, anatomy errors or flicker. If a preview is not satisfactory, adjust regions or choose a better donor and create another project. No original frame is overwritten.

Reports:
- Baseline `.local_regions/SOURCE_PROJECT/report.json` (read-only scan results)
- Preview `.local_correction/report.json` (local validation)
- The job monitor shows scan/repair progress. Cancelled or failed repairs may leave an incomplete new output directory without a complete report; use a new name for retry.

## CLI

```bash
./run_bash.sh local_scan /mnt/d/image_gen/input_image/video_1 /mnt/d/image_gen/output_image/video_1_adaptive_4 24 640 0.10
# Example pixel rectangle only; inspect your actual image to set coordinates.
./run_bash.sh local_repair /mnt/d/image_gen/input_image/video_1 /mnt/d/image_gen/output_image/video_1_adaptive_4 /mnt/d/image_gen/output_image/video_1 /mnt/d/image_gen/output_image/video_1_adaptive_4_local 640 0 "" frame_00000022.png 752 332 100 100
```

CLI couples frame filename with x, y, width, height. Additional groups of five arguments approve additional rectangles. Use `-` for no donor; new FLUX budget must cover missing donor frames.

Run the patch invariant test on a machine with the existing OpenCV development headers:

```bash
g++-14 -std=c++23 -Icore tests/test_local_region_patch.cpp core/LocalRegionPatch.cpp $(pkg-config --cflags --libs opencv4) -o /tmp/test_local_region_patch
/tmp/test_local_region_patch
```

After building the engine, the synthetic CPU-only integration test covers scan, donor reuse, local improvement, original file preservation and rejected invalid requests:

```bash
python3 tests/test_local_region_correction.py ./image_generation_cpp
```
