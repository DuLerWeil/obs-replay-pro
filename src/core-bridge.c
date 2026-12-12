#include "core-bridge.h"

#include <string.h>

/* The core is a Go shared library loaded on demand so a build without it (or a
 * broken installation) still leaves the plugin working through the built-in
 * argument assembly. Only Windows is wired up for now; the other platforms
 * report "unavailable" and take the fallback path. */
#ifdef _WIN32

#include <string.h>
#include <windows.h>
#include <wchar.h>

static const wchar_t core_dll_name[] = L"obs-replay-core.dll";
/* Only used to resolve the address of the module this code lives in. */
static const char core_marker;

typedef const char *(__cdecl *core_version_fn)(void);
typedef int32_t(__cdecl *core_ui_start_fn)(void);
typedef void(__cdecl *core_ui_stop_fn)(void);
typedef void(__cdecl *core_ui_media_state_fn)(int32_t, int32_t);
typedef void(__cdecl *core_ui_dock_state_fn)(int32_t, int64_t, int64_t, int64_t, int64_t, int32_t, int32_t, int32_t, int32_t);
typedef int32_t(__cdecl *core_ui_take_action_fn)(void);
typedef const char *(__cdecl *core_mux_args_fn)(const struct replay_core_mux_request *request, size_t *len);
typedef struct replay_core_prepared_packet *(__cdecl *core_plan_packets_fn)(const struct replay_core_packet_meta *packets,
									    size_t count, int64_t base_offset_usec,
									    size_t *out_count);
typedef void(__cdecl *core_free_fn)(const char *args);

typedef uintptr_t(__cdecl *core_timeline_create_fn)(void);
typedef void(__cdecl *core_timeline_destroy_fn)(uintptr_t handle);
typedef void(__cdecl *core_timeline_state_fn)(uintptr_t handle, struct replay_core_timeline_state *out);
typedef int32_t(__cdecl *core_timeline_selections_fn)(uintptr_t handle, struct replay_core_timeline_selection *out,
						      int32_t capacity);
typedef void(__cdecl *core_timeline_set_range_fn)(uintptr_t handle, int64_t start_usec, int64_t end_usec,
						  int64_t now_ms, struct replay_core_timeline_effects *out);
typedef void(__cdecl *core_timeline_set_time_fn)(uintptr_t handle, int64_t usec,
						 struct replay_core_timeline_effects *out);
typedef void(__cdecl *core_timeline_set_index_fn)(uintptr_t handle, int32_t index,
						  struct replay_core_timeline_effects *out);
typedef void(__cdecl *core_timeline_effects_fn)(uintptr_t handle, struct replay_core_timeline_effects *out);
typedef void(__cdecl *core_timeline_set_selections_fn)(uintptr_t handle,
						       const struct replay_core_timeline_selection *selections,
						       int32_t count, struct replay_core_timeline_effects *out);
typedef void(__cdecl *core_timeline_event_fn)(uintptr_t handle, const struct replay_core_timeline_event *event,
					      struct replay_core_timeline_effects *out);
typedef void(__cdecl *core_timeline_wheel_fn)(uintptr_t handle, int32_t delta, int32_t x, int32_t width,
					      struct replay_core_timeline_effects *out);

typedef uintptr_t(__cdecl *core_dock_create_fn)(uintptr_t timeline);
typedef void(__cdecl *core_dock_destroy_fn)(uintptr_t handle);
typedef void(__cdecl *core_dock_state_fn)(uintptr_t handle, struct replay_core_dock_state *out);
typedef void(__cdecl *core_dock_time_fn)(uintptr_t handle, int64_t usec, struct replay_core_dock_effects *out);
typedef void(__cdecl *core_dock_effects_fn)(uintptr_t handle, struct replay_core_dock_effects *out);
typedef void(__cdecl *core_dock_sync_fn)(uintptr_t handle, int32_t active, int64_t start_usec, int64_t end_usec,
					 int64_t max_time_usec, struct replay_core_dock_effects *out);
typedef void(__cdecl *core_dock_time_pair_fn)(uintptr_t handle, int64_t usec, int64_t now_ms,
					      struct replay_core_dock_effects *out);
typedef void(__cdecl *core_dock_now_fn)(uintptr_t handle, int64_t now_ms, struct replay_core_dock_effects *out);
typedef void(__cdecl *core_dock_tick_fn)(uintptr_t handle, int64_t now_ms, int32_t visible,
					 struct replay_core_dock_effects *out);
typedef void(__cdecl *core_dock_pending_fn)(uintptr_t handle, int32_t pending);
typedef void(__cdecl *core_dock_started_fn)(uintptr_t handle, int32_t accepted, int64_t now_ns,
					    struct replay_core_dock_effects *out);
typedef int64_t(__cdecl *core_dock_target_fn)(uintptr_t handle, int64_t now_ns);
typedef void(__cdecl *core_dock_frame_fn)(uintptr_t handle, int64_t now_ms, int32_t status, int64_t dts_usec,
					  int64_t target_usec, int64_t width, int64_t height, int64_t size,
					  struct replay_core_dock_effects *out);
typedef void(__cdecl *core_dock_status_fn)(uintptr_t handle, int32_t state, int32_t error,
					   struct replay_core_dock_effects *out);
