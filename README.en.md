# OBS Replay Pro

A replay-buffer and timeline-editing plugin for OBS Studio. It keeps encoded video in memory, lets you preview and mark clips on a dock timeline, and exports the selections losslessly.

[简体中文](README.md)

---

### Features

- **Dedicated replay buffer**: registers its own `obs_replay_pro` output that stores encoded packets only — no disk writes, no re-encoding, and no interference with recording or streaming.
- **Live preview**: an embedded preview inside the dock, seekable anywhere on the timeline. Preview playback is muted; exported files keep the original audio.
- **Timeline**: anchored at the live edge, with buffered history on the left and a small reserved area on the right. Wheel to zoom, right-drag to pan; buffer range, playhead, and selections stay in sync.
- **Multiple selections**: Shift-drag, double-click to set a start, right double-click to set an end. Selections get distinct colors and can be highlighted, deleted individually, or cleared.
- **Three export modes**: separate files per segment, all segments merged into one file, or the whole buffer. Exports are keyframe-aligned and remuxed without re-encoding.
- **Keyframe navigation**: jump to the previous or next keyframe.
- **OBS integration**: buffer duration comes from OBS' native replay buffer setting, files go to the configured recording folder, and encoders are reused from the active output or the OBS profile.
- **Mirrored hotkeys**: the native replay buffer start/stop bindings are copied on load and kept in sync afterwards.

> The cache holds encoded packets, so memory usage is roughly `bitrate × duration`. The native replay buffer does not need to be enabled; enabling both doubles memory usage.

### Download and Installation

#### Getting the plugin

