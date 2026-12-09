# OBS Replay Pro · OBS 高级回放

一个为 OBS Studio 提供「回放缓存 + 时间轴剪辑」的插件：在后台持续缓存已编码的画面，随时在停靠面板里预览、框选片段，并把选区无损导出为视频文件。

[简体中文](#简体中文) · [English](#english)

---

## 简体中文

### 功能简述

- **独立回放缓存**：插件注册自己的输出 `obs_replay_pro`，只缓存编码后的音视频包，不写盘、不转码，也不打断正在进行的录制或推流。
- **实时预览**：停靠面板内嵌回放画面，可沿时间轴任意定位；播放为静音预览，导出文件保留原音频。
- **时间轴**：以「现在」（直播沿）为原点，左侧是已缓存的历史，右侧预留少量未来空间；滚轮缩放、右键拖拽平移，缓存窗口、播放头、选区同步显示。
- **多选区剪辑**：Shift 拖拽框选、双击设起点、右键双击定终点，支持多个不同颜色的选区，可在列表中高亮、逐条删除或清空。
- **三种导出**：分段独立保存、分段合并保存、整段缓存保存。导出按关键帧对齐并直接封装，不重新编码，画质与直播一致。
- **关键帧跳转**：上一关键帧 / 下一关键帧，方便快速定位到可剪辑的边界。
- **与 OBS 原生设置联动**：缓存时长沿用原生回放缓存设置，文件写入选定的录制目录，编码器优先复用 OBS 当前输出或配置的硬件编码器。
- **热键镜像**：加载时复制并持续同步 OBS 原生「回放缓存」的开始/停止快捷键，已有习惯无需重设。

> 缓存只保存编码包，内存占用约等于「码率 × 缓存时长」。原生回放缓存无需开启；若同时开启，会额外占用一份内存。

### 下载与安装

#### 获取插件

- 从 [GitHub Releases](https://github.com/DuLerWeil/obs-replay-pro/releases) 下载对应平台的压缩包，例如 `obs-replay-pro-1.0.0-windows-x64.zip`。
- 若暂无发布包，可在仓库的 GitHub Actions 构建产物中下载，或参考下文「从源码构建」自行编译。
- 插件基于 OBS Studio 33.0.3 构建，请使用同代或更新的 OBS；更旧版本未经验证。

#### Windows

压缩包内是标准的 OBS 插件目录结构：

```text
obs-replay-pro/
├─ bin/64bit/obs-replay-pro.dll
└─ data/locale/{en-US,zh-CN}.ini
```

任选一种安装方式：

- **全局安装**（所有用户）
  - `bin/64bit/obs-replay-pro.dll` → `C:\Program Files\obs-studio\obs-plugins\64bit\`
  - `data/locale\*.ini` → `C:\Program Files\obs-studio\data\obs-plugins\obs-replay-pro\locale\`
  - 或者直接把整个 `obs-replay-pro` 文件夹复制到 `C:\ProgramData\obs-studio\plugins\`（OBS 会按 `bin/64bit` + `data` 结构加载）。
- **用户安装**（OBS 28+，推荐，无需管理员权限）
  - 把整个 `obs-replay-pro` 文件夹复制到 `%APPDATA%\obs-studio\plugins\`，保持 `bin/64bit` 与 `data` 的相对结构不变。

#### macOS

把压缩包中的 `obs-replay-pro.plugin` 复制到：

```text
~/Library/Application Support/obs-studio/plugins/
```

#### Linux

把 `obs-replay-pro.so` 与语言文件放到用户插件目录：

```text
~/.config/obs-studio/plugins/obs-replay-pro/bin/64bit/obs-replay-pro.so
~/.config/obs-studio/plugins/obs-replay-pro/data/locale/*.ini
```

安装完成后重启 OBS，在「帮助 → 日志文件」中应能看到 `OBS Replay Pro loaded successfully`。

### 配置步骤

1. **设置缓存时长**
   OBS「设置 → 输出 → 回放缓存 → 最大回放时间」。插件会原样读取该值（无论原生回放缓存是否启用），默认 60 秒，可按需设为 30 秒到数分钟。
   关键帧间隔越短，选区两端可对齐的精度越高，建议保持 OBS 默认的 2 秒左右。

2. **确认保存目录**
   OBS「设置 → 输出 → 录像 → 录制路径」。导出的 `.mp4` 会写入该目录：全段保存为 `YYYY-MM-DD HH-MM-SS.mp4`，分段保存加 `_trimmed_1` 等后缀，合并保存加 `_merged`；重名时自动追加序号。

3. **确认编码器**
   插件按以下顺序选择编码器：正在运行的录像输出 → 推流输出 → 原生回放缓存输出 → OBS 配置文件中设置的编码器 → 兜底 x264（CBR 8000 kbps）。若希望使用 NVENC / AMF / QSV / VideoToolbox，先在 OBS 中正常配置并测试录像即可。

4. **打开停靠面板**
   OBS「视图 → 停靠窗口 → OBS高级回放」。面板可停靠、浮动，顶部右侧按钮可折叠选区面板，折叠状态会随配置文件保存。

5. **开始缓存**
   点击面板左上角的圆形电源灯：绿色表示缓存运行中，红色表示已停止。也可以用「设置 → 热键」中的「开始/停止回放缓存」控制（插件在加载时复制原生回放缓存热键的绑定，并每 2 秒同步一次设置中的改动）。

### 详细交互说明

#### 面板布局

```text
┌────────────────────────────────────────────┐
│ ● 电源灯                        折叠按钮 ▤ │
│                                            │
│              回放预览画面                  │
│                                            │
│                              ┌───────────┐ │
│                              │ 选区面板  │ │
│                              │ 选区列表  │ │
│                              │ 三种导出  │ │
│                              └───────────┘ │
├────────────────────────────────────────────┤
│  ⏮   ▶/⏸   ⏭                              │
│  ────────●─────[选区]────────◆──────────   │
│         播放头                直播沿       │
└────────────────────────────────────────────┘
```

- **电源灯**：开始 / 停止缓存。缓存停止时，时间轴与导出按钮不可用。
- **预览区**：缓存运行且尚未定位时显示最新画面；停止后显示占位文字。
- **折叠按钮**：展开 / 收起右侧选区面板。
- **播放控制**：上一关键帧、播放 / 暂停、下一关键帧。
- **时间轴**：橙色段为已缓存区间，白色三角为播放头，橙色三角为缓存起点；刻度与读数都以「距离现在多久」表示（`00:00` 为现在，`-mm:ss` 为过去，`+mm:ss` 为预留的未来）。
- **选区面板**：列出每个选区的起止偏移与时长；行右侧的叉号删除该选区，底部三个按钮对应三种导出方式。

#### 时间轴操作

| 操作 | 效果 |
| --- | --- |
| 左键单击 / 拖动 | 移动播放头并刷新预览（拖动即拖动定位） |
| 滚轮 | 以光标位置为中心缩放时间轴；缩到最小时恢复完整缓存视图 |
| 右键按住拖动 | 平移缩放后的时间轴，拖动方向与内容移动方向相反 |
| 双击左键 | 从该位置到直播沿创建一个选区；重复双击会复用并改写仍贴着直播沿的那个选区，不会堆叠 |
| Shift + 拖拽 | 从按下位置拖到松开位置创建选区；若最后一个选区仍贴着直播沿，则直接修改它的起点 |
| 右键双击 | 把最后一个选区的终点定在该位置，此后该选区不再跟随直播沿 |
| 双击播放头 | 把较近的选区端点吸附到播放头所在的关键帧 |
| 双击直播沿右侧空白 | 左键：跳回直播沿；右键：清空全部选区 |
| Delete | 删除列表中当前选中的选区 |

选区在列表中悬停或选中时会高亮对应的色带。起点未显式设置终点时，右端自动跟随直播沿（直播进行中持续延展）；一旦用右键双击定下终点，就退出跟随。

#### 播放与定位

- 播放为静音预览，只解码视频帧，按墙钟节奏推进；解码跟不上时会降低实际帧率，而不会跳关键帧。
- 播放到直播沿会停留在当前最新画面；拖动播放头或点击「上一/下一关键帧」可重新定位。
- 预览从所选时刻最近的关键帧开始解码，因此定位到关键帧之间也能立即出画。
- 播放 / 暂停只影响预览，不会改变缓存内容，也不会中断导出。

#### 导出规则

| 按钮 | 说明 |
| --- | --- |
| 分段独立保存 | 每个选区写一个文件，文件名追加 `_trimmed_1`、`_trimmed_2` 等后缀 |
| 分段合并保存 | 把所有选区按时间顺序拼接进同一个文件，文件名追加 `_merged` |
| 全段保存 | 保存当前缓存中的完整区间 |

- 导出前需要缓存处于运行状态，且选中的区间在缓存中仍可用；缓存已淘汰的区间会提示「所选区间在当前缓存中不可用」。
- 起点自动对齐到其所在或之前最近的关键帧，终点对齐到最近关键帧（仅当该关键帧晚于终点时向后延长，最多延长半个关键帧间隔），保证文件首帧可解码、末端画面完整。
- 导出过程中会临时固定（pin）相关缓存区间，避免被新数据淘汰；导出在独立线程/辅助进程中完成，缓存继续运行，可继续预览。
- 同一时间只允许一个导出任务，重复点击会提示「已有导出任务正在运行」。
- 导出完成后在面板底部显示「导出完成」，失败时显示对应错误。

### 回放功能设计方案

#### 分层结构

```text
┌─────────────────────────────────────────────────┐
│ Qt 停靠面板 replay-dock / replay-timeline        │
│  预览、时间轴、选区列表、导出按钮                 │
└───────────────┬─────────────────────────────────┘
                │ proc_handler（calldata 字符串接口）
┌───────────────┴─────────────────────────────────┐
│ 输出层 replay-output.c                           │
│  编码包缓存、GOP 淘汰、快照、pin、导出调度         │
├─────────────────────────────────────────────────┤
│ 缓存层 replay-buffer.c                           │
│  编码包队列、区间快照、关键帧索引                  │
├─────────────────────────────────────────────────┤
│ 解码层 replay-frame-decoder.c                    │
│  独立解码上下文、sws 色彩转换、按请求取帧           │
└─────────────────────────────────────────────────┘
```

- **输出层**：注册 `obs_replay_pro` 输出（`OBS_OUTPUT_AV | ENCODED | MULTI_TRACK | CAN_PAUSE`）。OBS 把编码后的包交给它，它不启动封装进程，只维护内存缓存；导出时才把包交给辅助封装进程。
- **缓存层**：按时间顺序保存编码包，并按 GOP 从最旧的关键帧开始淘汰，保证缓存头部始终可解码；同时维护关键帧索引，供端点对齐和「上一/下一关键帧」使用。区间快照对包做引用计数，导出期间即使原缓存继续滚动也不受影响。
- **解码层**：为预览单独持有一套解码器与 `SwsContext`，从目标时刻之前最近的关键帧解码到目标帧；只输出一张 RGB 图给界面，不参与导出。
- **界面层**：所有跨层调用都通过 `proc_handler` 的 `calldata` 完成（`get_replay_info`、`find_replay_keyframe`、`request_replay_full_frame`、`export_replay_selections`、`start_replay_playback` 等），界面层不直接触碰缓存结构体，因此 `-DENABLE_QT=OFF` 时插件仍可作为纯缓存输出工作。

#### 关键设计决策

1. **只缓存编码包，不缓存原始帧**
   回放缓存本身是一个 encoded output，直接复用 OBS 的编码器输出。这样内存开销与码率成正比，导出零转码，也不会与录制/推流争抢 GPU 编码资源（优先复用同一个编码器）。

2. **GOP 对齐的淘汰与选区**
   淘汰以关键帧为边界，缓存中任意位置都能独立解码；导出端点向关键帧对齐，避免输出文件出现花屏或无法起播。终点只在必要时向后延长，且最多半个关键帧间隔，尽量贴近用户选择。

3. **快照 + pin 保证导出一致性**
   每个选区先生成包引用快照，再把整个导出区间 pin 住，随后才启动封装。即使导出耗时较长、缓存继续写入并淘汰旧数据，导出内容也不会变化。

4. **独立辅助进程封装**
   复用 OBS 自带的 ffmpeg-mux 辅助进程，按原始 PTS/DTS 写入包，避免在 OBS 进程内做阻塞式 IO；封装失败只影响当前文件，不会中断缓存本身。合并导出把所有快照交给同一个 mux job，按选区顺序连续写入。

5. **预览与播放解耦于缓存写入**
   预览请求带自增 `request_id`，异步解码完成后由 UI 定时器取图；播放按墙钟推进并设前导上限，解码落后时降帧而不是跳帧，保证画面连续。预览始终静音，避免与 OBS 监听输出冲突。

6. **与原生配置保持一致**
   缓存时长读取当前配置文件的 `RecRBTime`，目录取原生录制路径，编码器按「运行中的输出 → 配置文件 → x264」逐级回退；启动/停止热键在加载时复制原生回放缓存的绑定。这样用户不需要学习第二套参数，也不会出现插件与 OBS 设置各说各话的情况。

7. **状态与生命周期**
   面板每 50 ms 轮询缓存与导出状态；输出在首次开始缓存时创建，停止时由后台线程整体释放缓存、预览播放器与解码器，避免在编码线程里逐包回收造成卡顿。停止后缓存内容不可再导出，需重新开始缓存。折叠状态写入当前配置文件的 `[obs-replay-pro] selection_collapsed`，重启后恢复。

### 从源码构建

依赖由 CMake preset 自动下载到 `.deps`，无需手动安装 Qt6 / FFmpeg。

**Windows**（Visual Studio 2026 + Windows SDK 10.0.26100 + CMake ≥ 3.28）：

```powershell
cmake --preset windows-x64
cmake --build --preset windows-x64 --config RelWithDebInfo --parallel
cmake --install build_x64 --prefix release/RelWithDebInfo --config RelWithDebInfo
```

**macOS**（Xcode，Universal）：

```bash
cmake --preset macos
cmake --build --preset macos --config RelWithDebInfo
cmake --install build_macos --prefix release/RelWithDebInfo --config RelWithDebInfo
```

**Ubuntu**（Ninja）：

```bash
cmake --preset ubuntu-x86_64
cmake --build --preset ubuntu-x86_64
cmake --install build_x86_64 --prefix release/RelWithDebInfo
```

安装产物位于 `release/<配置>/obs-replay-pro/`，按上文目录结构复制到 OBS 即可。CI 使用 `windows-ci-x64` 等 preset，开启了「警告即错误」，本地开发不建议使用。

### 许可

GPL-2.0-or-later，详见 [LICENSE](LICENSE)。

---

## English

A replay-buffer and timeline-editing plugin for OBS Studio. It keeps encoded video in memory, lets you preview and mark clips on a dock timeline, and exports the selections losslessly.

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