typedef int32_t(__cdecl *core_dock_rows_fn)(uintptr_t handle, struct replay_core_dock_row *out, int32_t capacity);
typedef int32_t(__cdecl *core_dock_ranges_fn)(uintptr_t handle, int32_t all, struct replay_core_dock_range *out,
					      int32_t capacity);

static INIT_ONCE core_once = INIT_ONCE_STATIC_INIT;
static HMODULE core_module;
static core_version_fn core_version;
static core_ui_start_fn core_ui_start;
static core_ui_stop_fn core_ui_stop;
static core_ui_media_state_fn core_ui_update_media_state;
static core_ui_dock_state_fn core_ui_update_dock_state;
static core_ui_take_action_fn core_ui_take_action;
static core_mux_args_fn core_mux_args;
static core_plan_packets_fn core_plan_packets;
static core_free_fn core_free_args;
static core_timeline_create_fn core_timeline_create;
static core_timeline_destroy_fn core_timeline_destroy;
static core_timeline_state_fn core_timeline_state;
static core_timeline_selections_fn core_timeline_selections;
static core_timeline_set_range_fn core_timeline_set_range;
static core_timeline_set_time_fn core_timeline_set_playhead;
static core_timeline_set_time_fn core_timeline_set_max_duration;
static core_timeline_effects_fn core_timeline_reset_zoom;
static core_timeline_set_selections_fn core_timeline_set_selections;
static core_timeline_set_index_fn core_timeline_remove_selection;
static core_timeline_effects_fn core_timeline_clear_selections;
static core_timeline_set_index_fn core_timeline_set_highlighted;
static core_timeline_set_time_fn core_timeline_move_selection_endpoint;
static core_timeline_event_fn core_timeline_mouse_press;
static core_timeline_event_fn core_timeline_mouse_move;
static core_timeline_event_fn core_timeline_mouse_release;
static core_timeline_event_fn core_timeline_mouse_double_click;
static core_timeline_wheel_fn core_timeline_wheel;
static core_timeline_effects_fn core_timeline_leave;

static core_dock_create_fn core_dock_create;
static core_dock_destroy_fn core_dock_destroy;
static core_dock_state_fn core_dock_state;
static core_dock_time_fn core_dock_set_max_time;
static core_dock_sync_fn core_dock_sync_buffer;
static core_dock_time_pair_fn core_dock_seek;
static core_dock_time_pair_fn core_dock_scrub;
static core_dock_now_fn core_dock_go_live;
static core_dock_tick_fn core_dock_tick_preview;
static core_dock_pending_fn core_dock_set_preview_pending;
static core_dock_now_fn core_dock_toggle_playback;
static core_dock_started_fn core_dock_playback_started;
static core_dock_effects_fn core_dock_stop_playback;
static core_dock_target_fn core_dock_playback_target;
static core_dock_frame_fn core_dock_playback_frame;
static core_dock_time_fn core_dock_playback_advanced;
static core_dock_status_fn core_dock_apply_export_status;
static core_dock_rows_fn core_dock_rows;
static core_dock_ranges_fn core_dock_export_ranges;

