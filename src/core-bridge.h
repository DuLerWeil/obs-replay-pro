#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Layout of the data handed to the Go core. Keep these structs in sync with
 * core/main.go; both sides are compiled from the same repository, and the core
 * only ever reads the pointers for the duration of one call. */
struct replay_core_video_track {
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
};

struct replay_core_audio_track {
	/* Codec of the track; the first track's codec is the file's audio codec. */
	const char *codec;
	/* Per-track name the helper calls "audio track name". */
	const char *name;
	int bitrate;
	int sample_rate;
	int frame_size;
	int priming_samples;
	int channels;
};

struct replay_core_mux_request {
	const char *path;
	const char *stream_key;
	const char *muxer_settings;
	const struct replay_core_video_track *video;
	const struct replay_core_audio_track *audio;
	int audio_count;
};

/* Timestamp side of one encoder packet, in snapshot order. */
struct replay_core_packet_meta {
	int64_t dts_usec;
	int64_t dts;
	int64_t pts;
	int64_t timebase_den;
	/* obs_encoder_type: 0 video, 1 audio. */
	int32_t packet_type;
	uint32_t track_idx;
};

/* One entry of the mux list: the source packet to write and the timestamps its
 * copy must carry. */
struct replay_core_prepared_packet {
	int32_t source_index;
	int32_t reserved;
	int64_t dts_usec;
	int64_t dts;
	int64_t pts;
};

/* True when the core library was found and every entry point resolved. */
bool replay_core_available(void);

/* Version string of the loaded core, or an empty string when unavailable. */
const char *replay_core_version(void);

/* Starts/stops the in-process GOUI window when the Go core is available. */
bool replay_core_ui_start(void);
void replay_core_ui_stop(void);
void replay_core_ui_update_media_state(bool video_active, bool audio_active);
void replay_core_ui_update_dock_state(int32_t buffer_active, int64_t buffer_start, int64_t buffer_end,
				      int64_t max_duration, int64_t playhead, int32_t playing,
				      int32_t export_state, int32_t export_error, int32_t selection_count);
int32_t replay_core_ui_take_action(void);

/* Returns the ffmpeg-mux arguments (argv[0] excluded) as a NUL separated,
 * NUL terminated buffer and stores its length in *len. NULL on failure. */
const char *replay_core_build_mux_args(const struct replay_core_mux_request *request, size_t *len);

/* Releases a buffer returned by replay_core_build_mux_args. */
void replay_core_free_args(const char *args);

/* Orders one snapshot for base_offset_usec and rebases every track so the
 * export starts at zero. Returns one entry per packet, sorted by dts_usec, and
 * stores the entry count in *out_count. NULL when the core is unavailable or
 * empty. Release the result with replay_core_free_args(). */
struct replay_core_prepared_packet *
replay_core_plan_packets(const struct replay_core_packet_meta *packets, size_t count, int64_t base_offset_usec,
			 size_t *out_count);

/* Releases the result of replay_core_plan_packets(). */
void replay_core_free_prepared(const struct replay_core_prepared_packet *prepared);

/* --------------------------------------------------------------- timeline */

/* One clip on the timeline, in the cache's microsecond clock. */
struct replay_core_timeline_selection {
	int64_t start_usec;
	int64_t end_usec;
};

/* Paint-side state. The Qt widget mirrors this after every call so its own
 * geometry helpers and ruler keep working on plain members. */
struct replay_core_timeline_state {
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
};

/* What a call changed. The shell turns the flags into signals, repaints and
 * cursor updates. cursor is -1 when it should stay as it is. */
struct replay_core_timeline_effects {
	int32_t changed;
	int32_t playhead_changed;
	int32_t selections_changed;
	int32_t go_live;
	int32_t marker_clicked;
	int32_t cursor;
};

/* One Qt input event. width is the widget width, axis_y the axis line; both
 * depend on the font metrics and therefore stay on the Qt side. */
struct replay_core_timeline_event {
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
};

/* Creates a model, or NULL when the core is unavailable. */
void *replay_core_timeline_create(void);
void replay_core_timeline_destroy(void *timeline);

void replay_core_timeline_snapshot(const void *timeline, struct replay_core_timeline_state *out);
/* Copies at most capacity clips and returns the total clip count. */
int32_t replay_core_timeline_selections(const void *timeline, struct replay_core_timeline_selection *out,
					int32_t capacity);

void replay_core_timeline_set_range(void *timeline, int64_t start_usec, int64_t end_usec, int64_t now_ms,
				    struct replay_core_timeline_effects *out);
void replay_core_timeline_set_playhead(void *timeline, int64_t usec, struct replay_core_timeline_effects *out);
void replay_core_timeline_set_max_duration(void *timeline, int64_t usec,
					   struct replay_core_timeline_effects *out);
void replay_core_timeline_reset_zoom(void *timeline, struct replay_core_timeline_effects *out);
void replay_core_timeline_set_selections(void *timeline, const struct replay_core_timeline_selection *selections,
					 int32_t count, struct replay_core_timeline_effects *out);
