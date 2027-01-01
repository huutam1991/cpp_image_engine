# Image Engine Dashboard

Vue 3 + Vite. The existing C++ HTTP server serves `dist/` and handles REST API requests.

## Run the prebuilt UI

1. Copy/extract this folder to `cpp_image_engine/web_data/vuejs_ui`.
2. Stop any running Image Engine server (Ctrl+C in its terminal, after jobs finish).
3. From the C++ project root: `./run_bash.sh serve 8080`.
4. Open `http://localhost:8080`. The API `/api/health` should now report `frontend_ready: true`.

No npm/Node process is needed to serve the prebuilt UI. The C++ server registers the static mount at startup, so restart it after adding the initial dist.

## Rebuild after changing Vue source

From the project root:

```bash
cd web_data/vuejs_ui
npm ci
npm run build
```

Or run `bash web_data/vuejs_ui/build_frontend.sh` from the root. This helper also finds the project-local Node/npm fallback from the updated installer.

Node.js 22.12+ recommended (the user's 22.24.0 is suitable). If the installer had to download the local Node/npm bundle, set this PATH from the project root before running commands in a new shell:

```bash
export PATH="$PWD/third_party/nodejs/bin:$PATH"
```

Commit the Vue source, lockfile, and `dist/`; exclude `node_modules/`. If the root .gitignore excludes dist, add an exception for `web_data/vuejs_ui/dist/` or explicitly stage it.

## Development

Start the C++ server on port 8080, then in this directory run `npm run dev` and open `http://localhost:5173`. Vite proxies REST calls to the backend; it does not replace the C++ HTTP server. Use `IMAGE_ENGINE_API=http://127.0.0.1:OTHER_PORT npm run dev` if your backend port differs.

## Available functions

- Download a video-only YouTube stream (for videos you have permission to process).
- Extract original-resolution PNG frames, default 24 FPS.
- Detect scenes (default threshold 0.15).
- Batch-generate images (default 24 frames, 1024-pixel long edge, C++ default prompt).
- Queue and cancel jobs, poll status and engine logs every two seconds.
- Compare matching original/generated frames, paginate thumbnails, jump from scene manifest entries.

TemporalConsistencyEngine and VideoAssembler are not implemented in the existing backend; the dashboard does not pretend to run them. All GPU work stays in C++.

Job history is held in memory by the C++ server; restarting it clears jobs, not workspace files. Do not stop the server during an active job unless you intend to cancel it.
