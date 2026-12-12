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

/* ------------------------------------------------------------------ panel */

/* One request from the panel thread into libobs; see src/replay-host.h for the
 * op list and the structs each op expects. */
typedef int32_t (*replay_core_host_call)(int32_t op, const void *in, void *out);

/* True when the loaded core can host the panel window. */
bool replay_core_ui_available(void);

/* Hands the panel its dispatch entry point and starts it. The panel keeps the
 * pointer, so it must stay valid until replay_core_ui_shutdown(). Returns false
 * when the core is unavailable. */
bool replay_core_ui_start(replay_core_host_call call);

/* Shows the panel window, creating it on first use. Safe to call from the
 * frontend thread. */
void replay_core_ui_toggle(void);

/* Closes the panel window and stops its thread. */
void replay_core_ui_shutdown(void);

#ifdef __cplusplus
}
#endif