void replay_core_timeline_remove_selection(void *timeline, int32_t index, struct replay_core_timeline_effects *out);
void replay_core_timeline_clear_selections(void *timeline, struct replay_core_timeline_effects *out);
void replay_core_timeline_set_highlighted(void *timeline, int32_t index, struct replay_core_timeline_effects *out);
void replay_core_timeline_move_selection_endpoint(void *timeline, int64_t usec,
						  struct replay_core_timeline_effects *out);

void replay_core_timeline_mouse_press(void *timeline, const struct replay_core_timeline_event *event,
				      struct replay_core_timeline_effects *out);
void replay_core_timeline_mouse_move(void *timeline, const struct replay_core_timeline_event *event,
				     struct replay_core_timeline_effects *out);
void replay_core_timeline_mouse_release(void *timeline, const struct replay_core_timeline_event *event,
					struct replay_core_timeline_effects *out);
void replay_core_timeline_mouse_double_click(void *timeline, const struct replay_core_timeline_event *event,
					     struct replay_core_timeline_effects *out);
void replay_core_timeline_wheel(void *timeline, int32_t delta, int32_t x, int32_t width,
				struct replay_core_timeline_effects *out);
void replay_core_timeline_leave(void *timeline, struct replay_core_timeline_effects *out);

/* ------------------------------------------------------------------- dock */

/* Paint-side state of the replay dock. The Qt shell enables its controls and
 * mirrors the timeline from this. */
struct replay_core_dock_state {
	int64_t buffer_start;
	int64_t buffer_end;
	int64_t max_duration_usec;
	int64_t playhead;
	int32_t buffer_active;
	int32_t follow_live;
	int32_t playing;
	int32_t preview_pending;
	/* REPLAY_EXPORT_* of src/replay-interface.h. */
	int32_t export_state;
	int32_t export_error;
	int32_t selection_count;
	int32_t can_play;
	int32_t can_seek_keyframe;
	int32_t can_export_separate;
	int32_t can_export_merge;
	int32_t can_export_all;
	int32_t can_clear;
};

/* What one dock call changed. Flags turn into libobs procedure calls, timer
 * changes, timeline mirrors and paints. */
struct replay_core_dock_effects {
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
	/* 0 keeps the current timer interval. */
	int32_t playback_interval_ms;
	int64_t range_start;
	int64_t range_end;
	int64_t playhead_usec;
	int64_t max_duration_usec;
	int64_t play_start_usec;
	int64_t preview_usec;
	uint64_t preview_request_id;
};

/* One entry of the selections list, offset to the start of the buffer. */
struct replay_core_dock_row {
	int64_t start_usec;
	int64_t end_usec;
	int64_t span_usec;
	int32_t index;
	int32_t reserved;
};

/* One export range, in the cache's microsecond clock. */
struct replay_core_dock_range {
	int64_t start_usec;
	int64_t end_usec;
};

/* Creates the dock state on top of the timeline model, or NULL when the core is
 * unavailable. */
void *replay_core_dock_create(void *timeline);
void replay_core_dock_destroy(void *dock);

void replay_core_dock_snapshot(const void *dock, struct replay_core_dock_state *out);
void replay_core_dock_set_max_time(void *dock, int64_t usec, struct replay_core_dock_effects *out);
void replay_core_dock_sync_buffer(void *dock, int32_t active, int64_t start_usec, int64_t end_usec,
				  int64_t max_time_usec, struct replay_core_dock_effects *out);
void replay_core_dock_seek(void *dock, int64_t usec, int64_t now_ms, struct replay_core_dock_effects *out);
void replay_core_dock_scrub(void *dock, int64_t usec, int64_t now_ms, struct replay_core_dock_effects *out);
void replay_core_dock_go_live(void *dock, int64_t now_ms, struct replay_core_dock_effects *out);
void replay_core_dock_tick_preview(void *dock, int64_t now_ms, int32_t visible,
				   struct replay_core_dock_effects *out);
void replay_core_dock_set_preview_pending(void *dock, int32_t pending);
void replay_core_dock_toggle_playback(void *dock, int64_t now_ms, struct replay_core_dock_effects *out);
void replay_core_dock_playback_started(void *dock, int32_t accepted, int64_t now_ns,
				       struct replay_core_dock_effects *out);
void replay_core_dock_stop_playback(void *dock, struct replay_core_dock_effects *out);
int64_t replay_core_dock_playback_target(const void *dock, int64_t now_ns);
void replay_core_dock_playback_frame(void *dock, int64_t now_ms, int32_t status, int64_t dts_usec,
				     int64_t target_usec, int64_t width, int64_t height, int64_t size,
				     struct replay_core_dock_effects *out);
void replay_core_dock_playback_advanced(void *dock, int64_t dts_usec, struct replay_core_dock_effects *out);
void replay_core_dock_apply_export_status(void *dock, int32_t state, int32_t error,
					  struct replay_core_dock_effects *out);

/* Copies at most capacity rows and returns the total row count. */
int32_t replay_core_dock_rows(const void *dock, struct replay_core_dock_row *out, int32_t capacity);
/* Copies at most capacity export ranges and returns the total range count. */
int32_t replay_core_dock_export_ranges(const void *dock, int32_t all, struct replay_core_dock_range *out,
				       int32_t capacity);

#ifdef __cplusplus
}
#endif