- Download the archive for your platform from [GitHub Releases](https://github.com/DuLerWeil/obs-replay-pro/releases), e.g. `obs-replay-pro-1.0.0-windows-x64.zip`.
- If no release is available, use a GitHub Actions build artifact or build from source (see below).
- Built against OBS Studio 33.0.3. Use the same or a newer OBS version; older versions are untested.

#### Windows

The archive uses the standard OBS plugin layout:

```text
obs-replay-pro/
├─ bin/64bit/obs-replay-pro.dll
└─ data/locale/{en-US,zh-CN}.ini
```

Choose one:

- **System-wide**
  - `bin/64bit/obs-replay-pro.dll` → `C:\Program Files\obs-studio\obs-plugins\64bit\`
  - `data/locale\*.ini` → `C:\Program Files\obs-studio\data\obs-plugins\obs-replay-pro\locale\`
  - Alternatively copy the whole `obs-replay-pro` folder into `C:\ProgramData\obs-studio\plugins\`.
- **Per-user** (OBS 28+, recommended, no admin rights)
  - Copy the whole `obs-replay-pro` folder into `%APPDATA%\obs-studio\plugins\`, keeping the `bin/64bit` and `data` structure.

#### macOS

Copy `obs-replay-pro.plugin` from the archive to:

```text
~/Library/Application Support/obs-studio/plugins/
```

#### Linux

```text
~/.config/obs-studio/plugins/obs-replay-pro/bin/64bit/obs-replay-pro.so
~/.config/obs-studio/plugins/obs-replay-pro/data/locale/*.ini
```

Restart OBS afterwards. `Help → Log Files` should contain `OBS Replay Pro loaded successfully`.

### Configuration

1. **Buffer duration**
   `Settings → Output → Replay Buffer → Maximum Replay Time`. The plugin reads this value verbatim (whether or not the native replay buffer is enabled). Default is 60 seconds; 30 seconds to a few minutes works well. A shorter keyframe interval gives finer selection alignment; OBS' default of about 2 seconds is fine.

2. **Output folder**
   `Settings → Output → Recording → Recording Path`. Exports are written there: whole-buffer saves use `YYYY-MM-DD HH-MM-SS.mp4`, separate segments append `_trimmed_1`, `_trimmed_2`, …, and merged saves append `_merged`. Colliding names get numeric suffixes.

3. **Encoder**
   Encoder selection order: active recording output → streaming output → native replay buffer output → encoder configured in the OBS profile → fallback x264 (CBR 8000 kbps). To use NVENC / AMF / QSV / VideoToolbox, configure and test recording in OBS first.

4. **Open the dock**
   `View → Docks → OBS Replay Pro`. The dock can be docked or floating; the button at the top right collapses the selections panel, and that state is persisted.

5. **Start buffering**
   Click the round power light at the top left: green means running, red means stopped. You can also use `Settings → Hotkeys → Start/Stop the replay buffer`; the plugin copies the native replay buffer bindings on load and re-syncs them every 2 seconds.

### Interface and Interaction

#### Layout

```text
┌────────────────────────────────────────────┐
│ ● power                          collapse ▤│
│                                            │
│              replay preview                │
│                                            │
│                              ┌───────────┐ │
│                              │ selections│ │
│                              │   list    │ │
│                              │  exports  │ │
│                              └───────────┘ │
├────────────────────────────────────────────┤
│  ⏮   ▶/⏸   ⏭                              │
│  ────────●─────[clip]────────◆──────────   │
│         playhead          live edge        │
└────────────────────────────────────────────┘
```

- **Power light**: start/stop the buffer. Timeline and export controls are disabled while stopped.
- **Preview**: shows the latest frame while buffering; shows a placeholder when stopped.
- **Collapse button**: show/hide the selections panel.
- **Transport**: previous keyframe, play/pause, next keyframe.
- **Timeline**: the orange stretch is buffered media, the white triangle is the playhead, and the orange triangle marks the buffer start. Ruler labels and readouts are offsets from now (`00:00` = now, `-mm:ss` = past, `+mm:ss` = reserved future).
- **Selections panel**: each row lists start/end offsets and duration; the × on the right deletes it. The three buttons at the bottom are the export modes.

#### Timeline gestures

| Action | Result |
| --- | --- |
| Left click / drag | Move the playhead and refresh the preview (drag to scrub) |
| Mouse wheel | Zoom around the cursor; zooming all the way out returns to the full buffer |
| Right-drag | Pan the zoomed timeline |
| Left double-click | Create a selection from that point to the live edge; repeated double-clicks reuse and rewrite the live-following selection instead of stacking |
| Shift + drag | Create a selection between press and release; if the last selection still follows the live edge, its start is moved instead |
| Right double-click | Set the end of the last selection there and stop it from following the live edge |
| Double-click the playhead | Snap the nearer selection endpoint to the keyframe under the playhead |
| Double-click the empty area right of live | Left: jump to live edge; right: clear all selections |
| Delete | Delete the selection selected in the list |

Hovering or selecting a row highlights the matching band. A selection whose end has not been set keeps following the live edge; a right double-click commits the end and leaves follow mode.

#### Playback and seeking

- Preview playback is muted and video-only, paced by wall clock. If decoding falls behind, the effective frame rate drops instead of skipping keyframes.
- Playback stops at the live edge. Drag the playhead or use previous/next keyframe to reposition.
- Preview decoding starts from the nearest keyframe at or before the requested time, so seeking between keyframes still shows a frame immediately.
- Play/pause affects preview only; it never changes the cache or interrupts an export.

#### Export rules

| Button | Behavior |
| --- | --- |
| Save segments separately | One file per selection, named with `_trimmed_1`, `_trimmed_2`, … suffixes |
| Save segments merged | All selections concatenated into one file named with a `_merged` suffix |
| Save whole buffer | Export the entire buffered range |

- The buffer must be running and the range must still exist in the cache; evicted ranges report "Selection range is not available in the buffer".
- Starts snap to the nearest keyframe at or before the selection start. Ends snap to the nearest keyframe, extending only when that keyframe is later than the end, by at most half a keyframe interval. The first frame is always decodable and the tail is complete.
- The exported range is pinned during the job so new data cannot evict it. Muxing runs on a separate thread/helper process while buffering and previewing continue.
- Only one export runs at a time; a second click reports "Another replay export is already running".
- The panel reports "Export finished" on success and the corresponding error on failure.

### Design Overview

#### Layers

```text
┌─────────────────────────────────────────────────┐
│ Qt dock: replay-dock / replay-timeline           │
│  preview, timeline, selection list, export       │
└───────────────┬─────────────────────────────────┘
                │ proc_handler (calldata interface)
┌───────────────┴─────────────────────────────────┐
│ Output layer: replay-output.c                    │
│  packet cache, GOP eviction, snapshots, pin,     │
│  export scheduling                               │
├─────────────────────────────────────────────────┤
│ Cache layer: replay-buffer.c                     │
│  encoded packet queue, range snapshots,          │
│  keyframe index                                  │
├─────────────────────────────────────────────────┤
│ Decoder layer: replay-frame-decoder.c            │
│  private decode context, sws colour conversion,  │
│  on-demand frame extraction                      │
└─────────────────────────────────────────────────┘
```

- **Output layer** registers `obs_replay_pro` (`OBS_OUTPUT_AV | ENCODED | MULTI_TRACK | CAN_PAUSE`). OBS hands it encoded packets; it keeps them in memory and only spawns a mux helper when exporting.
- **Cache layer** stores packets in order and evicts whole GOPs from the oldest keyframe, so the head of the cache is always decodable. A keyframe index powers endpoint alignment and keyframe navigation. Range snapshots reference-count packets, so exports are stable while the live cache keeps rolling.
- **Decoder layer** owns a separate decoder and `SwsContext` for the preview, decoding from the nearest preceding keyframe and returning one RGB image to the UI.
- **UI layer** talks to the output only through `proc_handler` calldata commands (`get_replay_info`, `find_replay_keyframe`, `request_replay_full_frame`, `export_replay_selections`, `start_replay_playback`, …). It never touches cache structures, so the plugin still works as a headless buffer with `-DENABLE_QT=OFF`.

#### Key decisions

1. **Cache encoded packets, not raw frames.** The buffer is an encoded output that reuses OBS' encoders. Memory scales with bitrate, exports need no transcode, and the GPU encoder is shared with recording/streaming whenever possible.
2. **GOP-aligned eviction and clipping.** Eviction starts at keyframes, so every position in the cache is independently decodable. Export endpoints snap to keyframes, extending the end only when necessary and by at most half a keyframe interval.
3. **Snapshots plus pinning for consistency.** Each selection becomes a referenced packet snapshot, and the full export range is pinned before muxing starts. A long export is unaffected by eviction.
4. **Out-of-process muxing.** OBS' bundled ffmpeg-mux helper writes packets with their original PTS/DTS, avoiding blocking I/O inside OBS. A failed export only fails that file. Merged export feeds all snapshots into one mux job in timeline order.
5. **Preview/playback decoupled from buffering.** Preview requests carry an incrementing `request_id` and are collected by a UI timer. Playback is wall-clock paced with a lead limit; when decoding lags, frame rate drops rather than skipping frames. Preview is always muted to avoid conflicting with OBS monitoring.
6. **Stay consistent with native settings.** Duration comes from `RecRBTime`, the folder from the native recording path, and the encoder falls back through active output → profile → x264. Start/stop hotkeys mirror the native replay buffer bindings, so there is only one set of settings to learn.
7. **State and lifetime.** The dock polls buffer and export status every 50 ms. The output is created on first start; stopping hands the cache, preview player, and decoder to a background retire thread for wholesale release, so the encoding thread never frees packets one by one. Buffered content is no longer exportable after stopping — start buffering again to export. The collapsed state is stored in `[obs-replay-pro] selection_collapsed` in the active profile.

### Building from Source

Dependencies (Qt6, FFmpeg, etc.) are downloaded into `.deps` by the CMake presets.

**Windows** (Visual Studio 2026, Windows SDK 10.0.26100, CMake ≥ 3.28):

```powershell
cmake --preset windows-x64
cmake --build --preset windows-x64 --config RelWithDebInfo --parallel
cmake --install build_x64 --prefix release/RelWithDebInfo --config RelWithDebInfo
```

**macOS** (Xcode, universal):

```bash
cmake --preset macos
cmake --build --preset macos --config RelWithDebInfo
cmake --install build_macos --prefix release/RelWithDebInfo --config RelWithDebInfo
```

**Ubuntu** (Ninja):

```bash
cmake --preset ubuntu-x86_64
cmake --build --preset ubuntu-x86_64
cmake --install build_x86_64 --prefix release/RelWithDebInfo
```

The install tree under `release/<config>/obs-replay-pro/` mirrors the layout described above. CI uses the `*-ci-*` presets with warnings-as-errors; they are not intended for local development.

### License

GPL-2.0-or-later. See [LICENSE](LICENSE).
