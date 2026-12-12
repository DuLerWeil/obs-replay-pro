// Command obs-replay-core is the Go core of OBS Replay Pro.
//
// It is built as a C shared library (-buildmode=c-shared) and loaded on demand
// by src/core-bridge.c. The C/C++ side keeps everything that needs libobs or
// Qt; this side owns the replay logic that does not: the ffmpeg-mux command
// line, the packet plan of an export and the interaction model of the timeline
// widget.
package main

/*
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

// Keep these layouts in sync with src/core-bridge.h.
typedef struct replay_core_video_track {
	const char *codec;
	int bitrate;
	int width;
	int height;
	int color_primaries;
	int color_trc;
	int colorspace;
	int color_range;
	int chroma_location;
	int max_luminance;
	int fps_num;
	int fps_den;
	int codec_tag;
} replay_core_video_track;

typedef struct replay_core_audio_track {
	const char *codec;
	const char *name;
	int bitrate;
	int sample_rate;
	int frame_size;
	int priming_samples;
	int channels;
} replay_core_audio_track;

typedef struct replay_core_mux_request {
	const char *path;
	const char *stream_key;
	const char *muxer_settings;
	const replay_core_video_track *video;
	const replay_core_audio_track *audio;
	int audio_count;
} replay_core_mux_request;

typedef struct replay_core_packet_meta {
	int64_t dts_usec;
	int64_t dts;
	int64_t pts;
	int64_t timebase_den;
	int32_t packet_type;
	uint32_t track_idx;
} replay_core_packet_meta;

typedef struct replay_core_prepared_packet {
	int32_t source_index;
	int32_t reserved;
	int64_t dts_usec;
	int64_t dts;
	int64_t pts;
} replay_core_prepared_packet;

// Timeline contract mirrored from src/core-bridge.h.
typedef struct replay_core_timeline_selection {
	int64_t start_usec;
	int64_t end_usec;
} replay_core_timeline_selection;

typedef struct replay_core_timeline_state {
	int64_t range_start;
	int64_t range_end;
	int64_t playhead;
	int64_t max_duration;
	int64_t zoom_span;
	int64_t axis_end;
	int32_t highlighted;
	int32_t hover;
	int32_t selection_follows_live;
	int32_t selection_count;
} replay_core_timeline_state;

typedef struct replay_core_timeline_effects {
	int32_t changed;
	int32_t playhead_changed;
	int32_t selections_changed;
	int32_t go_live;
	int32_t marker_clicked;
	int32_t cursor;
} replay_core_timeline_effects;

typedef struct replay_core_timeline_event {
	int32_t x;
	int32_t y;
	int32_t width;
	int32_t axis_y;
	int32_t button;
	int32_t buttons;
	int32_t modifiers;
	int64_t now_ms;
	int32_t double_click_ms;
	int32_t drag_distance;
} replay_core_timeline_event;

// Dock contract mirrored from src/core-bridge.h.
typedef struct replay_core_dock_state {
	int64_t buffer_start;
	int64_t buffer_end;
	int64_t max_duration_usec;
	int64_t playhead;
	int32_t buffer_active;
	int32_t follow_live;
	int32_t playing;
	int32_t preview_pending;
	int32_t export_state;
	int32_t export_error;
	int32_t selection_count;
	int32_t can_play;
	int32_t can_seek_keyframe;
	int32_t can_export_separate;
	int32_t can_export_merge;
	int32_t can_export_all;
	int32_t can_clear;
} replay_core_dock_state;

typedef struct replay_core_dock_effects {
	int32_t changed;
	int32_t range_changed;
	int32_t playhead_changed;
	int32_t max_duration_changed;
	int32_t reset_zoom;
	int32_t clear_preview;
	int32_t stop_player;
	int32_t play_request;
	int32_t frame_due;
	int32_t status_cleared;
	int32_t status_changed;
	int32_t preview_request;
	int32_t playback_interval_ms;
	int64_t range_start;
	int64_t range_end;
	int64_t playhead_usec;
	int64_t max_duration_usec;
	int64_t play_start_usec;
	int64_t preview_usec;
	uint64_t preview_request_id;
} replay_core_dock_effects;

typedef struct replay_core_dock_row {
	int64_t start_usec;
	int64_t end_usec;
	int64_t span_usec;
	int32_t index;
	int32_t reserved;
} replay_core_dock_row;

typedef struct replay_core_dock_range {
	int64_t start_usec;
	int64_t end_usec;
} replay_core_dock_range;
*/
import "C"

