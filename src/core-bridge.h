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

#ifdef __cplusplus
}
#endif
