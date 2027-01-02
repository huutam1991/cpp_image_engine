# Generate images: explicit frame ranges

In **Pipeline → Generate images** choose an input project. The output selector
defaults to the input project's name. Select another existing output folder or
choose **Create new folder…** to type a new one.

The **First frame** and **Last frame (inclusive)** fields refer to the actual
zero-based source filenames. For example, 100–149 generates exactly 50 frames,
named `frame_00000100.png` through `frame_00000149.png`. The default is the first
24 frames (or fewer if the project is shorter); **All frames** selects the
whole source project.

Every selected frame is generated, even if its output already exists. An
existing PNG is replaced only after encoding the new PNG successfully.
Unselected frame files are untouched. Keep the same source and resolution
when filling or regenerating portions of an existing project. Different prompts
or resolutions can produce mixed results. Previous consistency/propagation
reports may no longer describe the edited images; rerun analysis when needed.
If the existing settings differ, the batch metadata records mixed settings
rather than claiming all images use one prompt. If a successful job replaces
all existing frame files, the new uniform batch settings are recorded.

The source must have a valid, contiguous frame sequence and scene manifest.
The range is validated against the actual input frames by the C++ worker.

## CLI

The existing `batch` command retains its skip-existing/resume behavior. The
explicit overwrite command is:

```bash
./run_bash.sh batch_range INPUT_DIR OUTPUT_DIR FIRST_FRAME LAST_FRAME LONG_EDGE
./run_bash.sh batch_range INPUT_DIR OUTPUT_DIR 100 149 1024 "Your prompt"
```

The dashboard submits the `batch` job with `first_frame` and `last_frame`
instead of `max_frames`; the server dispatches `batch_range`. Old clients
with only `max_frames` still use the original prefix/resume job.

CPU-only policy and queue integration test:

```bash
g++ -std=c++23 -pthread -Icore -Iserver_app tests/test_batch_range.cpp \
    core/BatchOutputPolicy.cpp core/CharacterGeometryPolicy.cpp \
    server_app/PipelineManager.cpp -o /tmp/batch_range_test
/tmp/batch_range_test "$(mktemp -d)"
```

No new dependencies are required.