import (
	"runtime/cgo"

	"github.com/DuLerWeil/obs-replay-pro/core/internal/replayui"
	"sync"
	"unsafe"

	"github.com/DuLerWeil/obs-replay-pro/core/internal/dockmodel"
	"github.com/DuLerWeil/obs-replay-pro/core/internal/exportplan"
	"github.com/DuLerWeil/obs-replay-pro/core/internal/muxargs"
	"github.com/DuLerWeil/obs-replay-pro/core/internal/timelinemodel"
)

var (
	versionOnce sync.Once
	versionPtr  *C.char
)

//export replay_core_ui_start
func replay_core_ui_start() C.int32_t {
	if err := replayui.Start(); err != nil {
		return 0
	}
	return 1
}

//export replay_core_ui_stop
func replay_core_ui_stop() {
	replayui.Stop()
}

//export replay_core_ui_update_media_state
func replay_core_ui_update_media_state(videoActive C.int32_t, audioActive C.int32_t) {
	replayui.UpdateMediaState(videoActive != 0, audioActive != 0)
}

//export replay_core_ui_update_dock_state
func replay_core_ui_update_dock_state(bufferActive C.int32_t, bufferStart C.int64_t, bufferEnd C.int64_t,
	maxDuration C.int64_t, playhead C.int64_t, playing C.int32_t, exportState C.int32_t,
	exportError C.int32_t, selectionCount C.int32_t) {
	replayui.UpdateDockState(replayui.DockSnapshot{
		BufferActive:   bufferActive != 0,
		BufferStart:    int64(bufferStart),
		BufferEnd:      int64(bufferEnd),
		MaxDuration:    int64(maxDuration),
		Playhead:       int64(playhead),
		Playing:        playing != 0,
		ExportState:    int32(exportState),
		ExportError:    int32(exportError),
		SelectionCount: int32(selectionCount),
	})
}

//export replay_core_ui_take_action
func replay_core_ui_take_action() C.int32_t {
	return C.int32_t(replayui.TakeAction())
}

//export replay_core_version
func replay_core_version() *C.char {
	versionOnce.Do(func() {
		versionPtr = C.CString(muxargs.Version)
	})
	return versionPtr
}

//export replay_core_build_mux_args
func replay_core_build_mux_args(request *C.replay_core_mux_request, outLen *C.size_t) *C.char {
	if request == nil || outLen == nil {
		return nil
	}
	*outLen = 0

	converted := muxargs.Request{
		Path:          C.GoString(request.path),
		StreamKey:     C.GoString(request.stream_key),
		MuxerSettings: C.GoString(request.muxer_settings),
	}

	if video := request.video; video != nil {
		converted.Video = &muxargs.Video{
			Codec:          C.GoString(video.codec),
			Bitrate:        int(video.bitrate),
			Width:          int(video.width),
			Height:         int(video.height),
			ColorPrimaries: int(video.color_primaries),
			ColorTRC:       int(video.color_trc),
			ColorSpace:     int(video.colorspace),
			ColorRange:     int(video.color_range),
			ChromaLocation: int(video.chroma_location),
			MaxLuminance:   int(video.max_luminance),
			FPSNum:         int(video.fps_num),
			FPSDen:         int(video.fps_den),
			CodecTag:       int(video.codec_tag),
		}
	}

	if count := int(request.audio_count); count > 0 && request.audio != nil {
		converted.Audio = make([]muxargs.Audio, count)
		for i, track := range unsafe.Slice(request.audio, count) {
			converted.Audio[i] = muxargs.Audio{
				Codec:          C.GoString(track.codec),
				Name:           C.GoString(track.name),
				Bitrate:        int(track.bitrate),
				SampleRate:     int(track.sample_rate),
				FrameSize:      int(track.frame_size),
				PrimingSamples: int(track.priming_samples),
				Channels:       int(track.channels),
			}
		}
	}

	args, err := muxargs.Build(converted)
	if err != nil {
		return nil
	}

	encoded := muxargs.Encode(args)
	buffer := C.malloc(C.size_t(len(encoded)))
	if buffer == nil {
		return nil
	}
	copy(unsafe.Slice((*byte)(buffer), len(encoded)), encoded)

	*outLen = C.size_t(len(encoded))
	return (*C.char)(buffer)
}

