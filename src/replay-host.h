#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The Go panel (core/internal/panel) owns every piece of UI state; libobs stays
 * here. The two sides talk through one dispatch entry point: the plugin hands
 * its `replay_host_call` to the core, the core calls it with an op and a pair of
 * fixed-layout request/reply structs.
 *
 * Keep the op list and the struct layouts in sync with core/internal/panel/host.go.
 * Both files are compiled from this repository and the core only reads the
 * pointers for the duration of one call. */

enum replay_host_op {
	/* Text. */
	REPLAY_HOST_OP_TEXT = 1,
	/* Settings the panel paints with and persists. */
	REPLAY_HOST_OP_SETTINGS = 2,
	REPLAY_HOST_OP_SET_COLLAPSED = 3,
	/* Buffer lifecycle: toggle starts or stops the replay buffer output. */
	REPLAY_HOST_OP_TOGGLE_BUFFER = 4,
	REPLAY_HOST_OP_BUFFER = 5,
	REPLAY_HOST_OP_SET_MAX_TIME = 6,
	/* Re-reads the cache duration and the export folder from the profile. */
	REPLAY_HOST_OP_SYNC = 7,
	/* Preview decode. */
	REPLAY_HOST_OP_REQUEST_FRAME = 8,
	REPLAY_HOST_OP_COPY_FRAME = 9,
	REPLAY_HOST_OP_NEXT_FRAME = 10,
	/* Playback session. */
	REPLAY_HOST_OP_PLAYER_START = 11,
	REPLAY_HOST_OP_PLAYER_STOP = 12,
	/* Export. */
	REPLAY_HOST_OP_EXPORT = 13,
	REPLAY_HOST_OP_EXPORT_STATUS = 14,
	/* Keyframe lookup: direction -1 previous, 0 nearest, 1 next. */
	REPLAY_HOST_OP_KEYFRAME = 15,
	REPLAY_HOST_OP_SHUTDOWN = 16,
};

/* Returned by replay_host_call when the plugin side is not available. */
#define REPLAY_HOST_UNAVAILABLE (-1)

struct replay_host_text_in {
	const char *key;
};

struct replay_host_text_out {
	/* Module text of the key, or the key itself. Static storage. */
	const char *text;
};

struct replay_host_settings_out {
	int64_t max_time_usec;
	/* REPLAY_EXPORT_* of src/replay-interface.h. */
	int32_t export_state;
	int32_t export_error;
	/* The selections card starts collapsed when the user left it that way. */
	int32_t collapsed;
	int32_t reserved;
	/* Folder the export writes to, UTF-8. */
	char output_dir[1024];
};

struct replay_host_collapsed_in {
	int32_t collapsed;
	int32_t reserved;
};

struct replay_host_buffer_out {
	int32_t active;
	int32_t reserved;
	int64_t start_usec;
	int64_t end_usec;
	int64_t max_time_usec;
};

struct replay_host_max_time_in {
	int64_t usec;
};

struct replay_host_frame_in {
	/* RGBA8888 destination, or NULL to only peek at the frame header. */
	void *dst;
	int64_t capacity;
	uint64_t request_id;
	int64_t target_usec;
};

struct replay_host_frame_out {
	int64_t size;
	int64_t dts_usec;
	/* REPLAY_FRAME_* or REPLAY_PLAYBACK_* of src/replay-interface.h. */
	int32_t status;
	int32_t width;
	int32_t height;
	int32_t reserved;
};

struct replay_host_frame_request {
	uint64_t request_id;
	int64_t usec;
};

struct replay_host_accepted_out {
	int32_t accepted;
	int32_t reserved;
};

struct replay_host_export_in {
	/* Start/end pairs in the cache's microsecond clock. */
	const int64_t *ranges;
	int32_t count;
	/* One of the REPLAY_HOST_EXPORT_* modes below. */
	int32_t mode;
};

/* Each range becomes its own file. */
#define REPLAY_HOST_EXPORT_SEPARATE 0
/* Every range is concatenated into one file. */
#define REPLAY_HOST_EXPORT_MERGE 1
/* The whole buffer is written, ranges is ignored. */
#define REPLAY_HOST_EXPORT_ALL 2

struct replay_host_export_out {
	/* REPLAY_EXPORT_* of src/replay-interface.h, or REPLAY_EXPORT_ERR_*. */
	int32_t state;
	int32_t error;
};

struct replay_host_keyframe_in {
	int64_t usec;
	int32_t direction;
	int32_t reserved;
};

struct replay_host_keyframe_out {
	int64_t dts_usec;
	/* Index of the keyframe on the output's keyframe list. */
	int32_t ordinal;
	int32_t reserved;
};

typedef int32_t (*replay_host_call_fn)(int32_t op, const void *in, void *out);

/* Implemented by the plugin, called by the core. */
int32_t replay_host_call(int32_t op, const void *in, void *out);

/* Registers the tools menu entry, the native hotkeys and the core panel. Call
 * once the frontend is up. */
void replay_host_install(void);

/* Undoes replay_host_install(). The core stops the panel and the buffer. */
void replay_host_uninstall(void);

#ifdef __cplusplus
}
#endif
