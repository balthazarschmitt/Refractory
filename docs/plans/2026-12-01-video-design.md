# Video in Refractory: design

Date: 2026-12-01. Branch `video`, in `~/Projects/Refractorizor/NodeLab` (a clone of the main
repo, same GitHub remote). `main` and the original `~/Projects/NodeLab` stay untouched.

## Intent

Refractory grades photos with nodes. The user wants to do the same with video: open an ordinary
camera or phone clip, put a grade on it with the same nodes used for photos, make edits change over
time (keyframes), play it back smoothly, and export it for the web, a phone, or another editor,
keeping HDR and the original sound.

The user thinks in Blender's node editor and compositor (see CLAUDE.md). Blender's compositor
already does exactly this: the node tree runs once per frame and any socket value can be
keyframed. Match Blender's behaviour and names.

## Goals

1. **Open a clip:** `.mov` and `.mp4` (H.264, HEVC, ProRes, anything FFmpeg decodes), SDR and HDR
   (HLG, PQ; Dolby Vision through its HLG base layer).
2. **Grade it** with the existing nodes, in a new **Video** workspace.
3. **Keyframe params:** any numeric, colour, bool or enum param can change over time.
4. **Smooth playback** at preview quality, with **scrubbing**.
5. **Sound:** heard during playback (with a mute toggle) and kept in the export.
6. **Export** to H.264 / HEVC `.mp4` (web, phone) and ProRes `.mov` (another editor), SDR or HDR.
7. **Expandable:** one clip per project now, without blocking trimming or several clips in a row
   later.

## Non-goals (this round)

- Camera RAW video (BRAW, ProRes RAW, CinemaDNG). `.mov`/`.mp4` only.
- Editing: trimming, cuts, several clips, transitions. The data model must not block them.
- Audio editing (levels, fades, mixing). Audio is passed through untouched.
- Temporal nodes (frame blend, temporal denoise, stabilisation, motion blur, tracking).
- A Graph Editor / Dope Sheet for curves. Keys are added, moved and deleted on the timeline; per
  key interpolation is set from a context menu.
- Showing HDR on an HDR display. The viewer shows HDR through the view transform (tone mapped).
- Video playback inside the Library grid (clips are listed with a thumbnail only).
- Keyframing Curve and Ramp params, paths and text.
- Bundling FFmpeg (see Constraints).

## Anti-goals (failure even if it works)

- Photo editing gets worse: slower, different results, changed golden hashes, video nodes
  cluttering the photo Add menu, or older photo projects loading differently.
- A video export that silently loses the sound, shifts colours, clips HDR, or drifts out of sync.
- Playback that stutters on a plain grade on the user's laptop (Surface Laptop 3, integrated GPU).

## Constraints