//export replay_core_free_args
func replay_core_free_args(args *C.char) {
	C.free(unsafe.Pointer(args))
}

//export replay_core_plan_packets
func replay_core_plan_packets(packets *C.replay_core_packet_meta, count C.size_t, baseOffsetUsec C.int64_t,
	outCount *C.size_t) *C.replay_core_prepared_packet {
	if outCount != nil {
		*outCount = 0
	}
	if packets == nil || count == 0 || outCount == nil {
		return nil
	}

	metas := unsafe.Slice(packets, int(count))
	converted := make([]exportplan.Packet, len(metas))
	for i, meta := range metas {
		converted[i] = exportplan.Packet{
			Type:        int32(meta.packet_type),
			TrackIdx:    uint32(meta.track_idx),
			DtsUsec:     int64(meta.dts_usec),
			Dts:         int64(meta.dts),
			Pts:         int64(meta.pts),
			TimebaseDen: int64(meta.timebase_den),
		}
	}

	plan := exportplan.Plan(converted, int64(baseOffsetUsec))
	if len(plan) == 0 {
		return nil
	}

	buffer := C.malloc(C.size_t(len(plan)) * C.size_t(unsafe.Sizeof(C.replay_core_prepared_packet{})))
	if buffer == nil {
		return nil
	}

	out := unsafe.Slice((*C.replay_core_prepared_packet)(buffer), len(plan))
	for i, entry := range plan {
		out[i].source_index = C.int32_t(entry.SourceIndex)
		out[i].dts_usec = C.int64_t(entry.DtsUsec)
		out[i].dts = C.int64_t(entry.Dts)
		out[i].pts = C.int64_t(entry.Pts)
	}

	*outCount = C.size_t(len(plan))
	return (*C.replay_core_prepared_packet)(buffer)
}

/* ------------------------------------------------------------ timeline bridge */

// timelineModel resolves the cgo handle the Qt shell keeps for its widget.
func timelineModel(handle C.uintptr_t) *timelinemodel.Model {
	if handle == 0 {
		return nil
	}

	model, _ := cgo.Handle(uintptr(handle)).Value().(*timelinemodel.Model)
	return model
}

func boolToInt32(value bool) C.int32_t {
	if value {
		return 1
	}
	return 0
}

func writeTimelineEffects(out *C.replay_core_timeline_effects, effects timelinemodel.Effects) {
	if out == nil {
		return
	}

	out.changed = boolToInt32(effects.Changed)
	out.playhead_changed = boolToInt32(effects.PlayheadChanged)
	out.selections_changed = boolToInt32(effects.SelectionsChanged)
	out.go_live = boolToInt32(effects.GoLive)
	out.marker_clicked = boolToInt32(effects.MarkerClicked)
	out.cursor = C.int32_t(effects.Cursor)
}

func convertTimelineEvent(event *C.replay_core_timeline_event) timelinemodel.Event {
	if event == nil {
		return timelinemodel.Event{}
	}

	return timelinemodel.Event{
		X:             int(event.x),
		Y:             int(event.y),
		Width:         int(event.width),
		AxisY:         int(event.axis_y),
		Button:        int(event.button),
		Buttons:       int(event.buttons),
		Modifiers:     int(event.modifiers),
		NowMs:         int64(event.now_ms),
		DoubleClickMs: int(event.double_click_ms),
		DragDistance:  int(event.drag_distance),
	}
}

