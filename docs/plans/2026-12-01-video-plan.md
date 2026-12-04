# Video: implementation plan

From `2026-12-01-video-design.md` (approved 2026-12-01). Branch `video`. Each phase ends with the
quick test run (`-tce="*GPU*,damaged*"`) green, photo golden hashes unchanged, and a commit on
`video` only if the user asks. The full test run happens at the end of each UI phase.

Order: the headless core first (time, keys, decode, export), so every piece can be checked with
`--render` before any UI exists; then the UI; then speed (proxies, playback, audio).

## P0. Baseline
- Build the clone into `build/`, run the full suite, and note the pass count and time.

## P1. Time in the model
- `core/VideoSettings.h`: `fps` (num/den), `frameStart`, `frameEnd`, `frame`; toJson/fromJson
  (malformed fields keep defaults). `Graph::video` (`std::optional`), saved as root `"video"` and
  cleared by `clear()`.
- `EvalContext::frame`, `fps`; `initContextSize` fills them from the root graph.
- `NodeInfo`: `timeDependent`, `photoOnly`, `videoOnly`. `Evaluator::baseKey` appends the frame for
  time-dependent nodes (and for Expression when it uses `frame`/`time`, through `signatureExtra`).
- Nodes: Scene Time (`input.scene_time`), Time Curve (`util.time_curve`, reusing `core/Curve`).
  Expression gains `frame` and `time`.
- Flag photo-only nodes. NodeMenu filters by project kind (`NodeMenu` takes a `video` flag).
- Tests: JSON round trip, cache recomputes only time-dependent branches, menus filtered,
  test_node_menu limits.

## P2. Keyframes (data and maths)
- `core/Animation.h/.cpp`: `Key {frame, value[4], interp, handles}`, `FCurve` with evaluate
  (Bézier auto clamped as Blender's, Linear, Constant; Bool/Enum always constant), insert, remove,
  and JSON.
- `Node::animation` (map param → FCurve); `Graph` saves it as `"anim"` per node; `cloneNode`,
  presets and paste carry it.
- `anim::resolve(Graph&, frame)`: writes each animated param's value (clamped to its hard range)
  into `params`, recursing into groups. Used by the job copy and by the App on a frame change.
- Tests: interpolation values against Blender reference points, clamping, round trip, groups,
  fuzzed `anim` blocks in test_fuzz.

## P3. Decoding
- `io/Process.h/.cpp`: spawn with stdin/stdout pipes, find on PATH (Windows `CreateProcessW` with
  `CREATE_NO_WINDOW`; Linux `posix_spawnp`), kill and wait.
- `io/VideoProbe`: ffprobe JSON → `VideoInfo` (size, fps, frames, duration, rotation, colour tags,
  audio streams).
- `core/VideoColor`: transfers (BT.1886, sRGB, HLG with OOTF, PQ / 203 nits), BT.2020 → Rec.709
  plus gamut compression. `outspace` gains `Rec2100HLG`.
- `io/VideoSource` (interface) + `FfmpegProcessSource`: `frame(n, edge)`, a streaming process for
  sequential reads, restart on seek, hwaccel auto with a software retry.
- `io/VideoCache`: frames by (path, frame, edge) with a memory budget.
- Node: Movie Clip (`io.movie_input`, videoOnly, timeDependent): File, Color Space, Start Frame,
  Offset; outputs Image and Alpha; `roiSourceSize`; transparent outside the clip. Loading a clip
  into a project without a `video` block creates it from the clip.
- Tests (skip without ffmpeg): generated clips (testsrc2 frame counter, HLG, PQ, VFR, rotated, odd
  sizes); frame n correct; seek equals sequential; transfer round trips.

## P4. Headless render and export
- `io/VideoExport`: settings and presets (design §7), the encoder process, audio copy versus exact
  cut and re-encode, HDR tags, checks for missing encoders.
- Video Output node (`io.video_output`, videoOnly).
- `main.cpp`: `--render project out.mp4|.mov` (frame range, `--frames a-b`), `--frame n` for a
  still, progress on stderr.
- Tests: export and decode round trip (frame count, colour within tolerance, HLG/PQ tags via
  ffprobe, audio present and length matching).

## P5. Video workspace and timeline
- `WsVideo` with its own dockspace and default layout (Timeline at the bottom).
- `ui/Timeline.h/.cpp`: transport, frame and timecode, range, loop, mute, the scrub track, and keys
  (Space, Left/Right, Shift+Left/Right, Up/Down).
- App: File > Open Video and drag and drop create the video project (Movie Clip → Basic → Video
  Output). A frame change runs `anim::resolve` on the UI graph without an undo entry and
  re-evaluates. No filmstrip while a video project is open (Video and Develop); the Timeline also
  docks in Develop for video.
- UiScript: `frame <n>`, `play`, `pause`; a script `tests/ui/video.txt` with screenshots.

## P6. Keyframe UI
- I / Alt+I over sliders (Inspector, node bodies, Develop), with right-click Insert/Delete/Clear.
- Slider tints (yellow, green, orange) through the Theme.
- Timeline diamonds: select, drag to move, X/Delete, right-click interpolation.
- UiScript `key "<item>"`; screenshot checks.

## P7. Playback, proxies, audio
- Proxy transcoder (ProRes Proxy 1280, `appDataDir()/proxies`, keyed by path+size+mtime, budget),
  progress on the Timeline; Preview/Draft levels read the proxy.
- Playback worker: evaluates ahead at preview quality (GPU when available) into a ring of display
  frames; invalidated on graph change; drops frames to follow the audio clock.
- Scrubbing: cached frames at once, otherwise draft, refined on release.
- Audio: miniaudio (FetchContent), ffmpeg PCM pipe, Start Frame/Offset mapping, mute.
- Check: `--benchmark` gains frame timing for a clip; manual playback check on the user's laptop.

## P8. Library and sidecars
- Library lists `.mov`/`.mp4` (thumbnail from 10% in, duration badge); sidecars
  `clip.mov.refract`, auto save, Open Recent; opening one switches to Video.

## P9. Export UI
- File > Export Video: presets, codec/quality/size/depth/SDR-HLG-PQ/range, progress, cancel, ETA,
  and a missing encoder warning.

## P10. Finish
- GUIDE.md entries (Movie Clip, Scene Time, Time Curve, Video Output, Timeline and keyframes,
  installing FFmpeg), README tables, CHANGELOG `## Unreleased`.
- Golden hashes for a generated clip frame (new only), test_roi/test_gpu/test_fuzz coverage, the
  full suite, UI screenshots reviewed.
