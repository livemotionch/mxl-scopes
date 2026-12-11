# Changelog

## 1.4.0-lm.3 (unreleased, Livemotion build)

### Changed

- **Standby by presence** ([mxl-handover](https://github.com/livemotionch/mxl-handover) v0.3.0, `third_party/mxl_handover/`): every scope takes a shared lock on `.mxl-handover.lock` in `SCOPES_STATE_DIR` (the instance's volume) first thing and holds it for its whole run (`Handover::start`). A scope started with `LM_HANDOVER=standby` is a standby while another process holds it, or (1.4.0-lm.2, without the lock) writes any flow of the output domain. So a standby started before the running scope writes any output flow (nothing routed yet, just started) is still a standby, instead of starting active, registering the same NMOS node and, stopped by the orchestrator, removing the running scope's output domain (seen with a multiviewer on the dev VM). The scope's own check of the output domain (`heldOutputFlow`) is the header's `any_writer` now.

## 1.4.0-lm.2 (2026-12-11, Livemotion build)

### Added

- **Updates without interruption** (README "Updates without interruption"): a new version started with `LM_HANDOVER=standby` next to the running scope takes over its settings, route and output flow at a grain, with no output grain missing; `GET /api/v1/handover`, `POST /api/v1/handover/freeze|load|release|activate|register|abort` from [mxl-handover](https://github.com/livemotionch/mxl-handover) v0.2.0 (C++ header vendored in `third_party/mxl_handover/`). The standby waits for the snapshot, then reads and draws without writing (warm: ready after three afterglow half-lives); a frozen scope refuses REST changes (503) and IS-05 PATCHes (400); one that handed over leaves its state and output domain to the new one at shutdown.
- `mxl-scopes-grab` (a hash per grain of a flow) and `mxl-scopes-writer --cycle N --hold H` (a moving picture) for `tests/integration/handover.py`.

## 1.4.0-lm.1 (2026-12-08, Livemotion build)

### Added

- **Web trace**: `WS /api/v1/traces?profile=low|high` sends the trace of each update as values (8-bit layers of the display cells, zlib) with a JSON header that has what a browser needs to draw the graticule itself (README "Web trace"), for an operator UI that draws the scope without its video. Captured only while a client listens; at most 25 a second; a slow client skips messages instead of being dropped. Every mode, the split layout and the picture colour.
- zlib (`zlib1g-dev` in the build image) for its compression; stb's deflate without it.

## 1.4.0 (2026-12-02)

Fixes and features from test users comparing the scope with a reference waveform monitor on 8-bit content in 10-bit SDI/ST 2110 (luma codes on multiples of 4).

### Fixed

- **Dotted traces and horizontal lines with 8-bit content.** Such a picture uses every 4th code, and at 1080 lines each code has about one plot row, so only every 4th row was lit, with three dark rows in between: horizontal stripes, and traces that looked like dots. When a plane's content is 8 bits (at least 16 different 8-bit steps, at most 2 % of the samples elsewhere), each sample is now spread over the 4 codes of its 8-bit step, a quarter each: an even trace, the counts kept. A row that holds two codes (every 33rd or so) shows the count per code, so it is not brighter. In addition, a gap of up to one 8-bit step between two lit cells of a column is closed (the empty cell at the dimmer neighbour). Wider gaps (real gaps in the picture) stay open.
- **Bright columns every 8 to 9 pixels.** 1920 samples go into 1722 plot columns, so every 9th column or so got two samples per line and was brighter. Each column is now weighted to the same share of samples (a single sample always stays visible).
- **Too dim, and pumping.** The brightness now follows a fixed value per sample hit: one hit is about 50 % (before about 21 %), two about 64 %, twelve are full brightness, at the default `SCOPES_INTENSITY` of 100 %. **If you raised `SCOPES_INTENSITY` (for example to 1000 %) to see the 1.3 trace, lower it to about 100–200 %**: at 1000 % the trace is now saturated (most lit pixels at full brightness). It was never scaled to the brightest cell of a picture; the pumping came from showing each update on its own (`SCOPES_ACCUMULATE=latest`): a picture with large flat areas and the next with detail looked very different. New afterglow (below) smooths it. Golden pictures with a non-saturated trace changed.
- **Input state flipping between `running` and `holding`** (about 35 times a second, each change logged, the UI showing `holding`) while grains came steadily: the state counted from the grain's origin time, so a flow whose latency is near 3 frames (behind a processing stage) went to `holding` with every grain. `holding` and `no_signal` now count from when the newest grain arrived.
- **Output flow lost.** When someone removed the output domain or flow while the scope ran, the scope kept writing into a file nobody could open, and the multiviewer showed no signal. The writer now checks the flow's data file once a second; when it is gone or another one, it writes the domain again (same id), creates the flow again, logs `output_flow_lost` and `output_flow_restored`, and counts `mxl_scopes_output_flow_restored_total`.
- The moiré of the downscaled multiviewer tile and preview came from the empty rows and the double columns; it goes with the two fixes above.

### Added

- **Afterglow**: new setting `SCOPES_AFTERGLOW_MS` (`afterglow_ms` in `PATCH /api/v1/scope`, a slider in the Scope tab), 0–2000 ms, default 160, live. A trace fades to half in that time instead of disappearing at the next update, like the phosphor of an analogue scope. 0 shows each update on its own (as before).
- **yRGB parade**: new mode `yrgb-parade` ("yRGB parade"): Y′, R′, G′ and B′ waveforms side by side, four panels. The measurements of the luma waveform and the RGB gamut share.
- **Split layout**: `SCOPES_LAYOUT=split` (`layout` in `PATCH /api/v1/scope`, a select in the Scope tab): the mode on the left (the luma waveform when the mode is the vectorscope), the vectorscope on the right. New setting `SCOPES_SPLIT_RATIO` (`split_ratio`), 50–80 % of the width for the left part, default 67, live. `/api/v1/output` has `split_x` where the vectorscope's part starts.
- **Vectorscope centre box**: a box around the centre (neutral), at 1× the size of the colour target boxes, growing with the zoom.
- **Vectorscope boxes over the trace**: the colour target boxes and the centre box are drawn over the trace, so a dense trace no longer hides them. The rest of the graticule stays behind the trace.
- **Vectorscope trace ends at the hue ring**: the trace is cut on the circle (the inner edge of the hue ring), no longer at the square around it. At 5× this replaced a straight edge at the plot's sides.
- **Vectorscope zoom without a dot lattice**: at 5× one chroma code is about two cells, so the plot showed a regular grid of dots (one per code pair). The cells between neighbouring codes are now closed along both axes (as the gaps of the waveforms).
- `mxl-scopes-bench --png OUT --v210 FILE`: one picture of a raw v210 frame as PNG (with `--modes`, `--trace-color`, `--layout`, `--zoom`). `--modes split` times the split layout.
- `/api/v1/info` and the metrics report the version 1.4.0; the build stops when `src/version.hpp` and the CMake project version differ.
- The display cells pass runs with AVX2 or AVX-512 (whichever `SCOPES_SIMD` chose; the scalar pass stays): about 5 times faster than scalar (0.5 against 2.8 ms on a dense 1080p picture), the same picture. Luma on bars at 1080p every frame is back at p99 3.0 ms (AVX2).

## 1.3.0 (2026-11-17)

- The graticule is behind the trace now (it was blended over it). A trace on a graticule line keeps its colour: a black picture is a green line on the 0 % line, not a grey one. The trace covers the line by its intensity, so a faint trace still lets the line show. The golden pictures and hashes changed for that.
- `SCOPES_INTENSITY` goes up to 1000 % (was 400 %), also in `PATCH /api/v1/scope` and the Scope tab slider.
- New mode `vectorscope` ("Vectorscope"): the Cb/Cr 2D histogram in a square plot in the middle of the output, with a hue ring, rings, vectors to the six colours, the skin-tone line and BT.709 target boxes at 75 % and 100 %. The graticule level and width apply; the graticule is behind the trace. No measurements in this mode. Works with the key output, the NMOS `scope-mode` tag and flow description, the UI and the widget.
- New setting `SCOPES_VECTOR_ZOOM` (`vector_zoom` in `PATCH /api/v1/scope`, a select in the Scope tab): 1, 2 or 5, live; the zoom shows as "2×" right of the plot.
- Brighter traces on real pictures: the intensity curve is logarithmic now, `I = 1023 × ln(1 + 100 x) / ln(101)`, `x = min(1, g × c / c_ref)`. A cell with 1/20 of its column's samples is still at full brightness, but a sparse cell is readable: at 1080 lines one hit is about 21 % (before: `SCOPES_TRACE_MIN`, 9 %), ten hits 62 % (before 14 %). On a camera picture 80 % of the lit cells were at the minimum before. Bars and flat fields look the same. `SCOPES_INTENSITY` still scales it (1–1000 %). Every golden picture with a non-saturated trace changed.
- New trace colour `picture` ("picture colour") for `luma` and `vectorscope`: each trace point in the colour of the picture samples in it (one colour per pixel pair, as 4:2:2 chroma), brightened to the brightest colour of its hue (luma lifted to at least 15 % first, so black noise stays near grey), its brightness still from the intensity. It costs more CPU than the other colours (numbers in `docs/performance.md`); green, white and amber keep their speed.

## 1.2.1 (2026-11-05)

- Same as 1.2.0 below, with `SCOPES_VERSION` set right (v1.2.0 had 1.1.0 there; its image was refused, no 1.2.0 image exists).

## 1.2.0 (2026-11-05, no image)

- Fix: the input reader read fewer grains than the source wrote (about 48 of 50 per second at 1080p50 with 25 Hz updates in the field, 35 of 50 in the RGB parade in the lab). A wait for the next grain that ran out (MXL answers `MXL_ERR_OUT_OF_RANGE_TOO_EARLY`, not `MXL_ERR_TIMEOUT`) was followed by a 10 ms pause. The update that followed then often ended after the next grain had come, and the reader jumped over one grain. No pause after such a wait now.
- New metric `mxl_scopes_input_grains_skipped_total`: grains the reader jumps over when it is behind (§2.2). Until now they were not counted anywhere. `accumulate_dropped_total` counts such a jump once (before, a wait that ran out could count the same gap again).
- New setting `SCOPES_GRATICULE_WIDTH` (`graticule_width` in `PATCH /api/v1/scope`, a slider in the Scope tab): thickness of the graticule lines, 1–4 px, live. The default 1 draws the same picture as before (golden hashes unchanged).

## 1.1.0

M3 and M4 of IMPLEMENTATION_PLAN.md in one release (the maintainer's decision of 2026-10-23): the WebRTC preview, the Vue UI, the widget, Blend2D texts, and the hardening for the platform. Release notes for the platform: `docs/release-notes-1.1.0.md`.

### M4 (2026-10-23)

- AMWA nmos-testing IS-04-01, IS-05-01, IS-05-02 and BCP-007-03-01 in CI (`tests/nmos/amwa.sh`), every non-Pass result listed with its reason. Fix: the receiver's IS-04 `caps` keep `media_types` (BCP-007-03-01 test_07 failed before).
- Standard process metrics on `/metrics`: `process_cpu_seconds_total`, `process_resident_memory_bytes`, `process_start_time_seconds`, `process_open_fds`.
- `deploy/k8s/deployment.yaml`, `deploy/grafana/mxl-scopes.json` with provisioning and a Prometheus config, `docker/docker-compose.demo.yaml`.
- RSS per mode measured; the 1 h soak with two instances on one node; the platform's numbers (keyed scope over a picture on multiviewer 1.4.6, CPU and RSS per mode on the i9) in `docs/performance.md`.
- `docs/cuda-design.md`: the design of a CUDA backend.

### M3 (2026-10-23)

- WebRTC preview of the platform preview contract: H.264 (libx264; h264_nvenc when a GPU has it) over RTSP to a shared MediaMTX (`PREVIEW_PUBLISH_URL`) or the image's own MediaMTX 1.20.1, path `<PREVIEW_PATH_PREFIX>/scope`, `SCOPES_PREVIEW_HEIGHT` (540) and `SCOPES_PREVIEW_FPS` (25, at most the update rate); about 0.15 core. Metrics `preview_publish_mode`, `preview_publish_state`, `preview_encoder`, `preview_frames_total`, `preview_encode_seconds`.
- Vue 3 web UI in the family look (Scope with the preview, controls and measurements; Input; NMOS with IS-05 activation; Status; Settings with export and import).
- Operator-screen widget `scope` (`/widgets`, `/widget/scope?controls&measurements&theme`).
- Texts with Blend2D and DejaVu Sans (the pictures change; new golden PNGs).
- `GET /api/v1/snapshot.png` is RGBA with the key as alpha when the output has a key.
- Faster v210 unpack (whole groups without bounds checks).

## 1.0.0

First release: the stage-1 scopes of SPECIFICATION.md as milestones M0–M2 of IMPLEMENTATION_PLAN.md (released after M2 by the maintainer's decision of 2026-10-23; the WebRTC preview, the widget and the hardening of M3–M4 follow). Release notes for the platform: `docs/release-notes-1.0.0.md`.

### M2 (2026-10-22)

- 32-bit histogram cells when 16 bits do not hold an update (UHD on a small output, a parade, `all`): every line is analysed; the line step is no longer raised.
- `SCOPES_THREADS` 1–8: strip workers share the analyse and the trace step; the same picture for any thread count. RGB parade every frame at 1080p50: about 6 ms per update on two cores instead of 10 (lab), the CPU in all about the same.
- Measurements (§4.7) per mode: luma min, max, mean and legal shares, chroma out of range, R′G′B′ out of gamut (counted exactly per pixel); `GET /api/v1/measurements`, the WebSocket, the web page, metrics.
- `SCOPES_OUTPUT_KEY=true`: `video/v210a` with a key plane (background `SCOPES_BG_ALPHA`, trace, graticule, texts).
- `SCOPES_OUTPUT_FORMAT`, `SCOPES_OUTPUT_RATE` and `SCOPES_OUTPUT_KEY` apply live with a new output flow id (`PUT /api/v1/config` lists them as `flow_keys`).
- Mode `ycbcr-overlay`: Y′ white, Cb blue, Cr red on one code axis; capped like the RGB overlay.
- `renderer.threads` in the status; `mxl-scopes-bench --threads`; `mxl-scopes-sample --key-height`; a CI job runs the thread tests under ThreadSanitizer.
- Review fixes: a strip-worker split past the last strip (a wide input on few columns, 3–8 threads) no longer reads out of bounds; a grain without a picture for the current raster is black with key 0 instead of zeros; the worker pool rethrows a part's exception after all parts are done; a redraw without counts keeps the last measurements; the config import lists `flow_keys`. CI builds the unit tests with `-D_GLIBCXX_ASSERTIONS`.

### M1 (2026-10-16)

- Decisions of 2026-10-22: `rgb-overlay` updates at most every n-th input frame, at most 30 Hz (25 Hz from 50p, 29.97 Hz from 59.94p), instead of skipping ticks at `frame`; the RGB parade CPU every frame is accepted for M1; SPECIFICATION §2 describes the trace computed on the analysing thread.

- Modes `ycbcr-parade`, `rgb-parade` and `rgb-overlay`: scalar reference, AVX2 and AVX-512 analyse steps, byte-exact; R′G′B′ in Q13 (§4.8); three-panel parade layout with a Cb/Cr graticule; the overlay adds R′, G′ and B′; a live mode change keeps the output flow id and updates the NMOS flow description and mode tag; metrics per mode.
- `SCOPES_ACCUMULATE=all`: every frame (or field) between two updates goes into the update.
- The trace is computed on the analysing thread; the writer only patches the groups that differ, so a slow update skips ticks and never delays an output grain.
- The AVX2 analyse step multiplies with `vpmaddwd`: luma 15 % faster, same bytes.
- No cell overflow can end the process: the line step is raised when the counts would not fit 16 bits (a UHD input on a small output, a parade, `all`), shown as `renderer.line_step`; other table errors show `FORMAT`. A settings change is drawn at once. `all` takes every grain in turn, counts what it cannot add (`mxl_scopes_accumulate_dropped_total`) and normalises to the grains of each update.
- `mxl-scopes-bench --modes`, the `scene` pattern, golden pictures of every mode, `docs/performance.md` with the CPU per mode.

### M0 (2026-10-15)

- Review fixes (2026-10-16): interlaced input (MXL field grains, 1080i50 tff and bff) with grain-size checks; the reader no longer spins on invalid or partial head grains; non-blocking HTTP server that drops a stalled WebSocket client; a taken NMOS port exits 75; counters print as integers; a stricter torn-read check; cleanup removes only our own domain; config import needs JSON and validates routes.

- Measured on the lab class (Skylake-SP, 1080p50 in and out, AVX2): about 0.25 core at 25 Hz and 0.45 core every frame for a real picture, bars 0.1–0.15 and 0.2 core; SPECIFICATION §13 updated. The mostly idle core runs at a lower clock; a performance power profile on the host lowers the figures.
- The render step skips empty stretches and leaves rows without a trace unwritten; `analyse_cpu_seconds` exports the analyse thread's CPU time.

- Luma waveform engine: scalar reference, AVX2 and AVX-512 analyse steps (run-time dispatch AVX-512 → AVX2 → scalar), bit-exact; intensity grows with the hits per cell (softer curve, §4.4); integer intensity and colour tables; graticule in mV, % and code, limited and full range; caption and state texts; packed v210 output written line by line.
- MXL input: domain scan, the routed flow analysed in place in the ring with a torn-read check, `waiting`, `running`, `holding`, `no_signal`, `format_mismatch`, re-open on flow re-creation.
- MXL output: own domain (BCP-007-03 `domain_def.json`), TAI-paced writer that renders straight into the output grain and rewrites only the trace groups that differ per ring slot (no render buffer, no full copy), output rate `input` or fixed; a new rate mints a new flow id.
- Update rate `frame` or 1–60 Hz on TAI ticks; line and pixel steps.
- NMOS node: one receiver, one sender, UUIDv5 ids, route persistence and restore into IS-05 and IS-04.
- REST: info, status, input, output, scope (GET, PATCH), snapshot PNG, config with export, import and `KEY=value`; `/livez`, `/readyz`, `/metrics`; WebSocket events.
- Web page: snapshot with live controls, input, NMOS, status and settings tabs.
- `mxl-scopes-bench`, `mxl-scopes-writer`, `mxl-scopes-sample`; unit and integration tests; CI and the container image.