//export replay_core_timeline_create
func replay_core_timeline_create() C.uintptr_t {
	return C.uintptr_t(cgo.NewHandle(timelinemodel.New()))
}

//export replay_core_timeline_destroy
func replay_core_timeline_destroy(handle C.uintptr_t) {
	if handle == 0 {
		return
	}

	cgo.Handle(uintptr(handle)).Delete()
}

//export replay_core_timeline_snapshot
func replay_core_timeline_snapshot(handle C.uintptr_t, out *C.replay_core_timeline_state) {
	if out == nil {
		return
	}

	model := timelineModel(handle)
	if model == nil {
		*out = C.replay_core_timeline_state{}
		return
	}

	snapshot := model.Snapshot()
	out.range_start = C.int64_t(snapshot.RangeStart)
	out.range_end = C.int64_t(snapshot.RangeEnd)
	out.playhead = C.int64_t(snapshot.Playhead)
	out.max_duration = C.int64_t(snapshot.MaxDuration)
	out.zoom_span = C.int64_t(snapshot.ZoomSpan)
	out.axis_end = C.int64_t(snapshot.AxisEnd)
	out.highlighted = C.int32_t(snapshot.Highlighted)
	out.hover = C.int32_t(snapshot.Hover)
	out.selection_follows_live = boolToInt32(snapshot.SelectionFollowsLive)
	out.selection_count = C.int32_t(len(snapshot.Selections))
}

//export replay_core_timeline_selections
func replay_core_timeline_selections(handle C.uintptr_t, out *C.replay_core_timeline_selection,
	capacity C.int32_t) C.int32_t {
	model := timelineModel(handle)
	if model == nil {
		return 0
	}

	selections := model.Selections()
	if out != nil && capacity > 0 {
		count := len(selections)
		if int(capacity) < count {
			count = int(capacity)
		}

		target := unsafe.Slice(out, count)
		for i := 0; i < count; i++ {
			target[i].start_usec = C.int64_t(selections[i].StartUsec)
			target[i].end_usec = C.int64_t(selections[i].EndUsec)
		}
	}

	return C.int32_t(len(selections))
}

//export replay_core_timeline_set_range
func replay_core_timeline_set_range(handle C.uintptr_t, startUsec C.int64_t, endUsec C.int64_t,
	nowMs C.int64_t, out *C.replay_core_timeline_effects) {
	model := timelineModel(handle)
	if model == nil {
		writeTimelineEffects(out, timelinemodel.NewEffects())
		return
	}

	writeTimelineEffects(out, model.SetRange(int64(startUsec), int64(endUsec), int64(nowMs)))
}

//export replay_core_timeline_set_playhead
func replay_core_timeline_set_playhead(handle C.uintptr_t, usec C.int64_t,
	out *C.replay_core_timeline_effects) {
	model := timelineModel(handle)
	if model == nil {
		writeTimelineEffects(out, timelinemodel.NewEffects())
		return
	}

	writeTimelineEffects(out, model.SetPlayhead(int64(usec)))
}

//export replay_core_timeline_set_max_duration
func replay_core_timeline_set_max_duration(handle C.uintptr_t, usec C.int64_t,
	out *C.replay_core_timeline_effects) {
	model := timelineModel(handle)
	if model == nil {
		writeTimelineEffects(out, timelinemodel.NewEffects())
		return
	}

	writeTimelineEffects(out, model.SetMaxDuration(int64(usec)))
}

//export replay_core_timeline_reset_zoom
func replay_core_timeline_reset_zoom(handle C.uintptr_t, out *C.replay_core_timeline_effects) {
	model := timelineModel(handle)
	if model == nil {
		writeTimelineEffects(out, timelinemodel.NewEffects())
		return
	}

	writeTimelineEffects(out, model.ResetZoom())
}

