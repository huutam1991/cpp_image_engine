# Frame Correction Engine

Adds the `correct` C++ command and a **Frame correction** Vue dashboard tab.

## Workflow
1. Run scene detection, batch generation, and **complete** consistency analysis for the original project.
2. Open **Frame correction**, choose original source and generated project.
3. Select **Auto Fix All** or a specific `Review` frame; optionally enable FLUX fallback.
4. The worker copies original PNG frames into `<output>_corrected`, applies source-motion warping from the preceding generated frame, and checks all eligible adjacent pairs using the existing ConsistencyEvaluator.
5. A candidate is accepted only if mean heuristic score improves by at least `min_gain` AND no adjacent score decreases by more than 1 point. Otherwise the original frame is restored. FLUX fallback is attempted only when enabled and motion compensation was rejected.
6. The dashboard provides synchronized 24 FPS before/after playback, a correction report, and **Recheck Consistency** to run a fresh analysis on corrected frames.

## CLI
```bash
./image_generation_cpp correct /mnt/d/image_gen/input_image/video_1 /mnt/d/image_gen/output_image/video_1 /mnt/d/image_gen/output_image/video_1_corrected all 0 640 0.5
```

Arguments: `correct SOURCE ORIGINAL CORRECTED [FRAME|all] [FLUX_0_OR_1] [ANALYSIS_EDGE] [MIN_GAIN]`.

Output: `output_image/video_1_corrected/frame_*.png` and `correction_report.json`.

## Notes and limitations
- This is a **conservative, heuristic** repair pipeline, not guaranteed visual improvement. Review the playback yourself.
- FLUX regeneration uses the existing `BatchImageGenerator::generate_single` prompt and source frame. It may alter identity or style and is always subject to the same quality gate.
- Existing analysis reports are left intact; use Recheck Consistency for a new report on the corrected project.
- Review targets must appear in the latest completed consistency report. Scene-cut pairs are excluded by that report.
- Frame playback currently loads up to 200 frames in the dashboard. For larger projects add paginated fetching.
- C++ compilation requires the project's installed OpenCV, stable-diffusion, httplib, JSON and spdlog dependencies. The archive does not contain third-party binaries.
