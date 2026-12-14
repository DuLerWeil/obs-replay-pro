#include "core-bridge.h"

#include <string.h>

/* The core is a Go shared library loaded on demand so a build without it (or a
 * broken installation) still leaves the plugin working through the built-in
 * argument assembly. Only Windows is wired up for now; the other platforms
 * report "unavailable" and take the fallback path. */
#ifdef _WIN32

#include <windows.h>
#include <wchar.h>

static const wchar_t core_dll_name[] = L"obs-replay-core.dll";
/* Only used to resolve the address of the module this code lives in. */
static const char core_marker;

typedef const char *(__cdecl *core_version_fn)(void);
typedef const char *(__cdecl *core_mux_args_fn)(const struct replay_core_mux_request *request, size_t *len);
typedef struct replay_core_prepared_packet *(__cdecl *core_plan_packets_fn)(const struct replay_core_packet_meta *packets,
									    size_t count, int64_t base_offset_usec,
									    size_t *out_count);
typedef void(__cdecl *core_free_fn)(const char *args);

/* The panel entry points are optional: a core built before the panel existed
 * keeps exporting, it just cannot host the window. */
typedef int32_t(__cdecl *core_ui_start_fn)(replay_core_host_call call);
typedef void(__cdecl *core_ui_toggle_fn)(void);
typedef void(__cdecl *core_ui_shutdown_fn)(void);

static INIT_ONCE core_once = INIT_ONCE_STATIC_INIT;
static HMODULE core_module;
static core_version_fn core_version;
static core_mux_args_fn core_mux_args;
static core_plan_packets_fn core_plan_packets;
static core_free_fn core_free_args;
static core_ui_start_fn core_ui_start;
static core_ui_toggle_fn core_ui_toggle;
static core_ui_shutdown_fn core_ui_shutdown;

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
	core_mux_args = (core_mux_args_fn)GetProcAddress(core_module, "replay_core_build_mux_args");
	core_plan_packets = (core_plan_packets_fn)GetProcAddress(core_module, "replay_core_plan_packets");
	core_free_args = (core_free_fn)GetProcAddress(core_module, "replay_core_free_args");

	core_ui_start = (core_ui_start_fn)GetProcAddress(core_module, "replay_core_ui_start");
	core_ui_toggle = (core_ui_toggle_fn)GetProcAddress(core_module, "replay_core_ui_toggle");
	core_ui_shutdown = (core_ui_shutdown_fn)GetProcAddress(core_module, "replay_core_ui_shutdown");

	if (!core_version || !core_mux_args || !core_plan_packets || !core_free_args) {
		FreeLibrary(core_module);
		core_module = NULL;
		core_version = NULL;
		core_mux_args = NULL;
		core_plan_packets = NULL;
		core_free_args = NULL;
		core_ui_start = NULL;
		core_ui_toggle = NULL;
		core_ui_shutdown = NULL;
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

/* ------------------------------------------------------------------ panel */

bool replay_core_ui_available(void)
{
	return replay_core_available() && core_ui_start && core_ui_toggle && core_ui_shutdown;
}

bool replay_core_ui_start(replay_core_host_call call)
{
	if (!replay_core_ui_available() || !call) {
		return false;
	}
	return core_ui_start(call) != 0;
}

void replay_core_ui_toggle(void)
{
	if (replay_core_ui_available()) {
		core_ui_toggle();
	}
}

void replay_core_ui_shutdown(void)
{
	if (replay_core_ui_available()) {
		core_ui_shutdown();
	}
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

bool replay_core_ui_available(void)
{
	return false;
}

bool replay_core_ui_start(replay_core_host_call call)
{
	(void)call;
	return false;
}

void replay_core_ui_toggle(void)
{
}

void replay_core_ui_shutdown(void)
{
}

#endif