static BOOL CALLBACK load_core(PINIT_ONCE once, PVOID parameter, PVOID *context)
{
	(void)once;
	(void)parameter;
	(void)context;

	wchar_t path[MAX_PATH];
	HMODULE self = NULL;
	DWORD len;
	wchar_t *filename;

	/* Resolve our own location first: the core sits next to the plugin in
	 * bin/64bit, and the plugin directory is not on the default DLL search
	 * path when OBS loads it by absolute path. */
	if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				(LPCWSTR)(const void *)&core_marker, &self)) {
		return TRUE;
	}

	len = GetModuleFileNameW(self, path, MAX_PATH);
	if (len == 0 || len >= MAX_PATH - 16) {
		return TRUE;
	}

	filename = wcsrchr(path, L'\\');
	if (!filename) {
		return TRUE;
	}

	if (sizeof(core_dll_name) / sizeof(core_dll_name[0]) > MAX_PATH - (size_t)(filename + 1 - path)) {
		return TRUE;
	}
	memcpy(filename + 1, core_dll_name, sizeof(core_dll_name));

	core_module = LoadLibraryW(path);
	if (!core_module) {
		return TRUE;
	}

	core_version = (core_version_fn)GetProcAddress(core_module, "replay_core_version");
	core_ui_start = (core_ui_start_fn)GetProcAddress(core_module, "replay_core_ui_start");
	core_ui_stop = (core_ui_stop_fn)GetProcAddress(core_module, "replay_core_ui_stop");
	core_ui_update_media_state = (core_ui_media_state_fn)GetProcAddress(core_module, "replay_core_ui_update_media_state");
	core_ui_update_dock_state = (core_ui_dock_state_fn)GetProcAddress(core_module, "replay_core_ui_update_dock_state");
	core_ui_take_action = (core_ui_take_action_fn)GetProcAddress(core_module, "replay_core_ui_take_action");
	core_mux_args = (core_mux_args_fn)GetProcAddress(core_module, "replay_core_build_mux_args");
	core_plan_packets = (core_plan_packets_fn)GetProcAddress(core_module, "replay_core_plan_packets");
	core_free_args = (core_free_fn)GetProcAddress(core_module, "replay_core_free_args");

	core_timeline_create = (core_timeline_create_fn)GetProcAddress(core_module, "replay_core_timeline_create");
	core_timeline_destroy = (core_timeline_destroy_fn)GetProcAddress(core_module, "replay_core_timeline_destroy");
	core_timeline_state =
		(core_timeline_state_fn)GetProcAddress(core_module, "replay_core_timeline_snapshot");
	core_timeline_selections =
		(core_timeline_selections_fn)GetProcAddress(core_module, "replay_core_timeline_selections");
	core_timeline_set_range =
		(core_timeline_set_range_fn)GetProcAddress(core_module, "replay_core_timeline_set_range");
	core_timeline_set_playhead =
		(core_timeline_set_time_fn)GetProcAddress(core_module, "replay_core_timeline_set_playhead");
	core_timeline_set_max_duration =
		(core_timeline_set_time_fn)GetProcAddress(core_module, "replay_core_timeline_set_max_duration");
	core_timeline_reset_zoom =
		(core_timeline_effects_fn)GetProcAddress(core_module, "replay_core_timeline_reset_zoom");
	core_timeline_set_selections =
		(core_timeline_set_selections_fn)GetProcAddress(core_module, "replay_core_timeline_set_selections");
	core_timeline_remove_selection =
		(core_timeline_set_index_fn)GetProcAddress(core_module, "replay_core_timeline_remove_selection");
	core_timeline_clear_selections =
		(core_timeline_effects_fn)GetProcAddress(core_module, "replay_core_timeline_clear_selections");
	core_timeline_set_highlighted =
		(core_timeline_set_index_fn)GetProcAddress(core_module, "replay_core_timeline_set_highlighted");
	core_timeline_move_selection_endpoint = (core_timeline_set_time_fn)GetProcAddress(
		core_module, "replay_core_timeline_move_selection_endpoint");
	core_timeline_mouse_press =
		(core_timeline_event_fn)GetProcAddress(core_module, "replay_core_timeline_mouse_press");
	core_timeline_mouse_move =
		(core_timeline_event_fn)GetProcAddress(core_module, "replay_core_timeline_mouse_move");
	core_timeline_mouse_release =
		(core_timeline_event_fn)GetProcAddress(core_module, "replay_core_timeline_mouse_release");
	core_timeline_mouse_double_click =
		(core_timeline_event_fn)GetProcAddress(core_module, "replay_core_timeline_mouse_double_click");
	core_timeline_wheel = (core_timeline_wheel_fn)GetProcAddress(core_module, "replay_core_timeline_wheel");
	core_timeline_leave = (core_timeline_effects_fn)GetProcAddress(core_module, "replay_core_timeline_leave");

	core_dock_create = (core_dock_create_fn)GetProcAddress(core_module, "replay_core_dock_create");
	core_dock_destroy = (core_dock_destroy_fn)GetProcAddress(core_module, "replay_core_dock_destroy");
	core_dock_state = (core_dock_state_fn)GetProcAddress(core_module, "replay_core_dock_snapshot");
	core_dock_set_max_time = (core_dock_time_fn)GetProcAddress(core_module, "replay_core_dock_set_max_time");
	core_dock_sync_buffer = (core_dock_sync_fn)GetProcAddress(core_module, "replay_core_dock_sync_buffer");
	core_dock_seek = (core_dock_time_pair_fn)GetProcAddress(core_module, "replay_core_dock_seek");
	core_dock_scrub = (core_dock_time_pair_fn)GetProcAddress(core_module, "replay_core_dock_scrub");
	core_dock_go_live = (core_dock_now_fn)GetProcAddress(core_module, "replay_core_dock_go_live");
	core_dock_tick_preview = (core_dock_tick_fn)GetProcAddress(core_module, "replay_core_dock_tick_preview");
	core_dock_set_preview_pending =
		(core_dock_pending_fn)GetProcAddress(core_module, "replay_core_dock_set_preview_pending");
	core_dock_toggle_playback = (core_dock_now_fn)GetProcAddress(core_module, "replay_core_dock_toggle_playback");
	core_dock_playback_started =
		(core_dock_started_fn)GetProcAddress(core_module, "replay_core_dock_playback_started");
	core_dock_stop_playback =
		(core_dock_effects_fn)GetProcAddress(core_module, "replay_core_dock_stop_playback");
	core_dock_playback_target =
		(core_dock_target_fn)GetProcAddress(core_module, "replay_core_dock_playback_target");
	core_dock_playback_frame = (core_dock_frame_fn)GetProcAddress(core_module, "replay_core_dock_playback_frame");
	core_dock_playback_advanced =
		(core_dock_time_fn)GetProcAddress(core_module, "replay_core_dock_playback_advanced");
	core_dock_apply_export_status =
		(core_dock_status_fn)GetProcAddress(core_module, "replay_core_dock_apply_export_status");
	core_dock_rows = (core_dock_rows_fn)GetProcAddress(core_module, "replay_core_dock_rows");
	core_dock_export_ranges = (core_dock_ranges_fn)GetProcAddress(core_module, "replay_core_dock_export_ranges");

	if (!core_version || !core_mux_args || !core_plan_packets || !core_free_args || !core_timeline_create ||
	    !core_timeline_destroy || !core_timeline_state || !core_timeline_selections || !core_timeline_set_range ||
	    !core_timeline_set_playhead || !core_timeline_set_max_duration || !core_timeline_reset_zoom ||
	    !core_timeline_set_selections || !core_timeline_remove_selection || !core_timeline_clear_selections ||
	    !core_timeline_set_highlighted || !core_timeline_move_selection_endpoint || !core_timeline_mouse_press ||
	    !core_timeline_mouse_move || !core_timeline_mouse_release || !core_timeline_mouse_double_click ||
	    !core_timeline_wheel || !core_timeline_leave || !core_dock_create || !core_dock_destroy ||
	    !core_dock_state || !core_dock_set_max_time || !core_dock_sync_buffer || !core_dock_seek ||
	    !core_dock_scrub || !core_dock_go_live || !core_dock_tick_preview || !core_dock_set_preview_pending ||
	    !core_dock_toggle_playback || !core_dock_playback_started || !core_dock_stop_playback ||
	    !core_dock_playback_target || !core_dock_playback_frame || !core_dock_playback_advanced ||
	    !core_dock_apply_export_status || !core_dock_rows || !core_dock_export_ranges) {
		FreeLibrary(core_module);
		core_module = NULL;
		core_version = NULL;
		core_mux_args = NULL;
		core_plan_packets = NULL;
		core_free_args = NULL;
		core_timeline_create = NULL;
		core_timeline_destroy = NULL;
		core_timeline_state = NULL;
		core_timeline_selections = NULL;
		core_timeline_set_range = NULL;
		core_timeline_set_playhead = NULL;
		core_timeline_set_max_duration = NULL;
		core_timeline_reset_zoom = NULL;
		core_timeline_set_selections = NULL;
		core_timeline_remove_selection = NULL;
		core_timeline_clear_selections = NULL;
		core_timeline_set_highlighted = NULL;
		core_timeline_move_selection_endpoint = NULL;
		core_timeline_mouse_press = NULL;
		core_timeline_mouse_move = NULL;
		core_timeline_mouse_release = NULL;
		core_timeline_mouse_double_click = NULL;
		core_timeline_wheel = NULL;
		core_timeline_leave = NULL;
		core_dock_create = NULL;
		core_dock_destroy = NULL;
		core_dock_state = NULL;
		core_dock_set_max_time = NULL;
		core_dock_sync_buffer = NULL;
		core_dock_seek = NULL;
		core_dock_scrub = NULL;
		core_dock_go_live = NULL;
		core_dock_tick_preview = NULL;
		core_dock_set_preview_pending = NULL;
		core_dock_toggle_playback = NULL;
		core_dock_playback_started = NULL;
		core_dock_stop_playback = NULL;
		core_dock_playback_target = NULL;
		core_dock_playback_frame = NULL;
		core_dock_playback_advanced = NULL;
		core_dock_apply_export_status = NULL;
		core_dock_rows = NULL;
		core_dock_export_ranges = NULL;
	}

	return TRUE;
}