//export replay_core_timeline_set_selections
func replay_core_timeline_set_selections(handle C.uintptr_t, selections *C.replay_core_timeline_selection,
	count C.int32_t, out *C.replay_core_timeline_effects) {
	model := timelineModel(handle)
	if model == nil {
		writeTimelineEffects(out, timelinemodel.NewEffects())
		return
	}

	converted := make([]timelinemodel.Selection, 0, int(count))
	if selections != nil && count > 0 {
		for _, selection := range unsafe.Slice(selections, int(count)) {
			converted = append(converted, timelinemodel.Selection{
				StartUsec: int64(selection.start_usec),
				EndUsec:   int64(selection.end_usec),
			})
		}
	}

	writeTimelineEffects(out, model.SetSelections(converted))
}

//export replay_core_timeline_remove_selection
func replay_core_timeline_remove_selection(handle C.uintptr_t, index C.int32_t,
	out *C.replay_core_timeline_effects) {
	model := timelineModel(handle)
	if model == nil {
		writeTimelineEffects(out, timelinemodel.NewEffects())
		return
	}

	writeTimelineEffects(out, model.RemoveSelection(int(index)))
}

//export replay_core_timeline_clear_selections
func replay_core_timeline_clear_selections(handle C.uintptr_t, out *C.replay_core_timeline_effects) {
	model := timelineModel(handle)
	if model == nil {
		writeTimelineEffects(out, timelinemodel.NewEffects())
		return
	}

	writeTimelineEffects(out, model.ClearSelections())
}

//export replay_core_timeline_set_highlighted
func replay_core_timeline_set_highlighted(handle C.uintptr_t, index C.int32_t,
	out *C.replay_core_timeline_effects) {
	model := timelineModel(handle)
	if model == nil {
		writeTimelineEffects(out, timelinemodel.NewEffects())
		return
	}

	writeTimelineEffects(out, model.SetHighlighted(int(index)))
}

//export replay_core_timeline_move_selection_endpoint
func replay_core_timeline_move_selection_endpoint(handle C.uintptr_t, usec C.int64_t,
	out *C.replay_core_timeline_effects) {
	model := timelineModel(handle)
	if model == nil {
		writeTimelineEffects(out, timelinemodel.NewEffects())
		return
	}

	writeTimelineEffects(out, model.MoveSelectionEndpoint(int64(usec)))
}

//export replay_core_timeline_mouse_press
func replay_core_timeline_mouse_press(handle C.uintptr_t, event *C.replay_core_timeline_event,
	out *C.replay_core_timeline_effects) {
	model := timelineModel(handle)
	if model == nil {
		writeTimelineEffects(out, timelinemodel.NewEffects())
		return
	}

	writeTimelineEffects(out, model.MousePress(convertTimelineEvent(event)))
}

//export replay_core_timeline_mouse_move
func replay_core_timeline_mouse_move(handle C.uintptr_t, event *C.replay_core_timeline_event,
	out *C.replay_core_timeline_effects) {
	model := timelineModel(handle)
	if model == nil {
		writeTimelineEffects(out, timelinemodel.NewEffects())
		return
	}

	writeTimelineEffects(out, model.MouseMove(convertTimelineEvent(event)))
}

//export replay_core_timeline_mouse_release
func replay_core_timeline_mouse_release(handle C.uintptr_t, event *C.replay_core_timeline_event,
	out *C.replay_core_timeline_effects) {
	model := timelineModel(handle)
	if model == nil {
		writeTimelineEffects(out, timelinemodel.NewEffects())
		return
	}

	writeTimelineEffects(out, model.MouseRelease(convertTimelineEvent(event)))
}

//export replay_core_timeline_mouse_double_click
func replay_core_timeline_mouse_double_click(handle C.uintptr_t, event *C.replay_core_timeline_event,
	out *C.replay_core_timeline_effects) {
	model := timelineModel(handle)
	if model == nil {
		writeTimelineEffects(out, timelinemodel.NewEffects())
		return
	}

	writeTimelineEffects(out, model.MouseDoubleClick(convertTimelineEvent(event)))
}

