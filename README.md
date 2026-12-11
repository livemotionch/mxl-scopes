# mxl-scopes

Video scopes for MXL: a media function that reads one MXL video flow and writes a waveform monitor (luma, YCbCr and RGB parades and overlays) or a vectorscope as an ordinary MXL video flow. The multiviewer or any other MXL function can show it, keyed over the picture if wanted. Operators also see it in a browser and on operator screens.

Part of [mxl-stack](https://github.com/LeeO86/mxl-stack), a collection of open-source MXL media functions with Docker Compose and Kubernetes examples.

![mxl-scopes: RGB parade of colour bars](docs/images/web-ui.png)

**Status: 1.4.0 (M0–M4).** Every stage-1 mode (luma waveform, YCbCr, RGB and yRGB parades, RGB and YCbCr overlays) and the vectorscope run end to end: MXL in, MXL out (with a key if wanted), NMOS, REST, metrics with the measurements, a web page with a snapshot; strip workers share the work over several cores. A WebRTC preview, a Vue UI and an operator-screen widget show it in the browser. Release notes: [docs/release-notes-1.4.0.md](docs/release-notes-1.4.0.md). CPU per mode: [docs/performance.md](docs/performance.md). What differs from the specification today is listed under "Deviations" in [IMPLEMENTATION_PLAN.md](IMPLEMENTATION_PLAN.md). Read [SPECIFICATION.md](SPECIFICATION.md) for the design.

## At a glance

- C++20, one process per scope, one video input per instance.
- Input `video/v210` (or `v210a`), BT.709, up to 3840×2160.
- Output `video/v210`, or `video/v210a` with a key for overlays, default 1920×1080 at the input rate.
- Modes: `luma`, `ycbcr-parade`, `rgb-parade`, `rgb-overlay`, `ycbcr-overlay`, `vectorscope` (from 1.3; live, the output flow id stays). Later: `luma-chroma`, HDR.
- Trace colours: green, white, amber, or `picture`: each point in the colour of the picture samples in it (luma waveform and vectorscope, from 1.3).
- Configurable update rate (`frame`, or 1–60 Hz) and reduced sampling, to save CPU.
- CPU engine with AVX-512, AVX2 and a scalar reference, bit-exact; a CUDA backend can be added later.
- NMOS IS-04/IS-05 with BCP-007-03; web UI and REST; `/livez`, `/readyz`, `/metrics`; the `scope` widget; WebRTC preview through the platform's preview contract.

## Ports

| Port | Setting | Default |
| --- | --- | --- |
| Web UI, REST, probes, metrics, widgets | `WEB_PORT` | 8170 |
| NMOS Node and Connection APIs | `NMOS_PORT` | 3322 (+1 reserved) |
| Built-in MediaMTX RTSP / WHEP / HLS / ICE (only without `PREVIEW_PUBLISH_URL`) | `MEDIAMTX_*_PORT` | 8574 / 8579 / 8578 / 8279 |

## Settings

Environment > `SCOPES_CONFIG_FILE` (flat JSON, else `<SCOPES_STATE_DIR>/config.json`) > defaults. All keys and their meaning: SPECIFICATION §8. 

| Key | Default | |
| --- | --- | --- |
| `SCOPES_MODE` | `luma` | `luma`, `ycbcr-parade`, `rgb-parade`, `yrgb-parade`, `rgb-overlay`, `ycbcr-overlay`, `vectorscope`, live (`luma-chroma` exits 78) |
| `SCOPES_LAYOUT`, `SCOPES_SPLIT_RATIO` | `single`, 67 | live; `split`: the mode on the left (luma for the vectorscope), the vectorscope on the right, the left part 50–80 % of the width |
| `SCOPES_UPDATE_RATE` | `25` | `frame` or 1–60 Hz, live; the overlays run at most every n-th input frame, at most 30 Hz (25 Hz from 50p) |
| `SCOPES_ACCUMULATE` | `latest` | `latest` or `all` (every frame between two updates), live |
| `SCOPES_LINE_STEP`, `SCOPES_PIXEL_STEP` | 1, 1 | live; 32-bit histogram cells when 16 bits would not hold an update (UHD on a small output, a parade, `all`) |
| `SCOPES_RANGE`, `SCOPES_GRATICULE_UNITS`, `SCOPES_GRATICULE_LEVEL` | `limited`, `mv`, 60 | live |
| `SCOPES_GRATICULE_WIDTH` | 1 | live; thickness of the graticule lines, 1–4 px (the traces are not lines and keep their size) |
| `SCOPES_INTENSITY`, `SCOPES_TRACE_MIN`, `SCOPES_TRACE_COLOR`, `SCOPES_CAPTION` | 100, 96, `green`, `true` | live; intensity 1–1000 % (at 100 % one sample hit is about half brightness; from 1.4 about 100–200 % suits most pictures, a setting raised for 1.3 should be lowered); the trace colour (`green`, `white`, `amber`, `picture`) applies to `luma` and `vectorscope` (the parades and the overlays colour each component) |
| `SCOPES_AFTERGLOW_MS` | 160 | live, 0–2000: a trace fades to half in this time, like a phosphor; 0 shows each update on its own |
| `SCOPES_VECTOR_ZOOM` | 1 | `1`, `2` or `5`, live: the vectorscope zoomed around its centre (shown as "2×") |
| `SCOPES_OUTPUT_FORMAT`, `SCOPES_OUTPUT_RATE` | `1920x1080`, `input` | live with a new output flow id (`PUT /api/v1/config`; `input` follows the routed flow) |
| `SCOPES_OUTPUT_KEY`, `SCOPES_BG_ALPHA` | `false`, 0 | `true`: `video/v210a`, the scope over a picture in a multiviewer (key: background `SCOPES_BG_ALPHA`, trace at its intensity, graticule at its level, texts opaque); the key live with a new output flow id, `SCOPES_BG_ALPHA` live |
| `SCOPES_HOLD_MS`, `SCOPES_INPUT_OFFSET_GRAINS` | 1000, 0 | live |
| `SCOPES_THREADS` | 1 | 1–8 at start: the renderer and `SCOPES_THREADS` − 1 strip workers share the analyse and trace steps (same picture for any count; `renderer.threads` in the status) |
| `SCOPES_SIMD` | `auto` | `auto`, `avx512`, `avx2`, `scalar` (`auto` = AVX2; AVX-512 only when set to `avx512`, it measured slower so far) |
| `SCOPES_PREVIEW_MODE`, `SCOPES_PREVIEW_FPS`, `SCOPES_PREVIEW_HEIGHT` | `webrtc`, 25, 540 | the WebRTC preview (H.264, x264; NVENC when a GPU has it) of the platform preview contract: `PREVIEW_PUBLISH_URL` set publishes `<PREVIEW_PATH_PREFIX>/scope` to a shared MediaMTX, empty runs the image's MediaMTX on the `MEDIAMTX_*` ports; `off` publishes nothing |
| `SCOPES_STATE_DIR` | `/config` | `config.json`, `routes.json`, `mediamtx.yml` (own preview mode) |
| `MXL_DOMAIN_SCAN_PATH`, `MXL_OUTPUT_DOMAIN_DIR`, `MXL_OUTPUT_DOMAIN_ID`, `MXL_HISTORY_DURATION_NS`, `MXL_CLEANUP_ON_EXIT` | `/Volumes/mxl`, `/Volumes/mxl/scopes-<id>`, UUIDv5 of the seed, 200 ms, `false` | |
| `NMOS_*`, `WEB_*`, `LOG_LEVEL`, `LOG_FORMAT`, `SHUTDOWN_TIMEOUT_S` | as the sibling functions | |

## API

| Path | |
| --- | --- |
| `GET /api/v1/info`, `/api/v1/status` (`/statusz`), `/api/v1/input`, `/api/v1/output` | state, SIMD level, ids, counters, the modes built; the output's plot and panels |
| `GET`, `PATCH /api/v1/scope` | display settings, live; 400 on an invalid value |
| `GET /api/v1/snapshot.png` | the latest scope picture |
| `GET /widgets`, `GET /widget/scope?controls=&measurements=&theme=dark\|light\|transparent` | the operator-screen widget: the scope picture (WebRTC, else HLS, else the snapshot), optionally the mode and update rate and one line of measurements; `frame-ancestors` from `WIDGET_FRAME_ANCESTORS` |
| `GET /api/v1/measurements` | luma min, max, mean and legal shares; chroma out of range; R′G′B′ out of gamut (per mode, null where the mode has no plane, all null in the vectorscope; also on the WebSocket and as metrics) |
| `GET /api/v1/events` | WebSocket, status and settings five times a second |
| `GET /api/v1/traces?profile=low\|high` | WebSocket (Livemotion build): the trace of each update as values for a browser that draws the scope itself, binary messages (below); only captured while someone listens |
| `GET`, `PUT /api/v1/config`; `GET /api/v1/config/export`, `POST /api/v1/config/import`, `GET /api/v1/config/env` | settings with their origin |
| `/livez`, `/readyz`, `/metrics` | probes; Prometheus, prefix `mxl_scopes_` |
| `GET /api/v1/handover`; `POST /api/v1/handover/freeze`, `/load`, `/release`, `/activate`, `/register`, `/abort` | updates without interruption (Livemotion build, below) |

### Web trace (Livemotion build)

`WS /api/v1/traces` sends, after each update (at most 25 a second; a client still receiving the last one skips the next), one binary message: `LMWT`, the header's length (u32 little endian), a JSON header, then the layers, zlib compressed together (`DecompressionStream("deflate")` in a browser).

- The header: `update`, `profile`, `state` (a state text such as `NO SIGNAL`: no layers then), `layout` and `split_ratio`, `graticule_units`, `range`, `graticule_level`, `graticule_width`, `trace_color`, and `scopes` (one, or two in the split layout: the mode's, then the vectorscope's). A scope: `mode`, `vector`, `zoom`, `width`, `height` (the layers' size), `columns` and `bins` (the histogram's before pooling), `layers` (`name`, `colour`), `panels` (`x`, `width`, `name`, `chroma`, `colour` at full intensity, the graticule `lines` with `code`, `label`, `style`).
- The layers, `width` × `height` bytes each, rows top first (code 1023, or the vectorscope's largest Cr, at the top; the vectorscope's columns are Cb, its centre the middle; one cell is `1200 / zoom / width` chroma codes): `intensity` (0–255: the display cells, §4.4, through the intensity table: the afterglow, the gap closing and the column weights included) for the panels side by side; the overlays one layer per plane (`plane0`–`plane2`, added in the layer's colour); with `trace_color` `picture` also `r`, `g`, `b`, the colour of each lit pixel at its brightest.
- `profile`: `low` up to 512 × 256 a panel, `high` up to 1024 × 512 (the brightest cell of each block). About 10 KB (low) or 40 KB (high) a message for a camera picture's luma waveform.
- Metrics: `mxl_scopes_web_trace_encode_seconds`, `mxl_scopes_web_trace_bytes_total{profile}`.

### Updates without interruption (Livemotion build)

A new version (or other settings) takes over a running scope without a missing output grain, with [mxl-handover](https://github.com/livemotionch/mxl-handover) (C++ header vendored in `third_party/mxl_handover/`, v0.3.0; its README has the contract and the calls).

- The new process starts with `LM_HANDOVER=standby`, the same `NMOS_SEED`, output domain and state directory, and ports of its own. Every scope holds a shared lock on `.mxl-handover.lock` in its state directory for its whole run (its presence). The new one is a standby while another process holds it, or (a version without the lock, 1.4.0-lm.2) writes any flow of its output domain; else it starts as usual. A running scope that writes no output flow yet (nothing routed, just started) still makes it a standby. A standby it opens nothing, reads nothing, does not start its NMOS node, does not save, publishes no preview, answers 503 (`Retry-After: 1`) to every request but a GET and the handover's.
- `POST /api/v1/handover/freeze` on the running scope refuses control from then on (REST 503, IS-05 PATCH 400) and answers the snapshot: the settings (`config.json`'s keys, and the live values of keys the environment sets with the environment's value), the receiver's route (its IS-05 connection) and the output flow (id and rate). Nothing in a scope moves, so a freeze is never `busy`.
- `POST /api/v1/handover/load` on the standby takes them over without writing a file. A live value whose key the new environment sets otherwise is dropped (a warning): the new environment wins. When this version would write another output flow (another format), it refuses the snapshot (422). Then it reads the input, opens the same output flow and draws every update without writing it; it is `ready` once its flow is open and it drew for three afterglow half-lives (at least 300 ms), so its afterglow matches the running one's.
- `release {at}` / `activate {at}`: the running scope writes the output grains below `at`, the standby those from `at`. The one that handed over leaves `config.json`, `routes.json` and the output domain alone at SIGTERM (also with `MXL_CLEANUP_ON_EXIT=true`) and deregisters; `POST /api/v1/handover/register` starts the new one's NMOS node (same ids, the route in its IS-05 active state).
- The afterglow (`SCOPES_AFTERGLOW_MS`) is the only state that builds up over updates. It is not handed over: the standby draws the same input from its load on, and the difference halves every `SCOPES_AFTERGLOW_MS` (with 160 ms under 1 % by the switch). Each process fades by its own clock, so with afterglow the pictures of the two are alike, not bit-identical; without it (and on a still picture) they are.

## Build

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release        # scopes-core, unit tests, benchmark
cmake --build build && ./build/unit-tests
./build/mxl-scopes-bench --rasters 1920x1080 --strips 64 --steps 1/1 --modes luma,rgb-parade   # engine time per update
```

With libmxl (and `-DSCOPES_WITH_NMOS=ON -DNMOS_CPP_DIR=...`) the build adds `mxl-scopes`, `mxl-scopes-writer` (test patterns), `mxl-scopes-sample` and `mxl-scopes-grab` (a hash of every grain of a flow); `mxl-scopes` needs the FFmpeg libraries (`libavcodec-dev libavformat-dev libavutil-dev`) for the preview, and builds the web UI (`web/`, Vue 3 and Vite, one embedded HTML file) with npm when npm is there, else embeds a `web/dist/index.html` built before. `docker/Dockerfile` builds everything at the pins (a Node stage for the UI, MediaMTX from its image).

## Lab run

The image `ghcr.io/leeo86/mxl-scopes` (`1.4.0`; `nightly-dev` from `main`) needs no GPU (NVENC is used for the preview when a GPU with it is passed in):

```sh
docker run --rm --name scopes --network host --cpuset-cpus 25 \
  -v /Volumes/mxl:/Volumes/mxl -v scopes-config:/config \
  -e NMOS_REGISTRY_ADDRESS=<registry ip> -e NMOS_HOST_ADDRESS=<host ip> \
  -e NMOS_SEED=lab-scopes-1 -e MXL_CLEANUP_ON_EXIT=true \
  ghcr.io/leeo86/mxl-scopes:1.4.0
```

Route the receiver "Scopes In Video" over IS-05, open `http://<host>:8170/`, and route the sender "Scopes Out Video" to a multiviewer tile. Without a controller, `mxl-scopes-writer --domain DIR --flow UUID --pattern bars75` (or `scene`, a colour picture) in the same image writes a test flow, and a `routes.json` in `/config` routes it at start.

## Deploy and monitor

- `deploy/k8s/deployment.yaml`: the Kubernetes example (pod network, probes, the MXL hostPath, `/config`, the shared preview; 500m CPU and 384Mi requested, 2 CPUs and 768Mi as limits).
- `deploy/grafana/mxl-scopes.json`: the Grafana dashboard (updates, late and missed grains, analyse and render time, input state, measurements, preview, CPU, memory), with provisioning and `deploy/prometheus/prometheus.yml`.
- `docker/docker-compose.demo.yaml`: a registry, a colour bar writer, the scope, Prometheus and Grafana on one machine.
- `/metrics` also has `process_cpu_seconds_total`, `process_resident_memory_bytes`, `process_start_time_seconds` and `process_open_fds`.

## Tests

- `./build/unit-tests`: the engine (SIMD = scalar byte for byte, threads, cell widths), measurements, key, preview plan and scaler, widgets, API, config, the handover (snapshot, settings taken over, freeze to register, standby by the presence lock or a written output flow).
- `tests/integration/scope.sh` and `tests/integration/preview.sh` (MediaMTX release binary): the process with MXL, NMOS, the output, the preview and the widget routes.
- `python3 tests/integration/handover.py build`: updates without interruption with two (to four) real processes on real MXL flows: every output grain across each switch read, none missing or invalid; a still picture bit-identical across the switch, a moving one only pictures the old process drew; settings, route, registration; an aborted handover; a standby next to a scope that writes no output flow yet, or next to a process that only holds the presence lock, and the running scope's output domain left alone when it stops.
- `tests/nmos/amwa.sh off build/mxl-scopes`: AMWA IS-04-01, IS-05-01, IS-05-02 and BCP-007-03-01 with an nmos-cpp registry (CI); every non-Pass result is listed with its reason in `tests/nmos/amwa-expected-off.json`.

## Exit codes

0 `--help`/`--version`, 75 a port or another startup failure, 78 invalid configuration, 143 SIGTERM/SIGINT.

## Licence

MIT (`LICENSE`).