bool replay_core_available(void)
{
	InitOnceExecuteOnce(&core_once, load_core, NULL, NULL);
	return core_mux_args != NULL;
}

const char *replay_core_version(void)
{
	if (!replay_core_available() || !core_version) {
		return "";
	}
	return core_version();
}

bool replay_core_ui_start(void)
{
	return replay_core_available() && core_ui_start && core_ui_start() != 0;
}

void replay_core_ui_stop(void)
{
	if (replay_core_available() && core_ui_stop) {
		core_ui_stop();
	}
}

void replay_core_ui_update_media_state(bool video_active, bool audio_active)
{
	if (replay_core_available() && core_ui_update_media_state) {
		core_ui_update_media_state(video_active ? 1 : 0, audio_active ? 1 : 0);
	}
}

void replay_core_ui_update_dock_state(int32_t buffer_active, int64_t buffer_start, int64_t buffer_end,
				      int64_t max_duration, int64_t playhead, int32_t playing,
				      int32_t export_state, int32_t export_error, int32_t selection_count)
{
	if (replay_core_available() && core_ui_update_dock_state) {
		core_ui_update_dock_state(buffer_active, buffer_start, buffer_end, max_duration, playhead,
					  playing, export_state, export_error, selection_count);
	}
}

int32_t replay_core_ui_take_action(void)
{
	if (replay_core_available() && core_ui_take_action)
		return core_ui_take_action();
	return 0;
}

const char *replay_core_build_mux_args(const struct replay_core_mux_request *request, size_t *len)
{
	if (len) {
		*len = 0;
	}
	if (!request || !len || !replay_core_available()) {
		return NULL;
	}
	return core_mux_args(request, len);
}

void replay_core_free_args(const char *args)
{
	if (args && replay_core_available() && core_free_args) {
		core_free_args(args);
	}
}