//export replay_core_timeline_wheel
func replay_core_timeline_wheel(handle C.uintptr_t, delta C.int32_t, x C.int32_t, width C.int32_t,
	out *C.replay_core_timeline_effects) {
	model := timelineModel(handle)
	if model == nil {
		writeTimelineEffects(out, timelinemodel.NewEffects())
		return
	}

	writeTimelineEffects(out, model.Wheel(int(delta), int(x), int(width)))
}

//export replay_core_timeline_leave
func replay_core_timeline_leave(handle C.uintptr_t, out *C.replay_core_timeline_effects) {
	model := timelineModel(handle)
	if model == nil {
		writeTimelineEffects(out, timelinemodel.NewEffects())
		return
	}

	writeTimelineEffects(out, model.Leave())
}

/* ------------------------------------------------------------ dock bridge */

// dockModel resolves the cgo handle the Qt dock keeps for its panel state.
func dockModel(handle C.uintptr_t) *dockmodel.Model {
	if handle == 0 {
		return nil
	}

	model, _ := cgo.Handle(uintptr(handle)).Value().(*dockmodel.Model)
	return model
}

func writeDockEffects(out *C.replay_core_dock_effects, effects dockmodel.Effects) {
	if out == nil {
		return
	}

	out.changed = boolToInt32(effects.Changed)
	out.range_changed = boolToInt32(effects.RangeChanged)
	out.playhead_changed = boolToInt32(effects.PlayheadChanged)
	out.max_duration_changed = boolToInt32(effects.MaxDurationChanged)
	out.reset_zoom = boolToInt32(effects.ResetZoom)
	out.clear_preview = boolToInt32(effects.ClearPreview)
	out.stop_player = boolToInt32(effects.StopPlayer)
	out.play_request = boolToInt32(effects.PlayRequest)
	out.frame_due = boolToInt32(effects.FrameDue)
	out.status_cleared = boolToInt32(effects.StatusCleared)
	out.status_changed = boolToInt32(effects.StatusChanged)
	out.preview_request = boolToInt32(effects.PreviewRequest)
	out.playback_interval_ms = C.int32_t(effects.IntervalMs)
	out.range_start = C.int64_t(effects.RangeStart)
	out.range_end = C.int64_t(effects.RangeEnd)
	out.playhead_usec = C.int64_t(effects.Playhead)
	out.max_duration_usec = C.int64_t(effects.MaxDuration)
	out.play_start_usec = C.int64_t(effects.PlayStartUsec)
	out.preview_usec = C.int64_t(effects.PreviewUsec)
	out.preview_request_id = C.uint64_t(effects.PreviewRequestID)
}

//export replay_core_dock_create
func replay_core_dock_create(timeline C.uintptr_t) C.uintptr_t {
	var source dockmodel.SelectionSource
	if model := timelineModel(timeline); model != nil {
		source = model
	}

	return C.uintptr_t(cgo.NewHandle(dockmodel.New(source)))
}

//export replay_core_dock_destroy
func replay_core_dock_destroy(handle C.uintptr_t) {
	if handle == 0 {
		return
	}

	cgo.Handle(uintptr(handle)).Delete()
}

//export replay_core_dock_snapshot
func replay_core_dock_snapshot(handle C.uintptr_t, out *C.replay_core_dock_state) {
	if out == nil {
		return
	}

	model := dockModel(handle)
	if model == nil {
		*out = C.replay_core_dock_state{}
		return
	}

	snapshot := model.Snapshot()
	out.buffer_start = C.int64_t(snapshot.BufferStart)
	out.buffer_end = C.int64_t(snapshot.BufferEnd)
	out.max_duration_usec = C.int64_t(snapshot.MaxDuration)
	out.playhead = C.int64_t(snapshot.Playhead)
	out.buffer_active = boolToInt32(snapshot.BufferActive)
	out.follow_live = boolToInt32(snapshot.FollowLive)
	out.playing = boolToInt32(snapshot.Playing)
	out.preview_pending = boolToInt32(snapshot.PreviewPending)
	out.export_state = C.int32_t(snapshot.ExportState)
	out.export_error = C.int32_t(snapshot.ExportError)
	out.selection_count = C.int32_t(snapshot.SelectionCount)
	out.can_play = boolToInt32(snapshot.CanPlay)
	out.can_seek_keyframe = boolToInt32(snapshot.CanSeekKeyframe)
	out.can_export_separate = boolToInt32(snapshot.CanExportSeparate)
	out.can_export_merge = boolToInt32(snapshot.CanExportMerge)
	out.can_export_all = boolToInt32(snapshot.CanExportAll)
	out.can_clear = boolToInt32(snapshot.CanClear)
}