- **FFmpeg is a prerequisite the user installs** and puts on `PATH` (Windows: any build, including
  the usual single-exe ones; Linux: the distro's `ffmpeg`, here 7.1). It is **not** in the release
  zip. Without it, video features show a clear message explaining how to install it; photo editing is
  unaffected.
- Windows release stays a single static exe (CLAUDE.md, Release linking).
- CLAUDE.md conventions all apply: one `build/` folder, legacy hashes never change, GUIDE.md entries
  for new nodes, Add menu layout, region evaluation (`roiPadding`, `frameOf`), GPU parity
  (`test_gpu.cpp`), fuzz coverage, `#ifdef _WIN32` with a Linux branch.
- Work on branch `video`. Changes go under `## Unreleased` in CHANGELOG.md. No push or release unless
  the user asks.

## Approaches considered (decoding)

| | How | Trade-off |
|---|---|---|
| **A. FFmpeg programs** | `ffprobe` reads metadata; `ffmpeg` decodes frames into a pipe and encodes from one | Works with any FFmpeg on PATH; least code; a seek restarts the process (~100-300 ms) |
| **B. FFmpeg libraries** | Load libavformat/libavcodec at run time (like ONNX Runtime) | Instant seeks; Windows needs a *shared* FFmpeg build; must cope with several library versions; more code |
| **C. A behind an interface, B later** | `VideoSource` interface, first implemented with A | A's reach now, B's speed available later without touching callers |

**The user picked C**, after asking which is faster (B, mostly when scrubbing to frames not yet
cached; playback and export are about the same).

## Decisions the user made

- Footage: any camera or phone `.mov` / `.mp4`; RAW video later.
- The job: a grade over the clip, plus edits that change over time.
- A separate **Video** workspace. One node set shared with photos; **video-only nodes are hidden when
  editing photos**, and photo-only heavy nodes are hidden in video (proposed, accepted).
- One clip per project for now, built to expand.
- Playback must be smooth, and scrubbing must be possible.
- Export keeps the original sound; playback plays it, with a mute toggle.
- Export formats: web/phone by default, with options for bringing into another editor ("make it
  flexible").
- HDR compatible: keep HDR through to the export.
- FFmpeg: installed by the user on PATH, not shipped in the zip.
- Decoding: approach C.

## Design

### 1. Time in the model

- **Project time** lives in a new root-graph block `"video"`, saved next to `colorManagement`:
  `{ "fps": [num, den], "frameStart": 1, "frameEnd": N, "frame": cur }`. Its presence makes the
  project a **video project**. Frames are integers from 1, as in Blender. fps is rational
  (30000/1001) and taken from the first clip loaded.
- **`EvalContext`** gains `frame` (int) and `fps` (double).
- **Cache key:** `NodeInfo` gains `timeDependent`. `Evaluator::baseKey` appends the frame only for
  those nodes (Movie Input, Scene Time, Time Curve). Animated params are resolved to their value at
  the frame *before* keying (section 3), so they change the key through `params` with no special
  case. Everything not time-dependent and not animated stays cached across frames.
- **Format:** no `kProjectVersion` bump. Photo projects save exactly as before. An older build
  refuses a video project with "unknown node type: io.movie_input" (Graph.cpp throws), which is a
  refusal, not a misread.

### 2. Decoding (`src/io/Video*`)

- **`VideoSource` interface:** `probe()` (size, fps, frame count, duration, colour tags, audio
  streams), `frame(n, edge)` returns an `ImagePtr` at long edge `edge` (0 = full), and
  `audio(...)`. First implementation is `FfmpegProcessSource`.
- **Process helper:** spawn with pipes (Windows: `CreateProcessW`, `CREATE_NO_WINDOW`; Linux:
  `posix_spawnp`, as `ml/Http.cpp` and `ui/FileDialog.cpp` do). Find `ffmpeg`/`ffprobe` on PATH;
  report a missing one as a node error with install instructions.
- **Probe:** `ffprobe -of json -show_streams -show_format`. Read `r_frame_rate`, `nb_frames` (or
  duration × fps), `color_primaries`, `color_transfer`, `color_space`, `color_range`, rotation side
  data (phones), and audio streams.
- **Frames:** `ffmpeg -ss <t> -i clip -vf <scale, fps> -pix_fmt rgb48le -f rawvideo -`.
  - `-ss` before `-i` is frame accurate when decoding.
  - Variable frame rate phone clips are made constant at the project fps (`fps` filter), so frame
    n is always the same picture.
  - Preview decodes are scaled by FFmpeg to the proxy edge (`ImageCache::kProxyEdge`); full-size
    decodes for export and zoomed-in regions.
  - YUV to RGB uses the clip's own matrix and range (`scale=in_color_matrix=..:in_range=..`).
    Refractory then removes the transfer curve itself (section 5).
  - Sequential reads keep one process streaming; a seek outside the stream's window starts a new
    one.
- **Frame cache:** decoded frames are cached by (path, frame, edge) in memory with a budget, like the
  ImageCache's levels. A decode thread reads ahead of the playhead during playback.
- **Rotation:** phone clips tagged rotated come out upright (as JPEG EXIF orientation does).
- **Hardware decoding:** used whenever FFmpeg has it (`-hwaccel vaapi` on Linux, `d3d11va` on
  Windows; `auto` with a software fallback). If a hardware decode fails, the clip is retried in
  software and the result is remembered for that clip.
- **Proxy files (Blender's proxies; the user accepted them):**
  - **When:** opening a clip starts a background transcode to a playback proxy. Until it is ready,
    playback and scrubbing decode the original. Progress shows on the Timeline.
  - **What:** long edge `kProxyEdge` (1280), all-intra so every frame seeks instantly, 10-bit so
    HDR highlights survive. *My call:* ProRes 422 Proxy (`prores_ks -profile:v 0`), keeping the
    clip's transfer and primaries so it decodes through the same colour path.
  - **Where (my call):** `appDataDir()/proxies`, keyed by path, size and modification time, with a
    size budget (oldest removed first). Proxies don't clutter the user's folders.
  - **Who uses them:** the Preview and Draft levels, which is all playback. Paused zoomed-in detail
    (Region level) and exports always read the original.
  - **Target:** whatever the user shoots (phones and cameras up to 4K60 10-bit HEVC HLG). Playback
    runs from the proxy with a plain grade (Basic + Curves) at the clip's frame rate, on the
    Surface Laptop 3 (i5-1035G7).

### 3. Keyframes

- **Data:** `Node` gains `animation`: param index → F-curve, a list of keys
  `{frame, value, interp, handles}`. Saved in the node's JSON as `"anim"`; copied by
  `Graph::cloneNode`, presets and paste.
- **Animatable:** Float, Int, Color/ColorGamma (per channel together), Bool and Enum (stepped, as
  Blender's Constant). Not Path, SavePath, text, Curve or Ramp.
- **Interpolation:** Bézier with automatic clamped handles (Blender's default), Linear, Constant.
  Set per key from the timeline's context menu. Values are clamped to the param's hard range after
  interpolation.
- **Evaluation:** before evaluating frame n, the job's graph copy has each animated param set to its
  curve's value at n (groups recursively). Nodes never see curves.
- **The UI graph (Blender's behaviour, my call):** when the frame changes, the App writes each
  animated param's value at the new frame into the UI graph's `params`. So sliders, the Inspector and
  the saved base value all show the current frame's value. This write is not an edit: it sets
  neither `docChanged` nor an undo entry, and scrubbing creates no undo steps. The JSON saves both
  the curve (`anim`) and that base value. Builds without animation support read the base value.
- **Pins:** if an animated param is a pin's `fallbackParam` and a wire is connected, the wire wins
  and the curve is kept but unused, as in Blender.
- **UI, in the Inspector and on node bodies:**
  - **I** over a param inserts a key at the current frame; **Alt+I** deletes it.
  - Right-click: Insert Keyframe, Delete Keyframe, Clear Keyframes.
  - Slider tint as Blender: yellow on a key, green animated, orange changed since its key (an
    unkeyed change on an animated param is lost when the frame changes, as in Blender).
- **Undo:** animation is part of the JSON snapshot, so undo just works.

### 4. Video workspace, timeline and playback

- **Projects, Library and Develop (the user accepted the proposal):**
  - **Sidecars:** a clip gets a sidecar like a photo (`clip.mov.refract`), with auto save and
    Open Recent.
  - **Library:** lists `.mov`/`.mp4` with a thumbnail (a frame from 10% in) and a small duration
    badge; there is no playback in the grid. Opening one switches to the Video workspace.
  - **Develop on a video:** works too. Its sliders are keyframeable like the Inspector's, and the
    Timeline is docked at the bottom.
  - **No filmstrip while editing video (the user's call):** while a video project is open, the
    Library filmstrip is not shown in Video or in Develop. The Timeline takes its place. The
    Library grid stays reachable for picking another file.

- **Workspace:** a third tab, **Video** (`WsVideo`, `###Result.Video`), with its own dockspace and
  layout. Default layout (my call): node editor and viewer as in Nodes, Inspector on the right,
  **Timeline** docked along the bottom. Opening a clip (File > Open Video, or dropping one) creates a
  video project with Movie Input → Basic → Video Output and switches to Video.
- **Which nodes are offered:** `NodeInfo` gains `photoOnly` and `videoOnly`.
  - Video projects hide `photoOnly` nodes in the Add menu: Select Subject/Sky (AI masks), Spot
    Removal, Auto Tone, Photo Merge, Upright.
  - Photo projects hide `videoOnly` nodes: Movie Input, Scene Time, Time Curve, Video Output.
  - Existing ones still load and run; hidden only means not offered.
- **Timeline panel:** transport (start, step back, play/pause, step forward, end), current frame and
  timecode, loop toggle, mute toggle, frame range. Below it a track with the playhead and keyframe
  diamonds (for the selected nodes, or all). Click or drag on it to scrub.
  - Keys can be selected, dragged to move, and deleted (X / Delete).
- **Keys (Blender):** Space play/pause; Left/Right one frame; Shift+Left/Right start/end; Up/Down
  previous/next keyframe. These apply in the Video workspace only, when no text field has focus.
- **Playback:**
  - Frames are evaluated at preview quality (the Preview level, GPU device when available) by a
    playback worker that runs ahead of the playhead.
  - It keeps a ring of finished **display frames** (RGBA8 or GPU textures, ~8 MB at 1080p, not
    float), invalidated when the graph changes.
  - When it falls behind it **drops frames to stay in sync with the audio** (Blender's Sync: Play
    Every Frame is off by default).
  - When paused, the frame under the playhead is evaluated normally (preview, then zoomed-in detail),
    so a still frame looks exactly like a photo does today.
- **Scrubbing:** dragging the playhead shows cached frames instantly, and decodes others at draft
  size (the Draft level) while dragging, then refines when released.
- **Audio:** `ffmpeg` decodes the audio track to 48 kHz float PCM in a pipe; **miniaudio**
  (single header, public domain/MIT, new FetchContent dependency) plays it. The audio clock drives
  playback; mute silences it without changing timing.

### 5. Colour and HDR

- **Working space:** unchanged, linear Rec.709 in scene-linear projects. Video projects are always
  scene-linear; there are no legacy video projects.
- **Movie Input's Color Space param:** Auto (from the clip's tags, the default), Rec.709 (BT.1886
  gamma 2.4), sRGB, Rec.2100 HLG, Rec.2100 PQ, Linear.
  - *Changed while building (my call):* Auto reads SDR Rec.709 clips with the **sRGB** curve, as
    Blender reads movie files. Players put the code values straight on the screen and the
    Standard view's sRGB encoding gives them back, so the viewer matches a player and an untouched
    clip exports bit-for-bit as it came in. BT.1886 stays as an explicit choice.
  - SDR: decode the curve to linear light.
  - **PQ:** absolute nits divided by the reference white (203, `kHdrReferenceWhite`), so diffuse
    white sits at 1.0 and highlights go above it.
  - **HLG:** inverse OETF and OOTF for a 1000-nit display (system gamma 1.2), scaled so HLG's
    reference white (75%) is 1.0.
  - BT.2020 primaries are converted to Rec.709. Colours outside Rec.709 are folded in with the
    existing gamut compression (`ColorScience`), so the grading nodes' "clamp only negatives" rule
    doesn't clip them (*my call*; see the open points).
- **Viewer:** the project's view transform (Standard / AgX) as today; values above 1 are tone mapped
  for display.
- **Export:** SDR Rec.709 (BT.709 primaries, the view transform's display values, tagged bt709), or HDR in
  Rec.2100 HLG or PQ (BT.2020, 10-bit) with values above 1 kept.
  - PQ reuses `outspace::Rec2100PQ`. HLG is added to `outspace` alongside it (encode and decode,
    tests both ways).
  - The stream is tagged (`-color_primaries/-color_trc/-colorspace`, plus mastering metadata for
    PQ).
  - Dolby Vision metadata is not carried (no open tool rewrites it for a graded picture); the
    export is plain HLG or PQ.

### 6. New nodes (Blender names)

| Node | Type id | Category | What it does |
|---|---|---|---|
| **Movie Clip** | `io.movie_input` | Input | Path, Color Space, Start Frame (project frame where the clip begins; 1), Offset (frames skipped from the clip's start; 0). Outputs Image, Alpha. Before or after the clip: transparent. `roiPadding` 0 via `roiSourceSize` like Image Input. |
| **Scene Time** | `input.scene_time` | Input | Outputs Seconds and Frame (Number). |
| **Time Curve** | `util.time_curve` | Utility | Blender's: a curve from Start to End frame, outputs Fac 0..1 at the current frame. |
| **Video Output** | `io.video_output` | Output | Marks what the timeline plays and exports (like Composite). Holds the export settings (section 7). |

- **Expansion path** (not built now): several Movie Clips with different Start Frames mixed or
  switched, or a future sequence. The project's `video` block is where a clip list with
  in/out points would go; nothing in this round prevents that.
- **Expression node:** gains `frame` and `time` (seconds) variables, which act as drivers. It
  becomes `timeDependent` only when its expression uses them.
- All four get GUIDE.md entries, README table rows and NodeMenu placement (video-only).

### 7. Export

- **File > Export Video** (Video workspace), and `--render project.refract out.mp4` headless
  (frame range from the project, `--frames a-b` to override; `--render ... out.png --frame n`
  writes one frame).
- **Presets (my call), editable:**

  | Preset | Container | Codec | Notes |
  |---|---|---|---|
  | Web / Phone (default) | .mp4 | H.264 (libx264), 8-bit 4:2:0, CRF 18, `+faststart` | SDR |
  | Web HDR | .mp4 | HEVC (libx265), 10-bit, CRF 20, `hvc1` tag (plays on iPhone/macOS) | HLG or PQ |
  | Editing | .mov | ProRes 422 HQ (prores_ks), 10-bit 4:2:2 | SDR or HDR |
  | Editing with alpha | .mov | ProRes 4444 | Keeps alpha |

  Options: codec, quality (CRF / bitrate), resolution (Original, Long Edge, Percent as photo export),
  bit depth, SDR / HLG / PQ, frame range.
- **Pipeline:** frames are rendered at full resolution on the chosen device (as File > Export does,
  `releaseIntermediates`) and piped as rgb48le into
  `ffmpeg -f rawvideo ... -i - -i clip -map 0:v -map 1:a? -c:a copy`.
  - **Audio (my call):**
    - It is copied unchanged only when the export's first frame is the clip's first frame (frame
      range from frame 1, Offset 0, Start Frame 1) and the container accepts the codec.
    - Otherwise it is cut sample-exactly and re-encoded: AAC 320k in .mp4, 24-bit PCM in .mov.
      Copying can only cut at packet boundaries (~21 ms for AAC), which would drift.
    - Before a clip's Start Frame, and after it ends, there is silence.
    - The playback audio clock follows the same mapping (Start Frame, Offset).
    - The audio comes from the Movie Clip that feeds Video Output; with several, from the first.
- Progress, cancel and an ETA in the existing export progress UI. If an encoder is missing (an
  FFmpeg build without libx265), the preset says so before starting.

### 8. Tests

- Test clips are generated at test time with `ffmpeg -f lavfi` (testsrc2 + sine, SDR 8-bit H.264,
  HLG 10-bit HEVC, PQ, odd sizes, VFR, rotated). Cases skip when ffmpeg isn't on PATH, as GPU tests
  skip without a GPU.
- Decode: frame n is the expected picture (frame counter in testsrc2), seeks match sequential reads,
  HLG/PQ round-trip through export and decode within tolerance.
- Keyframes: interpolation maths (Bézier auto clamped, Linear, Constant), clamping, JSON round trip,
  clone/paste, groups.
- Cache: changing frame recomputes only time-dependent and animated branches (`recomputeCount`).
- Existing suites: `test_nodes2`, `test_fuzz` (including damaged `anim` and `video` blocks),
  `test_roi`, `test_gpu`, `test_guide`, `test_node_menu`. Golden hashes for one frame of a generated
  clip (new hashes only; existing ones must not change).
- UI script commands: `frame <n>`, `play`/`pause`, `key "<item>"`, with a script screenshotting the
  Video workspace and timeline.

## My calls (for the user to check)

1. **The clip lives on the Movie Clip node** (path, Start Frame, Offset), as images live on Image
   Input. The project's `video` block holds only fps and range for now. Earlier I said "the project
   holds a list of clips"; this is the simpler version, and a clip list can be added to `video`
   later.
2. **Older builds refuse video projects** with "unknown node type" rather than half-opening them.
   Earlier I said they'd ignore the video parts; that was wrong for nodes they don't know.
3. **Wide-gamut colours are folded into Rec.709** rather than kept as true BT.2020. HDR *brightness*
   is fully kept; very saturated phone colours outside Rec.709 are gently compressed. Keeping them
   would need a Rec.2020 working space, which touches every node.
4. Playback drops frames to stay in sync with the sound, rather than playing every frame slowly.
5. Export presets and defaults as in the table above.
6. Keyframing has no Graph Editor this round: interpolation per key from a context menu.
7. Photo-only nodes hidden in video: AI masks, Spot Removal, Auto Tone, Photo Merge, Upright.
8. Proxies are ProRes 422 Proxy at 1280 px, kept in the app's own folder (not next to the clip as
   Blender does), with a size budget.
9. Audio is copied unchanged only when nothing is trimmed from the start; otherwise it is cut
   exactly and re-encoded (AAC 320k / PCM).
10. Animated sliders show the current frame's value; scrubbing never makes undo steps.

## Left to the builder

- Frame cache and display ring sizes, read-ahead depth, memory budgets.
- When a seek reuses the running ffmpeg process versus starting a new one.
- Exact Timeline panel drawing, within the Style metrics and theme colours.
- How the playback worker shares `AsyncEvaluator` (a second instance or a mode of the existing one).
- FFmpeg argument details, as long as decoding is frame accurate and colour tags are honoured.
- Order of work (planned next), with photo behaviour verified unchanged after each phase.