struct replay_core_prepared_packet *replay_core_plan_packets(const struct replay_core_packet_meta *packets,
							    size_t count, int64_t base_offset_usec, size_t *out_count)
{
	if (out_count) {
		*out_count = 0;
	}
	if (!packets || !count || !out_count || !replay_core_available()) {
		return NULL;
	}
	return core_plan_packets(packets, count, base_offset_usec, out_count);
}

void replay_core_free_prepared(const struct replay_core_prepared_packet *prepared)
{
	replay_core_free_args((const char *)prepared);
}

/* --------------------------------------------------------------- timeline */

static uintptr_t timeline_handle(const void *timeline)
{
	return (uintptr_t)timeline;
}

static void clear_timeline_effects(struct replay_core_timeline_effects *out)
{
	if (!out) {
		return;
	}
	memset(out, 0, sizeof(*out));
	out->cursor = -1;
}

void *replay_core_timeline_create(void)
{
	if (!replay_core_available()) {
		return NULL;
	}
	return (void *)core_timeline_create();
}

void replay_core_timeline_destroy(void *timeline)
{
	if (timeline && replay_core_available()) {
		core_timeline_destroy(timeline_handle(timeline));
	}
}

void replay_core_timeline_snapshot(const void *timeline, struct replay_core_timeline_state *out)
{
	if (!out) {
		return;
	}
	memset(out, 0, sizeof(*out));
	if (timeline && replay_core_available()) {
		core_timeline_state(timeline_handle(timeline), out);
	}
}

int32_t replay_core_timeline_selections(const void *timeline, struct replay_core_timeline_selection *out,
					int32_t capacity)
{
	if (!timeline || !replay_core_available()) {
		return 0;
	}
	return core_timeline_selections(timeline_handle(timeline), out, capacity);
}

void replay_core_timeline_set_range(void *timeline, int64_t start_usec, int64_t end_usec, int64_t now_ms,
				    struct replay_core_timeline_effects *out)
{
	clear_timeline_effects(out);
	if (timeline && replay_core_available()) {
		core_timeline_set_range(timeline_handle(timeline), start_usec, end_usec, now_ms, out);
	}
}

void replay_core_timeline_set_playhead(void *timeline, int64_t usec, struct replay_core_timeline_effects *out)
{
	clear_timeline_effects(out);
	if (timeline && replay_core_available()) {
		core_timeline_set_playhead(timeline_handle(timeline), usec, out);
	}
}

void replay_core_timeline_set_max_duration(void *timeline, int64_t usec, struct replay_core_timeline_effects *out)
{
	clear_timeline_effects(out);
	if (timeline && replay_core_available()) {
		core_timeline_set_max_duration(timeline_handle(timeline), usec, out);
	}
}

void replay_core_timeline_reset_zoom(void *timeline, struct replay_core_timeline_effects *out)
{
	clear_timeline_effects(out);
	if (timeline && replay_core_available()) {
		core_timeline_reset_zoom(timeline_handle(timeline), out);
	}
}

void replay_core_timeline_set_selections(void *timeline, const struct replay_core_timeline_selection *selections,
					 int32_t count, struct replay_core_timeline_effects *out)
{
	clear_timeline_effects(out);
	if (timeline && replay_core_available()) {
		core_timeline_set_selections(timeline_handle(timeline), selections, count, out);
	}
}

void replay_core_timeline_remove_selection(void *timeline, int32_t index, struct replay_core_timeline_effects *out)
{
	clear_timeline_effects(out);
	if (timeline && replay_core_available()) {
		core_timeline_remove_selection(timeline_handle(timeline), index, out);
	}
}

void replay_core_timeline_clear_selections(void *timeline, struct replay_core_timeline_effects *out)
{
	clear_timeline_effects(out);
	if (timeline && replay_core_available()) {
		core_timeline_clear_selections(timeline_handle(timeline), out);
	}
}

void replay_core_timeline_set_highlighted(void *timeline, int32_t index, struct replay_core_timeline_effects *out)
{
	clear_timeline_effects(out);
	if (timeline && replay_core_available()) {
		core_timeline_set_highlighted(timeline_handle(timeline), index, out);
	}
}

void replay_core_timeline_move_selection_endpoint(void *timeline, int64_t usec,
						  struct replay_core_timeline_effects *out)
{
	clear_timeline_effects(out);
	if (timeline && replay_core_available()) {
		core_timeline_move_selection_endpoint(timeline_handle(timeline), usec, out);
	}
}

void replay_core_timeline_mouse_press(void *timeline, const struct replay_core_timeline_event *event,
				      struct replay_core_timeline_effects *out)
{
	clear_timeline_effects(out);
	if (timeline && event && replay_core_available()) {
		core_timeline_mouse_press(timeline_handle(timeline), event, out);
	}
}

void replay_core_timeline_mouse_move(void *timeline, const struct replay_core_timeline_event *event,
				     struct replay_core_timeline_effects *out)
{
	clear_timeline_effects(out);
	if (timeline && event && replay_core_available()) {
		core_timeline_mouse_move(timeline_handle(timeline), event, out);
	}
}

void replay_core_timeline_mouse_release(void *timeline, const struct replay_core_timeline_event *event,
					struct replay_core_timeline_effects *out)
{
	clear_timeline_effects(out);
	if (timeline && event && replay_core_available()) {
		core_timeline_mouse_release(timeline_handle(timeline), event, out);
	}
}