//export replay_core_dock_set_max_time
func replay_core_dock_set_max_time(handle C.uintptr_t, usec C.int64_t, out *C.replay_core_dock_effects) {
	model := dockModel(handle)
	if model == nil {
		writeDockEffects(out, dockmodel.NewEffects())
		return
	}

	writeDockEffects(out, model.SetMaxTime(int64(usec)))
}

//export replay_core_dock_sync_buffer
func replay_core_dock_sync_buffer(handle C.uintptr_t, active C.int32_t, startUsec C.int64_t, endUsec C.int64_t,
	maxTimeUsec C.int64_t, out *C.replay_core_dock_effects) {
	model := dockModel(handle)
	if model == nil {
		writeDockEffects(out, dockmodel.NewEffects())
		return
	}

	effects := model.SyncBuffer(active != 0, int64(startUsec), int64(endUsec), int64(maxTimeUsec))
	writeDockEffects(out, effects)
}

//export replay_core_dock_seek
func replay_core_dock_seek(handle C.uintptr_t, usec C.int64_t, nowMs C.int64_t,
	out *C.replay_core_dock_effects) {
	model := dockModel(handle)
	if model == nil {
		writeDockEffects(out, dockmodel.NewEffects())
		return
	}

	writeDockEffects(out, model.SeekTo(int64(usec), int64(nowMs)))
}

//export replay_core_dock_scrub
func replay_core_dock_scrub(handle C.uintptr_t, usec C.int64_t, nowMs C.int64_t,
	out *C.replay_core_dock_effects) {
	model := dockModel(handle)
	if model == nil {
		writeDockEffects(out, dockmodel.NewEffects())
		return
	}

	writeDockEffects(out, model.Scrub(int64(usec), int64(nowMs)))
}

//export replay_core_dock_go_live
func replay_core_dock_go_live(handle C.uintptr_t, nowMs C.int64_t, out *C.replay_core_dock_effects) {
	model := dockModel(handle)
	if model == nil {
		writeDockEffects(out, dockmodel.NewEffects())
		return
	}

	writeDockEffects(out, model.GoLive(int64(nowMs)))
}

//export replay_core_dock_tick_preview
func replay_core_dock_tick_preview(handle C.uintptr_t, nowMs C.int64_t, visible C.int32_t,
	out *C.replay_core_dock_effects) {
	model := dockModel(handle)
	if model == nil {
		writeDockEffects(out, dockmodel.NewEffects())
		return
	}

	writeDockEffects(out, model.TickPreview(int64(nowMs), visible != 0))
}

//export replay_core_dock_set_preview_pending
func replay_core_dock_set_preview_pending(handle C.uintptr_t, pending C.int32_t) {
	if model := dockModel(handle); model != nil {
		model.SetPreviewPending(pending != 0)
	}
}

//export replay_core_dock_toggle_playback
func replay_core_dock_toggle_playback(handle C.uintptr_t, nowMs C.int64_t,
	out *C.replay_core_dock_effects) {
	model := dockModel(handle)
	if model == nil {
		writeDockEffects(out, dockmodel.NewEffects())
		return
	}

	writeDockEffects(out, model.TogglePlayback(int64(nowMs)))
}

