# Common generation settings

The batch, keyframe propagation, adaptive keyframe, foreground/background,
character geometry, frame correction, and local region correction panels share
one recognizable blue-green settings block. Long edge, sampling steps, and
cooling preferences are remembered across panels and browser reloads. The
inclusive first/last frame range is separate for each feature/source; frame
numbers refer to the original source and are never renumbered. A new generation
range starts from its first frame (even in the middle of an existing scene).
Correction projects preserve unchanged baseline frames; a local repair must
have all approved regions inside the selected range. Geometry and correction
use the existing baseline resolution, and sampling steps are inactive when
there is no FLUX generation. Reused first anchors establish the output size.
Analysis-only tools such as consistency checking keep their own settings.

## Scheduled cooling breaks

Set **Rest every (frames)** to 100 and **Rest duration (minutes)** to 5 to
pause for five minutes between every 100 completed work frames. Set frames to
0 to turn off scheduled cooling (the default). The setting is captured when
submitting a job; changing it does not modify a job already running/queued.
The selected job remains active during a break, blocking the sequential queue.
The UI shows a countdown; cancellation still terminates the worker. Processing
resumes automatically after the timer. Breaks never interrupt in-progress
sampling and are not inserted after the final work frame. Batch counts actual
generated frames, propagation counts produced frames, corrections count repair
targets, and geometry counts both pose-analysis and stabilization work frames.
Model/AI workers held between frames are released during breaks and restarted
when needed. Final consistency analysis is not subject to the schedule.

These are timed breaks, not a temperature sensor or a thermal safety guarantee.
Monitor CPU/GPU temperatures and ensure adequate cooling before unattended jobs.

For CLI generation/repair, the equivalent optional settings are:

```bash
export SD_FIRST_FRAME=0 SD_LAST_FRAME=199
export SD_COOLDOWN_EVERY_FRAMES=100 SD_COOLDOWN_SECONDS=300
export SD_SAMPLING_STEPS=8
# Run the existing generation command.
```

Omit both range variables to retain existing CLI range/max-frames behavior.
No additional packages or libraries are required.

## Regression test (no GPU required)

```bash
g++ -std=c++23 -O2 -pthread -Icore -Iserver_app \
  tests/test_generation_cooldown.cpp server_app/PipelineManager.cpp \
  core/CharacterGeometryPolicy.cpp -o /tmp/test_generation_cooldown
/tmp/test_generation_cooldown "$(mktemp -d)"
```

## Continue an existing propagation project

Generate into a new folder by default, or select the same output folder in
Keyframe propagation, Adaptive keyframes, or Foreground/background. Set an
explicit inclusive frame range. The worker atomically replaces the PNGs in
that range, leaving all other PNGs unchanged (including after cancellation).
The same generation feature, source project and existing long edge are required;
the source/donor folder cannot be the output. Every selected range still begins
with an anchor, so continuity at the join should be visually reviewed.
Each output has a single report.json: rows are keyed by frame index, sorted,
and overwritten only after a replacement frame is saved. All project counters
are derived from the current rows, not added across repeated generations.
The live job progress and FLUX budget still apply only to that job. Frame
processing time sums the work on the current frames, excluding cooldown
breaks, recheck, and work discarded by overwrites. Consistency is recomputed
across the entire matched project; previous consistency results are invalidated
when generation begins. The report is checkpointed after each completed frame.
Legacy split reports are merged on read and rewritten automatically on the
next generation. Exact per-frame timing and inference counts that were never
recorded are reported as unavailable, not estimated.

Report merge regression (requires only the existing installed JSON header, no
GPU or OpenCV):

```bash
g++ -std=c++23 -O2 -Icore -Ithird_party/install/include \
    tests/test_propagation_report.cpp -o /tmp/test_propagation_report
/tmp/test_propagation_report
```