void replay_core_timeline_mouse_double_click(void *timeline, const struct replay_core_timeline_event *event,
					     struct replay_core_timeline_effects *out)
{
	clear_timeline_effects(out);
	if (timeline && event && replay_core_available()) {
		core_timeline_mouse_double_click(timeline_handle(timeline), event, out);
	}
}

void replay_core_timeline_wheel(void *timeline, int32_t delta, int32_t x, int32_t width,
				struct replay_core_timeline_effects *out)
{
	clear_timeline_effects(out);
	if (timeline && replay_core_available()) {
		core_timeline_wheel(timeline_handle(timeline), delta, x, width, out);
	}
}

void replay_core_timeline_leave(void *timeline, struct replay_core_timeline_effects *out)
{
	clear_timeline_effects(out);
	if (timeline && replay_core_available()) {
		core_timeline_leave(timeline_handle(timeline), out);
	}
}

/* -------------------------------------------------------------------- dock */

static void clear_dock_effects(struct replay_core_dock_effects *out)
{
	if (out) {
		memset(out, 0, sizeof(*out));
	}
}

void *replay_core_dock_create(void *timeline)
{
	if (!timeline || !replay_core_available()) {
		return NULL;
	}

	return (void *)core_dock_create((uintptr_t)timeline);
}

void replay_core_dock_destroy(void *dock)
{
	if (dock && replay_core_available()) {
		core_dock_destroy((uintptr_t)dock);
	}
}

void replay_core_dock_snapshot(const void *dock, struct replay_core_dock_state *out)
{
	if (out) {
		memset(out, 0, sizeof(*out));
	}
	if (dock && out && replay_core_available()) {
		core_dock_state((uintptr_t)dock, out);
	}
}

void replay_core_dock_set_max_time(void *dock, int64_t usec, struct replay_core_dock_effects *out)
{
	clear_dock_effects(out);
	if (dock && replay_core_available()) {
		core_dock_set_max_time((uintptr_t)dock, usec, out);
	}
}

void replay_core_dock_sync_buffer(void *dock, int32_t active, int64_t start_usec, int64_t end_usec,
				  int64_t max_time_usec, struct replay_core_dock_effects *out)
{
	clear_dock_effects(out);
	if (dock && replay_core_available()) {
		core_dock_sync_buffer((uintptr_t)dock, active, start_usec, end_usec, max_time_usec, out);
	}
}

void replay_core_dock_seek(void *dock, int64_t usec, int64_t now_ms, struct replay_core_dock_effects *out)
{
	clear_dock_effects(out);
	if (dock && replay_core_available()) {
		core_dock_seek((uintptr_t)dock, usec, now_ms, out);
	}
}

void replay_core_dock_scrub(void *dock, int64_t usec, int64_t now_ms, struct replay_core_dock_effects *out)
{
	clear_dock_effects(out);
	if (dock && replay_core_available()) {
		core_dock_scrub((uintptr_t)dock, usec, now_ms, out);
	}
}

void replay_core_dock_go_live(void *dock, int64_t now_ms, struct replay_core_dock_effects *out)
{
	clear_dock_effects(out);
	if (dock && replay_core_available()) {
		core_dock_go_live((uintptr_t)dock, now_ms, out);
	}
}

void replay_core_dock_tick_preview(void *dock, int64_t now_ms, int32_t visible,
				   struct replay_core_dock_effects *out)
{
	clear_dock_effects(out);
	if (dock && replay_core_available()) {
		core_dock_tick_preview((uintptr_t)dock, now_ms, visible, out);
	}
}

void replay_core_dock_set_preview_pending(void *dock, int32_t pending)
{
	if (dock && replay_core_available()) {
		core_dock_set_preview_pending((uintptr_t)dock, pending);
	}
}

void replay_core_dock_toggle_playback(void *dock, int64_t now_ms, struct replay_core_dock_effects *out)
{
	clear_dock_effects(out);
	if (dock && replay_core_available()) {
		core_dock_toggle_playback((uintptr_t)dock, now_ms, out);
	}
}

void replay_core_dock_playback_started(void *dock, int32_t accepted, int64_t now_ns,
				       struct replay_core_dock_effects *out)
{
	clear_dock_effects(out);
	if (dock && replay_core_available()) {
		core_dock_playback_started((uintptr_t)dock, accepted, now_ns, out);
	}
}

void replay_core_dock_stop_playback(void *dock, struct replay_core_dock_effects *out)
{
	clear_dock_effects(out);
	if (dock && replay_core_available()) {
		core_dock_stop_playback((uintptr_t)dock, out);
	}
}

int64_t replay_core_dock_playback_target(const void *dock, int64_t now_ns)
{
	if (dock && replay_core_available()) {
		return core_dock_playback_target((uintptr_t)dock, now_ns);
	}

	return 0;
}

void replay_core_dock_playback_frame(void *dock, int64_t now_ms, int32_t status, int64_t dts_usec,
				     int64_t target_usec, int64_t width, int64_t height, int64_t size,
				     struct replay_core_dock_effects *out)
{
	clear_dock_effects(out);
	if (dock && replay_core_available()) {
		core_dock_playback_frame((uintptr_t)dock, now_ms, status, dts_usec, target_usec, width, height,
					 size, out);
	}
}

