# In-process GoUI migration

## Process and UI ownership

The GOUI host is part of `core`, which is built as the Go C shared library
loaded by the OBS plugin. The plugin starts and stops it through the existing
C ABI bridge. The window and the OBS plugin therefore share one process and
address space. There is no standalone desktop executable, named pipe, socket,
or serialized IPC control/data channel.

GOUI owns its own native UI thread. The host locks that goroutine to its OS
thread for the lifetime of `ui.Run`. Calls that update UI state must be
dispatched with GOUI's `App.Post` / `App.Sync`; OBS encoder, audio, and video
callbacks must never mutate widgets directly.

The plugin no longer discovers, links, or compiles Qt. The legacy
Qt dock and timeline sources have been removed. The in-process GOUI host is
currently built as a Go shared library on Windows; OBS orchestration is driven
by a plain C++ controller registered with libobs tick callbacks. There is no
Qt widget, Qt timer, Qt image, or Qt compatibility fallback in the plugin
target. If the Go core cannot be loaded, the plugin logs that GOUI controls are
unavailable rather than silently starting a second UI implementation.

In GOUI mode, the visible window exposes start/stop buffer, save replay,
export-all, five-second backward/forward seeking, and return-to-live actions.
Timeline navigation is dispatched to the OBS controller thread and applied to
the existing Go dock model; the GOUI process never reads OBS-owned media memory. A Qt-free `ReplayController` owns OBS output creation, encoder binding,
buffer start/stop, save/export actions, seeking, and dock-state publication.
It polls the Go action queue from an OBS tick callback and publishes a compact
snapshot through the in-process C ABI. The current controller uses a basic
x264/AAC encoder configuration; full OBS profile encoder parity and frontend
hotkey mirroring still need to be restored. The controller is an initial
Qt-free functional slice, not yet a full replacement for every former dock
feature. Playback/preview and clip selection
are not yet exposed in GOUI.

## Media ownership

Encoded packets continue to enter the replay cache through the existing
`obs_output_info.encoded_packet` callback. The cache/export path uses
`obs_encoder_packet_ref()` and `obs_encoder_packet_release()`; the UI must
not copy encoded payloads or retain an unreferenced packet pointer.

Raw media is a separate OBS capture path. The `raw_video`, `raw_audio`, and
`raw_audio2` members of `obs_output_info` apply to non-encoded outputs, so
they cannot simply be added to the current `OBS_OUTPUT_ENCODED` replay output.
To observe raw media while preserving encoded packets, use OBS's independent
raw-video and raw-audio callback registration APIs.

Raw callback frame planes are borrowed callback data, not durable reference-
counted objects. A pointer received by a callback must not be retained and
consumed later by the GOUI thread. Any asynchronous consumer needs an explicit
ownership strategy: a copy into a bounded native buffer pool, or a backend-
specific GPU resource handle with synchronization and a lifetime guarantee.
A true zero-copy preview requires the latter; passing the borrowed CPU pointers
through a Go handle does not make their lifetime longer.

The plugin registers OBS raw video and all mixer-track raw audio callbacks.
They only mark whether each callback has been observed at least once since
module load, and the GOUI status panel displays that telemetry. The borrowed
frame/audio pointers are not retained or copied. This is a lifecycle-safe
capture probe, not a media transport or preview.

The encoded packet path is already reference-counted. The raw-frame/GPU
interop path is not yet implemented in this migration. Until it is, the GOUI
preview remains an integration placeholder and must not be treated as a
zero-copy preview implementation.

## Current migration status

- [x] Remove the standalone desktop module and IPC protocol/client.
- [x] Link GOUI into the Go core shared library.
- [x] Export GOUI start/stop through the plugin C ABI.
- [x] Remove Qt discovery/linking, Qt dock/timeline sources, and Qt fallback from the plugin target.
- [x] Feed basic buffer/playback/export snapshots into GOUI controls through the in-process C ABI.
- [x] Register independent OBS raw audio/video callbacks and expose callback-observed telemetry in GOUI.
- [ ] Implement lifetime-safe GPU frame sharing for preview (GOUI currently exposes image.Image, so a native texture interop/custom renderer is still required).
- [x] Move start/stop buffer, save replay, export-all, and timeline seek actions to the Qt-free OBS controller.
- [ ] Move timeline, clip selection, and playback/preview controls to GOUI.
- [x] Remove all Qt source files and Qt build dependencies from the plugin.
- [ ] Restore OBS-profile encoder selection and native replay hotkey mirroring in the Qt-free controller.
- [ ] Move clip selection and playback/preview controls to GOUI.
- [ ] Extend the Go shared-library bridge beyond Windows.
