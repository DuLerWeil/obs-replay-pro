#pragma once

#include <stdbool.h>
#include <stddef.h>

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

/* True when the core library was found and every entry point resolved. */
bool replay_core_available(void);

/* Version string of the loaded core, or an empty string when unavailable. */
const char *replay_core_version(void);

/* Returns the ffmpeg-mux arguments (argv[0] excluded) as a NUL separated,
 * NUL terminated buffer and stores its length in *len. NULL on failure. */
const char *replay_core_build_mux_args(const struct replay_core_mux_request *request, size_t *len);

/* Releases a buffer returned by replay_core_build_mux_args. */
void replay_core_free_args(const char *args);

#ifdef __cplusplus
}
#endif
