# Distributed generation using a shared directory

No extra server or package is required. Run the updated Image Engine independently
on each machine with its own GPU and point both workspaces at the same LAN
files. Supported generation stages: Adaptive keyframes, Keyframe propagation,
and Foreground/background, each using its own compatible output project.
Regular Batch generation remains exclusive per output; it cannot overwrite a
shared propagation project. Correction stages remain separate.

## Use

1. Update and rebuild **every machine** before sharing an output. Stop old
   engine versions; they do not participate in the protocol.
2. Mount the same writable SMB/CIFS or other shared filesystem on both machines.
   The mount must support server-side POSIX byte-range locks and coherent
   positional writes/renames. For Linux CIFS prefer `cache=none` and do not use
   `nobrl` or local-only locking. Do not use a cloud-sync/replicated folder.
   Use compatible shared permissions and synchronized clocks. A mapped drive
   layered through WSL/Windows is not assumed to provide remote locking;
   verify the mount before using parallel writers.
3. Use the same original project (including the same scenes.csv), feature,
   generation prompt, and output resolution. Do not re-extract or change
   the source while workers are running.
4. On machine A select a new output and e.g. frames 0–499. Machine B selects
   that exact output and frames 500–999. Each gets its own FLUX budget and
   cooling settings. The dashboard shows reservations, hardware, progress,
   cooling/offline state and any overlap; backend registration also rejects
   overlaps, including simultaneous submissions.
5. Wait for all workers to finish before running correction. The last worker
   runs the full matched-frame consistency check with an exclusive reservation.
   If no final check ran due to cancellation or offline reservations, release
   confirmed offline workers and use Consistency (all pairs) before correction.
   Do not start generation while another workflow is reading the same
   output/donor for repair.

Every selected range starts a new anchor. Choose scene boundaries where practical
to avoid a visible anchor transition when combining ranges.

## On disk

- `.adaptive/report.csv` (or `.propagation/report.csv`, `.segmentation/report.csv`):
  one fixed 2048-byte header and exactly one 2048-byte CSV record per original
  frame, initialized by the first worker under a short filesystem registration
  lock. Position is `(frame_index + 1) * 2048`. Writers use positional writes,
  not append or rewrite; a checksum rejects incomplete records. Empty records
  represent frames not yet reported. A replacement clears only the old slot
  immediately before replacing its PNG, then saves new metrics. If killed between
  those writes, regenerate that frame to restore its metrics.
- `report.json` in that feature folder: lightweight project metadata, source
  signature (scene manifest), dimensions, settings and consistency summary; no
  frame rows. Existing JSON reports are imported once and replaced by metadata.
  Historic missing per-frame measurements remain unknown.
- `.workers/<worker-id>.json`: individual reservation, hostname, CPU/GPU,
  range, generation settings, progress, and heartbeat updated every 5 seconds
  even during FLUX inference and cooling. Reservation IDs distinguish
  different processes even on the same machine.
- `.workers/control.lock` and `.workers/ranges.lock`: permanent empty coordination
  files, not backups. Only registration/final-check election use the short global
  gate. Frame reservations also take exclusive filesystem byte-range leases.
- Per-worker generation scratch is unique and removed on normal completion.

A stale heartbeat (>45 seconds) is **not** permission to overwrite. Stop the
old worker, then use Release offline reservation. The backend verifies its
filesystem lease is no longer held before releasing the status. Normal
completion removes the reservation; forced cancellation may leave an offline
reservation until manually released. Do not manually delete lock files while
any engine is running.

## Tests

Using the existing installed JSON header, no FLUX or OpenCV required:

```bash
g++ -std=c++23 -O2 -pthread -Icore -Ithird_party/install/include \
    tests/test_shared_generation.cpp core/SharedGeneration.cpp core/FixedFrameReport.cpp \
    -o /tmp/test_shared_generation
/tmp/test_shared_generation
```

The test launches two processes writing 500 records, checks simultaneous
registration, overlap rejection, heartbeat, overwrite and offline release.
Set `SD_SHARED_TEST_DIR` to a writable mounted share to test the local client's
filesystem behavior. A real two-host LAN test is still required to establish
the share's cross-client locking/coherency behavior. Start with short,
non-overlapping ranges on two actual hosts and deliberately attempt an overlap.