//export replay_core_dock_playback_started
func replay_core_dock_playback_started(handle C.uintptr_t, accepted C.int32_t, nowNs C.int64_t,
	out *C.replay_core_dock_effects) {
	model := dockModel(handle)
	if model == nil {
		writeDockEffects(out, dockmodel.NewEffects())
		return
	}

	writeDockEffects(out, model.PlaybackStarted(accepted != 0, int64(nowNs)))
}

//export replay_core_dock_stop_playback
func replay_core_dock_stop_playback(handle C.uintptr_t, out *C.replay_core_dock_effects) {
	model := dockModel(handle)
	if model == nil {
		writeDockEffects(out, dockmodel.NewEffects())
		return
	}

	writeDockEffects(out, model.StopPlayback())
}

//export replay_core_dock_playback_target
func replay_core_dock_playback_target(handle C.uintptr_t, nowNs C.int64_t) C.int64_t {
	model := dockModel(handle)
	if model == nil {
		return 0
	}

	return C.int64_t(model.PlaybackTarget(int64(nowNs)))
}

//export replay_core_dock_playback_frame
func replay_core_dock_playback_frame(handle C.uintptr_t, nowMs C.int64_t, status C.int32_t, dtsUsec C.int64_t,
	targetUsec C.int64_t, width C.int64_t, height C.int64_t, size C.int64_t,
	out *C.replay_core_dock_effects) {
	model := dockModel(handle)
	if model == nil {
		writeDockEffects(out, dockmodel.NewEffects())
		return
	}

	effects := model.PlaybackFrame(int64(nowMs), int32(status), int64(dtsUsec), int64(targetUsec),
		int64(width), int64(height), int64(size))
	writeDockEffects(out, effects)
}

//export replay_core_dock_playback_advanced
func replay_core_dock_playback_advanced(handle C.uintptr_t, dtsUsec C.int64_t,
	out *C.replay_core_dock_effects) {
	model := dockModel(handle)
	if model == nil {
		writeDockEffects(out, dockmodel.NewEffects())
		return
	}

	writeDockEffects(out, model.PlaybackAdvanced(int64(dtsUsec)))
}

//export replay_core_dock_apply_export_status
func replay_core_dock_apply_export_status(handle C.uintptr_t, state C.int32_t, exportError C.int32_t,
	out *C.replay_core_dock_effects) {
	model := dockModel(handle)
	if model == nil {
		writeDockEffects(out, dockmodel.NewEffects())
		return
	}

	writeDockEffects(out, model.ApplyExportStatus(int32(state), int32(exportError)))
}

//export replay_core_dock_rows
func replay_core_dock_rows(handle C.uintptr_t, out *C.replay_core_dock_row, capacity C.int32_t) C.int32_t {
	model := dockModel(handle)
	if model == nil {
		return 0
	}

	rows := model.Rows()
	if out != nil && capacity > 0 {
		count := len(rows)
		if int(capacity) < count {
			count = int(capacity)
		}

		target := unsafe.Slice(out, count)
		for i := 0; i < count; i++ {
			target[i].start_usec = C.int64_t(rows[i].StartUsec)
			target[i].end_usec = C.int64_t(rows[i].EndUsec)
			target[i].span_usec = C.int64_t(rows[i].SpanUsec)
			target[i].index = C.int32_t(rows[i].Index)
		}
	}

	return C.int32_t(len(rows))
}

//export replay_core_dock_export_ranges
func replay_core_dock_export_ranges(handle C.uintptr_t, all C.int32_t, out *C.replay_core_dock_range,
	capacity C.int32_t) C.int32_t {
	model := dockModel(handle)
	if model == nil {
		return 0
	}

	ranges := model.ExportRanges(all != 0)
	if out != nil && capacity > 0 {
		count := len(ranges)
		if int(capacity) < count {
			count = int(capacity)
		}

		target := unsafe.Slice(out, count)
		for i := 0; i < count; i++ {
			target[i].start_usec = C.int64_t(ranges[i].StartUsec)
			target[i].end_usec = C.int64_t(ranges[i].EndUsec)
		}
	}

	return C.int32_t(len(ranges))
}

func main() {}
