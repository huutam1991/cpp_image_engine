# Frame extraction FPS

In **Pipeline → Extract frames**, select an input video. The dashboard probes
the first video stream with ffprobe and proposes its average FPS (nominal FPS
if the average is unavailable). The exact reported fraction is displayed, so
NTSC values such as 24000/1001 are not rounded to 24.

- Leave the proposed value unchanged (or click **Use source FPS**) to preserve
  every decoded source frame at its original resolution.
- Enter a custom FPS (0.01–240, including decimal values) to resample with
  FFmpeg. Lower rates drop frames; higher rates may duplicate frames, not
  synthesize new motion.
- Newly extracted projects include a `.frame_rate` sidecar. Synced playback
  defaults to that rate; older projects without metadata retain the 24 FPS
  fallback and can be adjusted manually.
- Variable-frame-rate sources retain every decoded frame in source mode.
  Playback uses the reported average FPS, not individual source timestamps.

CLI examples (source mode is also the default when FPS is omitted):

```bash
./run_bash.sh extract /mnt/d/image_gen/input_video/video_1.mp4 /mnt/d/image_gen/input_image/video_1_native source
./run_bash.sh extract /mnt/d/image_gen/input_video/video_1.mp4 /mnt/d/image_gen/input_image/video_1_12fps 12
```

FFmpeg and ffprobe are provided by the existing FFmpeg installation. No new
dependencies are required. Run the synthetic-video C++ integration test with:

```bash
python3 tests/test_video_frame_extractor.py
```