void replay_core_dock_playback_advanced(void *dock, int64_t dts_usec, struct replay_core_dock_effects *out)
{
	clear_dock_effects(out);
	if (dock && replay_core_available()) {
		core_dock_playback_advanced((uintptr_t)dock, dts_usec, out);
	}
}

void replay_core_dock_apply_export_status(void *dock, int32_t state, int32_t error,
					  struct replay_core_dock_effects *out)
{
	clear_dock_effects(out);
	if (dock && replay_core_available()) {
		core_dock_apply_export_status((uintptr_t)dock, state, error, out);
	}
}

int32_t replay_core_dock_rows(const void *dock, struct replay_core_dock_row *out, int32_t capacity)
{
	if (dock && replay_core_available()) {
		return core_dock_rows((uintptr_t)dock, out, capacity);
	}

	return 0;
}

int32_t replay_core_dock_export_ranges(const void *dock, int32_t all, struct replay_core_dock_range *out,
				       int32_t capacity)
{
	if (dock && replay_core_available()) {
		return core_dock_export_ranges((uintptr_t)dock, all, out, capacity);
	}

	return 0;
}

#else

bool replay_core_available(void)
{
	return false;
}

const char *replay_core_version(void)
{
	return "";
}

bool replay_core_ui_start(void)
{
	return false;
}

void replay_core_ui_stop(void)
{
}

void replay_core_ui_update_media_state(bool video_active, bool audio_active)
{
	(void)video_active;
	(void)audio_active;
}

void replay_core_ui_update_dock_state(int32_t buffer_active, int64_t buffer_start, int64_t buffer_end,
				      int64_t max_duration, int64_t playhead, int32_t playing,
				      int32_t export_state, int32_t export_error, int32_t selection_count)
{
	(void)buffer_active;
	(void)buffer_start;
	(void)buffer_end;
	(void)max_duration;
	(void)playhead;
	(void)playing;
	(void)export_state;
	(void)export_error;
	(void)selection_count;
}

int32_t replay_core_ui_take_action(void)
{
	return 0;
}

const char *replay_core_build_mux_args(const struct replay_core_mux_request *request, size_t *len)
{
	(void)request;
	if (len) {
		*len = 0;
	}
	return NULL;
}

void replay_core_free_args(const char *args)
{
	(void)args;
}

struct replay_core_prepared_packet *replay_core_plan_packets(const struct replay_core_packet_meta *packets,
							    size_t count, int64_t base_offset_usec, size_t *out_count)
{
	(void)packets;
	(void)count;
	(void)base_offset_usec;
	if (out_count) {
		*out_count = 0;
	}
	return NULL;
}

void replay_core_free_prepared(const struct replay_core_prepared_packet *prepared)
{
	(void)prepared;
}

/* --------------------------------------------------------------- timeline */

void *replay_core_timeline_create(void)
{
	return NULL;
}

void replay_core_timeline_destroy(void *timeline)
{
	(void)timeline;
}

void replay_core_timeline_snapshot(const void *timeline, struct replay_core_timeline_state *out)
{
	(void)timeline;
	if (out) {
		memset(out, 0, sizeof(*out));
	}
}

int32_t replay_core_timeline_selections(const void *timeline, struct replay_core_timeline_selection *out,
					int32_t capacity)
{
	(void)timeline;
	(void)out;
	(void)capacity;
	return 0;
}

void replay_core_timeline_set_range(void *timeline, int64_t start_usec, int64_t end_usec, int64_t now_ms,
				    struct replay_core_timeline_effects *out)
{
	(void)timeline;
	(void)start_usec;
	(void)end_usec;
	(void)now_ms;
	(void)out;
}

void replay_core_timeline_set_playhead(void *timeline, int64_t usec, struct replay_core_timeline_effects *out)
{
	(void)timeline;
	(void)usec;
	(void)out;
}

void replay_core_timeline_set_max_duration(void *timeline, int64_t usec, struct replay_core_timeline_effects *out)
{
	(void)timeline;
	(void)usec;
	(void)out;
}

void replay_core_timeline_reset_zoom(void *timeline, struct replay_core_timeline_effects *out)
{
	(void)timeline;
	(void)out;
}

void replay_core_timeline_set_selections(void *timeline, const struct replay_core_timeline_selection *selections,
					 int32_t count, struct replay_core_timeline_effects *out)
{
	(void)timeline;
	(void)selections;
	(void)count;
	(void)out;
}

void replay_core_timeline_remove_selection(void *timeline, int32_t index, struct replay_core_timeline_effects *out)
{
	(void)timeline;
	(void)index;
	(void)out;
}

void replay_core_timeline_clear_selections(void *timeline, struct replay_core_timeline_effects *out)
{
	(void)timeline;
	(void)out;
}

void replay_core_timeline_set_highlighted(void *timeline, int32_t index, struct replay_core_timeline_effects *out)
{
	(void)timeline;
	(void)index;
	(void)out;
}

void replay_core_timeline_move_selection_endpoint(void *timeline, int64_t usec,
						  struct replay_core_timeline_effects *out)
{
	(void)timeline;
	(void)usec;
	(void)out;
}

