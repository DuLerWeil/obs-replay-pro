#pragma once

/* Constants shared by the replay output (plugins/obs-ffmpeg) and the frontend
 * that drives it through the output's proc_handler.
 *
 * The proc protocol is private to OBS: it is not part of the libobs ABI and is
 * not installed for third-party plugins. Keeping the names and numbers in one
 * header at least keeps the two sides from drifting apart. */

/* proc_handler operation names. */
#define REPLAY_PROC_SAVE "save"
#define REPLAY_PROC_GET_LAST_REPLAY "get_last_replay"
#define REPLAY_PROC_GET_INFO "get_replay_info"
#define REPLAY_PROC_FIND_KEYFRAME "find_replay_keyframe"
#define REPLAY_PROC_FIND_PREV_KEYFRAME "find_prev_replay_keyframe"
#define REPLAY_PROC_FIND_NEXT_KEYFRAME "find_next_replay_keyframe"
#define REPLAY_PROC_REQUEST_FULL_FRAME "request_replay_full_frame"
#define REPLAY_PROC_COPY_FULL_FRAME "copy_replay_full_frame"
#define REPLAY_PROC_EXPORT_SELECTION "export_replay_selection"
#define REPLAY_PROC_EXPORT_SELECTIONS "export_replay_selections"
#define REPLAY_PROC_GET_EXPORT_STATUS "get_replay_export_status"
/* Applies new rolling-window limits without restarting the buffer. The output
 * settings are updated as well, so the next start keeps them. */
#define REPLAY_PROC_SET_LIMITS "set_replay_limits"
/* Sequential playback of the buffered frames. The player keeps its decoder
 * state between frames, so unlike the single-frame preview it decodes each
 * packet once. */
#define REPLAY_PROC_PLAYER_START "start_replay_playback"
#define REPLAY_PROC_PLAYER_STOP "stop_replay_playback"
#define REPLAY_PROC_PLAYER_NEXT_FRAME "next_replay_playback_frame"

/* Returned by the find_* keyframe procs when no keyframe matches. */
#define REPLAY_INVALID_ORDINAL (-1)

/* get_replay_export_status.state */
enum replay_export_state {
	REPLAY_EXPORT_IDLE = 0,
	REPLAY_EXPORT_RUNNING = 1,
	REPLAY_EXPORT_DONE = 2,
	REPLAY_EXPORT_FAILED = 3,
};

/* Actions queued by the Fyne UI and consumed on the OBS controller thread. */
enum replay_ui_action {
	REPLAY_UI_ACTION_NONE = 0,
	REPLAY_UI_ACTION_TOGGLE_BUFFER = 1,
	REPLAY_UI_ACTION_SAVE_REPLAY = 2,
	REPLAY_UI_ACTION_TOGGLE_PLAYBACK = 3,
	REPLAY_UI_ACTION_EXPORT_ALL = 4,
	REPLAY_UI_ACTION_SEEK_BACKWARD = 5,
	REPLAY_UI_ACTION_SEEK_FORWARD = 6,
	REPLAY_UI_ACTION_GO_LIVE = 7,
};

/* export_replay_selections.mode */
enum replay_export_mode {
	REPLAY_EXPORT_MODE_SEPARATE = 0,
	REPLAY_EXPORT_MODE_MERGE = 1,
};

/* export_replay_selection.result and get_replay_export_status.error */
enum replay_export_error {
	REPLAY_EXPORT_ERR_NONE = 0,
	REPLAY_EXPORT_ERR_INVALID = 1,
	REPLAY_EXPORT_ERR_BUSY = 2,
	REPLAY_EXPORT_ERR_INACTIVE = 3,
	REPLAY_EXPORT_ERR_WRITE = 4,
};

/* copy_replay_full_frame.status */
enum replay_frame_status {
	REPLAY_FRAME_PENDING = 0,
	REPLAY_FRAME_READY = 1,
	REPLAY_FRAME_FAILED = 2,
};

/* next_replay_playback_frame.status: the player ran out of buffered frames at
 * the moment of the call. The caller decides when to stop. */
enum replay_playback_status {
	REPLAY_PLAYBACK_PENDING = 0,
	REPLAY_PLAYBACK_READY = 1,
	REPLAY_PLAYBACK_END = 2,
	REPLAY_PLAYBACK_FAILED = 3,
};
