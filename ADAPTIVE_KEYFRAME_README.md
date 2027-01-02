# Adaptive Keyframe Generation

An independent CLI/API stage and dashboard menu for creating new FLUX anchors when an existing anchor can no longer represent motion reliably. No new dependencies. Legacy Keyframe propagation (Farneback, RAFT, RAFT + EbSynth) remains available.

## Run

Stop the server, pull the commit and rebuild C++:

```bash
git pull
./build_bash.sh
./run_bash.sh serve
```

The committed Vue dist already contains the Adaptive keyframes menu. Open it and use a new output directory (recommended), or select an existing output from this feature and an explicit first/last frame range to continue generation. Existing frames within the selected range are replaced; other frames remain untouched. Match the original source project and existing output resolution. The first frame of each selected range starts a new anchor, and consistency is rechecked over all matched frames. One fixed-width CSV project report reserves a row per source frame and replaces only selected rows. Disjoint ranges can be generated concurrently on a shared filesystem; see [Distributed generation](DISTRIBUTED_GENERATION_README.md). Only live job budget and progress are range-specific.

Suggested first experiment: 24 frames, RAFT, fresh scene anchors, 1024 new anchor long edge, 640 analysis edge, 93% coverage threshold, 8 maximum new FLUX calls, 3/8 min/max anchor gap, 12% local risk threshold, 6 px motion threshold, preserve background enabled. A donor project can optionally reuse existing scene-start anchors instead; interior refreshes always generate a new FLUX keyframe.

Equivalent CLI:

```bash
./run_bash.sh adaptive \
    /mnt/d/image_gen/input_image/video_1 - \
    /mnt/d/image_gen/output_image/video_1_adaptive \
    24 1024 640 0.93 8 "" raft 3 8 0.12 6 1
```

The last arguments are min gap, max gap, local threshold (fraction), displacement (pixels normalized to a 640px analysis long edge), preserve background (0/1). RAFT and Farneback are supported. EbSynth is deliberately disabled for this feature so the additional FLUX anchors replace unreliable moving regions rather than patch-synthesizing the previous anchor.

## Decision and rendering

- Reserve FLUX budget for all missing mandatory scene-start anchors before any interior refresh.
- Evaluate source-motion warp risk in overlapping local tiles, not just global coverage. Trigger on local invalid/uncertain motion, locally large displacement, low anchor coverage or maximum anchor age when the source changes.
- Enforce the minimum gap and hard FLUX limit. Exact duplicates are normally reused (unless a previously deferred risky warp still needs repair).
- At a refresh, stop the RAFT worker before calling FLUX. Generate the current original frame at the anchor resolution. Use the newly generated cartoon in dynamic regions; only copy conservative, eroded source-verified static regions from the previous warped cartoon when background preservation is enabled. No crossfade of moving contours. Use the result as the next anchor.
- Report exact anchor indices, refresh reasons, local risk/motion, budget-limited and deferred frames, retained background and consistency recheck. By default outputs are saved in a new project; explicit ranges can continue an existing compatible project.

Compare synchronized playback against the old propagated output, especially faces/hands near frames 18–23. The heuristic consistency score is not an accuracy percentage. Review new anchors and remaining flagged frames. A new FLUX anchor may independently change geometry, style or colors, and a local composite can have a seam; this does not guarantee removal of all ghosting or flicker. For a difficult clip, reduce the min/max gaps and increase the budget (more FLUX calls); compare with background preservation disabled if you suspect an old contour is being retained.

## Policy test (no GPU dependencies)

```bash
g++ -std=c++23 -Icore tests/test_adaptive_keyframe_policy.cpp core/AdaptiveKeyframePolicy.cpp -o /tmp/adaptive_policy_test
/tmp/adaptive_policy_test
```