void replay_core_timeline_mouse_press(void *timeline, const struct replay_core_timeline_event *event,
				      struct replay_core_timeline_effects *out)
{
	(void)timeline;
	(void)event;
	(void)out;
}

void replay_core_timeline_mouse_move(void *timeline, const struct replay_core_timeline_event *event,
				     struct replay_core_timeline_effects *out)
{
	(void)timeline;
	(void)event;
	(void)out;
}

void replay_core_timeline_mouse_release(void *timeline, const struct replay_core_timeline_event *event,
					struct replay_core_timeline_effects *out)
{
	(void)timeline;
	(void)event;
	(void)out;
}

void replay_core_timeline_mouse_double_click(void *timeline, const struct replay_core_timeline_event *event,
					     struct replay_core_timeline_effects *out)
{
	(void)timeline;
	(void)event;
	(void)out;
}

void replay_core_timeline_wheel(void *timeline, int32_t delta, int32_t x, int32_t width,
				struct replay_core_timeline_effects *out)
{
	(void)timeline;
	(void)delta;
	(void)x;
	(void)width;
	(void)out;
}

void replay_core_timeline_leave(void *timeline, struct replay_core_timeline_effects *out)
{
	(void)timeline;
	(void)out;
}

/* -------------------------------------------------------------------- dock */

void *replay_core_dock_create(void *timeline)
{
	(void)timeline;
	return NULL;
}

void replay_core_dock_destroy(void *dock)
{
	(void)dock;
}

void replay_core_dock_snapshot(const void *dock, struct replay_core_dock_state *out)
{
	(void)dock;
	if (out) {
		memset(out, 0, sizeof(*out));
	}
}

void replay_core_dock_set_max_time(void *dock, int64_t usec, struct replay_core_dock_effects *out)
{
	(void)dock;
	(void)usec;
	(void)out;
}

void replay_core_dock_sync_buffer(void *dock, int32_t active, int64_t start_usec, int64_t end_usec,
				  int64_t max_time_usec, struct replay_core_dock_effects *out)
{
	(void)dock;
	(void)active;
	(void)start_usec;
	(void)end_usec;
	(void)max_time_usec;
	(void)out;
}

void replay_core_dock_seek(void *dock, int64_t usec, int64_t now_ms, struct replay_core_dock_effects *out)
{
	(void)dock;
	(void)usec;
	(void)now_ms;
	(void)out;
}

void replay_core_dock_scrub(void *dock, int64_t usec, int64_t now_ms, struct replay_core_dock_effects *out)
{
	(void)dock;
	(void)usec;
	(void)now_ms;
	(void)out;
}

void replay_core_dock_go_live(void *dock, int64_t now_ms, struct replay_core_dock_effects *out)
{
	(void)dock;
	(void)now_ms;
	(void)out;
}

void replay_core_dock_tick_preview(void *dock, int64_t now_ms, int32_t visible,
				   struct replay_core_dock_effects *out)
{
	(void)dock;
	(void)now_ms;
	(void)visible;
	(void)out;
}

void replay_core_dock_set_preview_pending(void *dock, int32_t pending)
{
	(void)dock;
	(void)pending;
}

void replay_core_dock_toggle_playback(void *dock, int64_t now_ms, struct replay_core_dock_effects *out)
{
	(void)dock;
	(void)now_ms;
	(void)out;
}

void replay_core_dock_playback_started(void *dock, int32_t accepted, int64_t now_ns,
				       struct replay_core_dock_effects *out)
{
	(void)dock;
	(void)accepted;
	(void)now_ns;
	(void)out;
}

void replay_core_dock_stop_playback(void *dock, struct replay_core_dock_effects *out)
{
	(void)dock;
	(void)out;
}

int64_t replay_core_dock_playback_target(const void *dock, int64_t now_ns)
{
	(void)dock;
	(void)now_ns;
	return 0;
}

void replay_core_dock_playback_frame(void *dock, int64_t now_ms, int32_t status, int64_t dts_usec,
				     int64_t target_usec, int64_t width, int64_t height, int64_t size,
				     struct replay_core_dock_effects *out)
{
	(void)dock;
	(void)now_ms;
	(void)status;
	(void)dts_usec;
	(void)target_usec;
	(void)width;
	(void)height;
	(void)size;
	(void)out;
}

void replay_core_dock_playback_advanced(void *dock, int64_t dts_usec, struct replay_core_dock_effects *out)
{
	(void)dock;
	(void)dts_usec;
	(void)out;
}

void replay_core_dock_apply_export_status(void *dock, int32_t state, int32_t error,
					  struct replay_core_dock_effects *out)
{
	(void)dock;
	(void)state;
	(void)error;
	(void)out;
}

int32_t replay_core_dock_rows(const void *dock, struct replay_core_dock_row *out, int32_t capacity)
{
	(void)dock;
	(void)out;
	(void)capacity;
	return 0;
}

int32_t replay_core_dock_export_ranges(const void *dock, int32_t all, struct replay_core_dock_range *out,
				       int32_t capacity)
{
	(void)dock;
	(void)all;
	(void)out;
	(void)capacity;
	return 0;
}

#endif
