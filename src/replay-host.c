/******************************************************************************
    Copyright (C) 2026 by DuLerWeil

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <http://www.gnu.org/licenses/>.
******************************************************************************/

/* The libobs half of the replay panel. The Go core owns the widgets and every
 * piece of panel state; the buffer, the preview decode, the playback session,
 * the export and the profile reads all live here. The core reaches this file
 * through the single replay_host_call() dispatch entry point declared in
 * replay-host.h, while the native hotkeys and the tools menu entry come in
 * through the install/uninstall pair. */

#include "core-bridge.h"
#include "replay-host.h"
#include "replay-interface.h"

#include <obs-frontend-api.h>
#include <obs-hotkey.h>
#include <obs-module.h>
#include <util/bmem.h>
#include <util/config-file.h>
#include <util/dstr.h>
#include <util/platform.h>
#include <util/threading.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HOST_OUTPUT_ID "obs_replay_pro"
#define HOST_OUTPUT_NAME "OBS Replay Pro"

/* The profile section and key the Qt dock persisted the selections card state
 * in; the panel keeps using the same ones so the flag survives the switch. */
#define HOST_CONFIG_SECTION "obs-replay-pro"
#define HOST_CONFIG_COLLAPSED "selection_collapsed"

#define HOST_DEFAULT_CACHE_SEC 60
#define HOST_MAX_CACHE_SEC (24 * 60 * 60)

/* export_replay_selections rejects anything above this. */
#define HOST_MAX_EXPORT_RANGES 1024

/* Hotkeys registered by the OBS frontend for its own replay buffer. */
static const char host_native_start_hotkey[] = "OBSBasic.StartReplayBuffer";
static const char host_native_stop_hotkey[] = "OBSBasic.StopReplayBuffer";

/* The core calls in from its own GUI thread while the hotkey callbacks arrive
 * on an arbitrary thread and the queued start/stop tasks run on the frontend
 * thread, so the output and the cached profile values share one lock. */
static pthread_mutex_t host_mutex = PTHREAD_MUTEX_INITIALIZER;

static volatile bool host_installed;

static obs_output_t *host_output;
static obs_encoder_t *host_video_encoder;
static obs_encoder_t *host_audio_encoders[MAX_AUDIO_MIXES];

/* Maximum cache time that was last handed to the output, in seconds. The value
 * is owned fully by the native replay buffer settings. */
static int host_max_time_sec = -1;

/* Recording folder last handed to the output, so a folder change is pushed
 * once instead of on every sync. */
static struct dstr host_output_dir;

/* Start and stop are mirrored separately: pressing the native start hotkey
 * starts the plugin buffer and the native stop hotkey stops it, instead of
 * both keys toggling the same state. */
static volatile bool host_start_owns_press;

static obs_hotkey_id host_start_hotkey = OBS_INVALID_HOTKEY_ID;
static obs_hotkey_id host_stop_hotkey = OBS_INVALID_HOTKEY_ID;
static struct dstr host_hotkey_signature;

static int host_clamp_int(int value, int min_value, int max_value)
{
	if (value < min_value)
		return min_value;
	if (value > max_value)
		return max_value;
	return value;
}

/* ------------------------------------------------------------------------- */
/* Profile reads                                                             */

/* The native replay buffer duration configured in the active profile. This
 * plugin uses it verbatim as its own maximum cache time. */
static int host_native_cache_sec(void)
{
	config_t *config = obs_frontend_get_profile_config();
	const char *mode;
	bool advanced;
	int seconds;

	if (!config)
		return HOST_DEFAULT_CACHE_SEC;

	mode = config_get_string(config, "Output", "Mode");
	advanced = mode && strcmp(mode, "Advanced") == 0;

	seconds = (int)config_get_int(config, advanced ? "AdvOut" : "SimpleOutput", "RecRBTime");
	if (seconds <= 0)
		seconds = (int)config_get_int(config, advanced ? "SimpleOutput" : "AdvOut", "RecRBTime");
	if (seconds <= 0)
		seconds = HOST_DEFAULT_CACHE_SEC;

	return host_clamp_int(seconds, 1, HOST_MAX_CACHE_SEC);
}

/* The mixer tracks OBS itself records with, as a bit mask where bit i selects
 * mixer track i. The replay output carries as many audio tracks as the OBS
 * recording settings so an exported file keeps the same track layout. */
static int host_native_tracks_mask(void)
{
	config_t *config = obs_frontend_get_profile_config();
	const char *mode;
	bool advanced;
	int tracks;

	if (!config)
		return 1;

	mode = config_get_string(config, "Output", "Mode");
	advanced = mode && strcmp(mode, "Advanced") == 0;

	if (advanced) {
		/* The plugin always writes MP4, so the FLV-only "FLVTrack" key is
		 * not consulted; the "TrackIndex" fallback mirrors AdvancedOutput. */
		tracks = (int)config_get_int(config, "AdvOut", "RecTracks");
		if (tracks == 0)
			tracks = (int)config_get_int(config, "AdvOut", "TrackIndex");
	} else {
		const char *quality = config_get_string(config, "SimpleOutput", "RecQuality");
		/* Simple mode records the streaming mix as a single track. */
		if (quality && strcmp(quality, "Stream") == 0)
			tracks = 1;
		else
			tracks = (int)config_get_int(config, "SimpleOutput", "RecTracks");
	}

	/* A legacy profile may select no track at all; never export a silent file. */
	if (tracks == 0)
		tracks = 1;

	return tracks;
}

/* The bitrate OBS uses for the given mixer track, in kbps. */
static int host_native_audio_bitrate(int track)
{
	config_t *config = obs_frontend_get_profile_config();
	const char *mode;
	bool advanced;
	char key[32];
	int bitrate;

	if (!config)
		return 160;

	mode = config_get_string(config, "Output", "Mode");
	advanced = mode && strcmp(mode, "Advanced") == 0;

	if (advanced) {
		snprintf(key, sizeof(key), "Track%dBitrate", track + 1);
		bitrate = (int)config_get_int(config, "AdvOut", key);
	} else {
		bitrate = (int)config_get_int(config, "SimpleOutput", "ABitrate");
	}

	return bitrate > 0 ? bitrate : 160;
}

/* The folder the native recording output writes to. Exports land there too, so
 * the plugin never invents a directory of its own. */
static void host_resolve_output_dir(struct dstr *dst)
{
	char *path;
	const char *home;

	path = obs_frontend_get_current_record_output_path();
	dstr_copy(dst, path ? path : "");
	bfree(path);

	if (!dstr_is_empty(dst))
		return;

	/* OBS normally always has a recording folder configured. When it does not,
	 * fall back to the user's profile directory rather than letting the output
	 * write into the filesystem root. */
#ifdef _WIN32
	home = getenv("USERPROFILE");
#else
	home = getenv("HOME");
#endif
	dstr_copy(dst, (home && *home) ? home : ".");
}

/* ------------------------------------------------------------------------- */
/* Output and encoders                                                       */

static bool host_encoder_registered(const char *id)
{
	const char *registered = NULL;
	size_t i;

	for (i = 0; obs_enum_encoder_types(i, &registered); i++) {
		if (registered && strcmp(registered, id) == 0)
			return true;
	}

	return false;
}

/* Maps the simple-output encoder names OBS stores in the profile to the real
 * encoder ids. Hardware encoders are preferred so the buffer costs as little
 * CPU as OBS' own replay buffer. */
static const char *host_pick_encoder(const char *primary, const char *secondary)
{
	if (host_encoder_registered(primary))
		return primary;
	if (secondary && host_encoder_registered(secondary))
		return secondary;
	return "obs_x264";
}

static const char *host_simple_video_encoder_id(const char *name)
{
	if (!name || !*name)
		return "obs_x264";

	if (strcmp(name, "x264") == 0 || strcmp(name, "x264_lowcpu") == 0)
		return "obs_x264";
	if (strcmp(name, "nvenc") == 0)
		return host_pick_encoder("obs_nvenc_h264_tex", "ffmpeg_nvenc");
	if (strcmp(name, "nvenc_hevc") == 0)
		return host_pick_encoder("obs_nvenc_hevc_tex", "ffmpeg_hevc_nvenc");
	if (strcmp(name, "nvenc_av1") == 0)
		return host_pick_encoder("obs_nvenc_av1_tex", "ffmpeg_av1_nvenc");
	if (strcmp(name, "qsv") == 0)
		return host_pick_encoder("obs_qsv11_v2", "obs_qsv11");
	if (strcmp(name, "qsv_av1") == 0)
		return host_pick_encoder("obs_qsv11_av1", NULL);
	if (strcmp(name, "amd") == 0)
		return host_pick_encoder("h264_texture_amf", NULL);
	if (strcmp(name, "amd_hevc") == 0)
		return host_pick_encoder("h265_texture_amf", NULL);
	if (strcmp(name, "amd_av1") == 0)
		return host_pick_encoder("av1_texture_amf", NULL);
	if (strcmp(name, "apple_h264") == 0)
		return host_pick_encoder("com.apple.videotoolbox.videoencoder.ave.avc", NULL);
	if (strcmp(name, "apple_hevc") == 0)
		return host_pick_encoder("com.apple.videotoolbox.videoencoder.ave.hevc", NULL);

	return "obs_x264";
}

static obs_data_t *host_load_profile_encoder_settings(const char *file_name)
{
	char *profile_path = obs_frontend_get_current_profile_path();
	struct dstr path;
	char *json;
	obs_data_t *settings;

	if (!profile_path)
		return NULL;

	dstr_init(&path);
	dstr_copy(&path, profile_path);
	dstr_cat_ch(&path, '/');
	dstr_cat(&path, file_name);
	bfree(profile_path);

	json = os_quick_read_utf8_file(path.array);
	dstr_free(&path);
	if (!json)
		return NULL;

	settings = obs_data_create_from_json(json);
	bfree(json);
	return settings;
}

/* Builds the video encoder OBS itself would use for recording, so the buffer
 * gets the same hardware acceleration instead of a private software x264
 * instance. Returns NULL when the profile cannot describe an encoder. */
static obs_encoder_t *host_create_profile_video_encoder(void)
{
	config_t *config = obs_frontend_get_profile_config();
	const char *mode;
	const char *settings_file = NULL;
	bool advanced;
	struct dstr encoder_id;
	obs_data_t *settings;
	obs_encoder_t *encoder;

	if (!config)
		return NULL;

	mode = config_get_string(config, "Output", "Mode");
	advanced = mode && strcmp(mode, "Advanced") == 0;

	dstr_init(&encoder_id);

	if (advanced) {
		const char *rec = config_get_string(config, "AdvOut", "RecEncoder");

		if (rec && *rec && strcmp(rec, "none") != 0) {
			dstr_copy(&encoder_id, rec);
			settings_file = "recordEncoder.json";
		} else {
			const char *stream = config_get_string(config, "AdvOut", "Encoder");

			if (!stream || !*stream) {
				dstr_free(&encoder_id);
				return NULL;
			}

			dstr_copy(&encoder_id, stream);
			settings_file = "streamEncoder.json";
		}
	} else {
		const char *quality = config_get_string(config, "SimpleOutput", "RecQuality");
		bool use_stream = quality && strcmp(quality, "Stream") == 0;
		const char *name =
			config_get_string(config, "SimpleOutput", use_stream ? "StreamEncoder" : "RecEncoder");

		dstr_copy(&encoder_id, host_simple_video_encoder_id(name));
	}

	if (!host_encoder_registered(encoder_id.array)) {
		dstr_free(&encoder_id);
		return NULL;
	}

	settings = settings_file ? host_load_profile_encoder_settings(settings_file) : NULL;
	if (!settings) {
		obs_data_t *defaults;

		settings = obs_data_create();
		defaults = obs_encoder_defaults(encoder_id.array);
		if (defaults) {
			obs_data_apply(settings, defaults);
			obs_data_release(defaults);
		}

		if (!advanced) {
			int bitrate = (int)config_get_int(config, "SimpleOutput", "VBitrate");

			obs_data_set_string(settings, "rate_control", "CBR");
			obs_data_set_int(settings, "bitrate", bitrate > 0 ? bitrate : 8000);
		}
	}

	encoder = obs_video_encoder_create(encoder_id.array, "obs-replay-pro-video", settings, NULL);
	obs_data_release(settings);

	if (encoder)
		blog(LOG_INFO, "[obs-replay-pro] created video encoder '%s' from the OBS profile", encoder_id.array);

	dstr_free(&encoder_id);
	return encoder;
}

/* Creates the replay output the first time it is needed. Holds the host lock. */
static bool host_ensure_output_locked(void)
{
	obs_data_t *settings;

	if (host_output)
		return true;

	if (host_max_time_sec <= 0)
		host_max_time_sec = host_native_cache_sec();

	host_resolve_output_dir(&host_output_dir);

	settings = obs_data_create();
	obs_data_set_string(settings, "directory", host_output_dir.array);
	obs_data_set_string(settings, "format", "%CCYY-%MM-%DD %hh-%mm-%ss");
	obs_data_set_string(settings, "extension", "mp4");
	obs_data_set_int(settings, "max_time_sec", host_max_time_sec);
	host_output = obs_output_create(HOST_OUTPUT_ID, HOST_OUTPUT_NAME, settings, NULL);
	obs_data_release(settings);

	if (!host_output) {
		blog(LOG_WARNING, "[obs-replay-pro] failed to create the replay output");
		return false;
	}

	return true;
}

/* Builds the encoders used by the replay output. The encoders are owned
 * exclusively by this plugin: borrowing the encoders of OBS' own outputs kept
 * them active, and OBS then failed to apply its own video/audio settings
 * ("Cannot apply a new video_t object while the encoder is active"), leaving
 * OBS' output pipeline wedged until a restart. The encoder configured in the
 * OBS profile is created instead, so the recorded format matches what OBS
 * itself would produce. The preview decoder reads the codec from the bound
 * encoder, so it always matches the encoded packets. */
static void host_bind_encoders_locked(void)
{
	int tracks;
	int audio_slots = 0;
	int i;

	if (!host_output || obs_output_active(host_output))
		return;

	if (!host_video_encoder) {
		obs_encoder_t *video = host_create_profile_video_encoder();

		if (!video) {
			obs_data_t *video_settings;

			blog(LOG_WARNING, "[obs-replay-pro] no usable OBS encoder found, falling back to x264");
			video_settings = obs_data_create();
			obs_data_set_string(video_settings, "rate_control", "CBR");
			obs_data_set_int(video_settings, "bitrate", 8000);
			obs_data_set_int(video_settings, "keyint_sec", 2);
			obs_data_set_string(video_settings, "preset", "veryfast");
			video = obs_video_encoder_create("obs_x264", "obs-replay-pro-video", video_settings, NULL);
			obs_data_release(video_settings);
		}

		if (video) {
			obs_encoder_set_video(video, obs_get_video());
			host_video_encoder = video;
		} else {
			blog(LOG_WARNING, "[obs-replay-pro] failed to create the video encoder");
		}
	}

	if (host_video_encoder)
		obs_output_set_video_encoder(host_output, host_video_encoder);

	/* One AAC encoder per track selected in the OBS recording settings, bound
	 * to contiguous output slots: the export muxer walks the slots until it
	 * finds an empty one, so the selection must stay packed. */
	tracks = host_native_tracks_mask();

	for (i = 0; i < MAX_AUDIO_MIXES; i++) {
		if ((tracks & (1 << i)) == 0)
			continue;

		if (!host_audio_encoders[i]) {
			obs_data_t *audio_settings;
			char name[64];

			audio_settings = obs_data_create();
			obs_data_set_int(audio_settings, "bitrate", host_native_audio_bitrate(i));
			snprintf(name, sizeof(name), "obs-replay-pro-audio-%d", i + 1);
			host_audio_encoders[i] =
				obs_audio_encoder_create("ffmpeg_aac", name, audio_settings, i, NULL);
			obs_data_release(audio_settings);

			if (host_audio_encoders[i])
				obs_encoder_set_audio(host_audio_encoders[i], obs_get_audio());
			else
				blog(LOG_WARNING, "[obs-replay-pro] failed to create the AAC encoder for track %d", i + 1);
		}

		if (host_audio_encoders[i])
			obs_output_set_audio_encoder(host_output, host_audio_encoders[i], (size_t)audio_slots++);
	}

	/* Drop encoders left in higher slots by a previous track selection. */
	for (; audio_slots < MAX_AUDIO_MIXES; audio_slots++)
		obs_output_set_audio_encoder(host_output, NULL, (size_t)audio_slots);
}

static bool host_buffer_active_locked(void)
{
	return host_output && obs_output_active(host_output);
}

static void host_player_stop_locked(void)
{
	uint8_t stack[512];
	calldata_t cd;

	if (!host_output)
		return;

	calldata_init_fixed(&cd, stack, sizeof(stack));
	proc_handler_call(obs_output_get_proc_handler(host_output), REPLAY_PROC_PLAYER_STOP, &cd);
	calldata_free(&cd);
}

static void host_push_max_time_locked(void)
{
	uint8_t stack[512];
	calldata_t cd;

	if (!host_output)
		return;

	calldata_init_fixed(&cd, stack, sizeof(stack));
	calldata_set_int(&cd, "max_time_sec", host_max_time_sec);
	proc_handler_call(obs_output_get_proc_handler(host_output), REPLAY_PROC_SET_LIMITS, &cd);
	calldata_free(&cd);
}

/* The maximum cache time is owned by the native replay buffer settings; a
 * changed value is pushed to the running output without a restart. */
static void host_sync_max_time_locked(void)
{
	int seconds = host_native_cache_sec();

	if (seconds == host_max_time_sec)
		return;

	host_max_time_sec = seconds;
	host_push_max_time_locked();
}

/* The recording folder can be changed while the buffer runs; keep the export
 * destination in step with the native recording output. */
static void host_sync_output_path_locked(void)
{
	struct dstr path;
	obs_data_t *settings;

	dstr_init(&path);
	host_resolve_output_dir(&path);

	if (dstr_cmp(&host_output_dir, path.array) == 0) {
		dstr_free(&path);
		return;
	}

	dstr_copy(&host_output_dir, path.array);
	dstr_free(&path);

	if (!host_output)
		return;

	settings = obs_output_get_settings(host_output);
	if (!settings)
		return;

	obs_data_set_string(settings, "directory", host_output_dir.array);
	obs_output_update(host_output, settings);
	obs_data_release(settings);
}

static void host_start_buffer_locked(void)
{
	if (!host_ensure_output_locked())
		return;

	if (host_buffer_active_locked())
		return;

	host_bind_encoders_locked();
	host_sync_max_time_locked();

	if (!obs_output_start(host_output))
		blog(LOG_WARNING, "[obs-replay-pro] failed to start the replay buffer");
}

static void host_stop_buffer_locked(void)
{
	if (!host_buffer_active_locked())
		return;

	host_player_stop_locked();
	obs_output_stop(host_output);
}

static void host_toggle_buffer_locked(void)
{
	if (!host_ensure_output_locked())
		return;

	if (host_buffer_active_locked())
		host_stop_buffer_locked();
	else
		host_start_buffer_locked();
}

/* Releases the output and the encoders. The caller holds the host lock. */
static void host_release_output_locked(void)
{
	int i;

	if (host_output) {
		host_player_stop_locked();
		obs_output_stop(host_output);
		obs_output_release(host_output);
		host_output = NULL;
	}

	if (host_video_encoder) {
		obs_encoder_release(host_video_encoder);
		host_video_encoder = NULL;
	}

	for (i = 0; i < MAX_AUDIO_MIXES; i++) {
		if (host_audio_encoders[i]) {
			obs_encoder_release(host_audio_encoders[i]);
			host_audio_encoders[i] = NULL;
		}
	}
}

/* ------------------------------------------------------------------------- */
/* Proc helpers                                                              */

static void host_export_status_locked(int32_t *state, int32_t *error)
{
	uint8_t stack[512];
	calldata_t cd;

	*state = REPLAY_EXPORT_IDLE;
	*error = REPLAY_EXPORT_ERR_NONE;

	if (!host_output)
		return;

	calldata_init_fixed(&cd, stack, sizeof(stack));
	proc_handler_call(obs_output_get_proc_handler(host_output), REPLAY_PROC_GET_EXPORT_STATUS, &cd);
	*state = (int32_t)calldata_int(&cd, "state");
	*error = (int32_t)calldata_int(&cd, "error");
	calldata_free(&cd);
}

/* Reads the buffered window the timeline is drawn from. */
static void host_buffer_info_locked(int64_t *start_usec, int64_t *end_usec, int64_t *max_time_usec)
{
	uint8_t stack[2048];
	calldata_t cd;

	*start_usec = 0;
	*end_usec = 0;
	*max_time_usec = 0;

	if (!host_buffer_active_locked())
		return;

	calldata_init_fixed(&cd, stack, sizeof(stack));
	proc_handler_call(obs_output_get_proc_handler(host_output), REPLAY_PROC_GET_INFO, &cd);
	*start_usec = (int64_t)calldata_int(&cd, "start_time_usec");
	*end_usec = (int64_t)calldata_int(&cd, "end_time_usec");
	/* The axis length comes from the buffer's configured duration, not from how
	 * much has been buffered so far. */
	*max_time_usec = (int64_t)calldata_int(&cd, "max_time_usec");
	calldata_free(&cd);
}

static void host_call_frame_copy_locked(void *dst, size_t capacity, uint64_t request_id, int *status, int *width,
					int *height, size_t *size)
{
	uint8_t stack[1024];
	calldata_t cd;

	calldata_init_fixed(&cd, stack, sizeof(stack));
	calldata_set_int(&cd, "request_id", (long long)request_id);
	calldata_set_int(&cd, "capacity", (long long)capacity);
	calldata_set_ptr(&cd, "dst", dst);
	proc_handler_call(obs_output_get_proc_handler(host_output), REPLAY_PROC_COPY_FULL_FRAME, &cd);

	*status = (int)calldata_int(&cd, "status");
	*width = (int)calldata_int(&cd, "width");
	*height = (int)calldata_int(&cd, "height");
	*size = (size_t)calldata_int(&cd, "size");

	calldata_free(&cd);
}

static void host_call_next_frame_locked(void *dst, size_t capacity, int64_t target_usec, int *status, int *width,
					int *height, size_t *size, int64_t *dts_usec)
{
	uint8_t stack[1024];
	calldata_t cd;

	calldata_init_fixed(&cd, stack, sizeof(stack));
	calldata_set_int(&cd, "capacity", (long long)capacity);
	calldata_set_ptr(&cd, "dst", dst);
	calldata_set_int(&cd, "target_usec", target_usec);
	proc_handler_call(obs_output_get_proc_handler(host_output), REPLAY_PROC_PLAYER_NEXT_FRAME, &cd);

	*status = (int)calldata_int(&cd, "status");
	*width = (int)calldata_int(&cd, "width");
	*height = (int)calldata_int(&cd, "height");
	*size = (size_t)calldata_int(&cd, "size");
	*dts_usec = (int64_t)calldata_int(&cd, "dts_usec");

	calldata_free(&cd);
}

/* ------------------------------------------------------------------------- */
/* Ops                                                                       */

static void host_op_settings_locked(struct replay_host_settings_out *out)
{
	config_t *config;
	struct dstr dir;
	size_t len;

	memset(out, 0, sizeof(*out));

	/* The panel paints the axis from the cache duration the output runs with. */
	if (host_max_time_sec <= 0)
		host_max_time_sec = host_native_cache_sec();
	out->max_time_usec = (int64_t)host_max_time_sec * 1000000;

	host_export_status_locked(&out->export_state, &out->export_error);

	config = obs_frontend_get_profile_config();
	if (config)
		out->collapsed = config_get_bool(config, HOST_CONFIG_SECTION, HOST_CONFIG_COLLAPSED) ? 1 : 0;

	/* Resolved fresh instead of from the cache: the panel always shows the
	 * folder the next export would land in, whether or not the output exists. */
	dstr_init(&dir);
	host_resolve_output_dir(&dir);

	len = dir.len;
	if (len > sizeof(out->output_dir) - 1)
		len = sizeof(out->output_dir) - 1;
	if (len > 0)
		memcpy(out->output_dir, dir.array, len);
	out->output_dir[len] = '\0';
	dstr_free(&dir);
}

static void host_op_set_collapsed(const struct replay_host_collapsed_in *in)
{
	config_t *config;
	bool collapsed = in->collapsed != 0;

	config = obs_frontend_get_profile_config();
	if (!config)
		return;

	if (config_get_bool(config, HOST_CONFIG_SECTION, HOST_CONFIG_COLLAPSED) == collapsed)
		return;

	config_set_bool(config, HOST_CONFIG_SECTION, HOST_CONFIG_COLLAPSED, collapsed);
	config_save_safe(config, "tmp", NULL);
}

static void host_op_copy_frame(const struct replay_host_frame_in *in, struct replay_host_frame_out *out)
{
	int status = REPLAY_FRAME_FAILED;
	int width = 0;
	int height = 0;
	size_t size = 0;

	memset(out, 0, sizeof(*out));

	pthread_mutex_lock(&host_mutex);
	if (host_output) {
		/* A NULL destination only peeks at the frame header, which is how the
		 * panel learns how much room the pixels need. */
		void *dst = in->dst;
		size_t capacity = in->capacity > 0 ? (size_t)in->capacity : 0;

		host_call_frame_copy_locked(dst, capacity, in->request_id, &status, &width, &height, &size);
	}
	pthread_mutex_unlock(&host_mutex);

	out->status = status;
	out->width = width;
	out->height = height;
	out->size = (int64_t)size;
}

static void host_op_next_frame(const struct replay_host_frame_in *in, struct replay_host_frame_out *out)
{
	int status = REPLAY_PLAYBACK_FAILED;
	int width = 0;
	int height = 0;
	size_t size = 0;
	int64_t dts_usec = 0;

	memset(out, 0, sizeof(*out));

	pthread_mutex_lock(&host_mutex);
	if (host_output) {
		void *dst = in->dst;
		size_t capacity = in->capacity > 0 ? (size_t)in->capacity : 0;

		host_call_next_frame_locked(dst, capacity, in->target_usec, &status, &width, &height, &size,
					    &dts_usec);
	}
	pthread_mutex_unlock(&host_mutex);

	out->status = status;
	out->width = width;
	out->height = height;
	out->size = (int64_t)size;
	out->dts_usec = dts_usec;
}

static void host_op_request_frame(const struct replay_host_frame_request *in, struct replay_host_accepted_out *out)
{
	uint8_t stack[1024];
	calldata_t cd;
	int accepted = 0;

	out->accepted = 0;
	out->reserved = 0;

	pthread_mutex_lock(&host_mutex);
	if (host_buffer_active_locked()) {
		calldata_init_fixed(&cd, stack, sizeof(stack));
		calldata_set_int(&cd, "time_usec", in->usec);
		calldata_set_int(&cd, "request_id", (long long)in->request_id);
		proc_handler_call(obs_output_get_proc_handler(host_output), REPLAY_PROC_REQUEST_FULL_FRAME, &cd);
		accepted = (int)calldata_int(&cd, "accepted");
		calldata_free(&cd);
	}
	pthread_mutex_unlock(&host_mutex);

	out->accepted = accepted;
}

static void host_op_player_start(const struct replay_host_max_time_in *in, struct replay_host_accepted_out *out)
{
	uint8_t stack[512];
	calldata_t cd;
	int accepted = 0;

	out->accepted = 0;
	out->reserved = 0;

	pthread_mutex_lock(&host_mutex);
	if (host_output) {
		calldata_init_fixed(&cd, stack, sizeof(stack));
		calldata_set_int(&cd, "time_usec", in->usec);
		proc_handler_call(obs_output_get_proc_handler(host_output), REPLAY_PROC_PLAYER_START, &cd);
		accepted = (int)calldata_int(&cd, "accepted");
		calldata_free(&cd);
	}
	pthread_mutex_unlock(&host_mutex);

	out->accepted = accepted;
}

static void host_op_export(const struct replay_host_export_in *in, struct replay_host_export_out *out)
{
	uint8_t stack[1024];
	calldata_t cd;
	int64_t whole_window[2];
	int64_t unused_max_time = 0;
	const int64_t *ranges = in->ranges;
	int32_t count = in->count;
	int mode = REPLAY_EXPORT_MODE_SEPARATE;
	int result;

	out->state = REPLAY_EXPORT_IDLE;
	out->error = REPLAY_EXPORT_ERR_NONE;

	pthread_mutex_lock(&host_mutex);

	/* Only a running buffer has frames to export. */
	if (!host_output || !obs_output_active(host_output)) {
		pthread_mutex_unlock(&host_mutex);
		out->state = REPLAY_EXPORT_FAILED;
		out->error = REPLAY_EXPORT_ERR_INACTIVE;
		return;
	}

	if (in->mode == REPLAY_HOST_EXPORT_ALL) {
		/* The whole buffered window is just a single-range export, exactly like
		 * the dock's export-all: the ranges the panel sent are ignored. */
		host_buffer_info_locked(&whole_window[0], &whole_window[1], &unused_max_time);
		ranges = whole_window;
		count = 1;

		if (whole_window[0] >= whole_window[1]) {
			pthread_mutex_unlock(&host_mutex);
			out->state = REPLAY_EXPORT_FAILED;
			out->error = REPLAY_EXPORT_ERR_INVALID;
			return;
		}
	} else if (in->mode == REPLAY_HOST_EXPORT_MERGE) {
		mode = REPLAY_EXPORT_MODE_MERGE;
	}

	if (!ranges || count <= 0 || count > HOST_MAX_EXPORT_RANGES) {
		pthread_mutex_unlock(&host_mutex);
		out->state = REPLAY_EXPORT_FAILED;
		out->error = REPLAY_EXPORT_ERR_INVALID;
		return;
	}

	calldata_init_fixed(&cd, stack, sizeof(stack));
	calldata_set_int(&cd, "count", (long long)count);
	calldata_set_ptr(&cd, "ranges", (void *)ranges);
	calldata_set_int(&cd, "mode", mode);
	proc_handler_call(obs_output_get_proc_handler(host_output), REPLAY_PROC_EXPORT_SELECTIONS, &cd);
	result = (int)calldata_int(&cd, "result");
	calldata_free(&cd);

	pthread_mutex_unlock(&host_mutex);

	if (result != REPLAY_EXPORT_ERR_NONE) {
		out->state = REPLAY_EXPORT_FAILED;
		out->error = result;
		return;
	}

	out->state = REPLAY_EXPORT_RUNNING;
	out->error = REPLAY_EXPORT_ERR_NONE;
}

static void host_op_keyframe(const struct replay_host_keyframe_in *in, struct replay_host_keyframe_out *out)
{
	uint8_t stack[512];
	calldata_t cd;
	const char *proc;
	long long ordinal = REPLAY_INVALID_ORDINAL;
	int64_t dts_usec = 0;

	if (in->direction < 0)
		proc = REPLAY_PROC_FIND_PREV_KEYFRAME;
	else if (in->direction > 0)
		proc = REPLAY_PROC_FIND_NEXT_KEYFRAME;
	else
		proc = REPLAY_PROC_FIND_KEYFRAME;

	pthread_mutex_lock(&host_mutex);
	if (host_output) {
		calldata_init_fixed(&cd, stack, sizeof(stack));
		calldata_set_int(&cd, "time_usec", in->usec);
		proc_handler_call(obs_output_get_proc_handler(host_output), proc, &cd);
		ordinal = calldata_int(&cd, "ordinal");
		dts_usec = (int64_t)calldata_int(&cd, "dts_usec");
		calldata_free(&cd);
	}
	pthread_mutex_unlock(&host_mutex);

	out->dts_usec = dts_usec;
	out->ordinal = ordinal < 0 ? REPLAY_INVALID_ORDINAL : (int32_t)ordinal;
	out->reserved = 0;
}

/* ------------------------------------------------------------------------- */
/* Hotkeys                                                                   */

struct host_native_hotkey_ids {
	obs_hotkey_id start;
	obs_hotkey_id stop;
};

static bool host_find_native_hotkey(void *data, obs_hotkey_id id, obs_hotkey_t *key)
{
	struct host_native_hotkey_ids *ids = data;
	const char *name = obs_hotkey_get_name(key);

	if (!name)
		return true;

	if (ids->start == OBS_INVALID_HOTKEY_ID && strcmp(name, host_native_start_hotkey) == 0)
		ids->start = id;
	else if (ids->stop == OBS_INVALID_HOTKEY_ID && strcmp(name, host_native_stop_hotkey) == 0)
		ids->stop = id;

	return ids->start == OBS_INVALID_HOTKEY_ID || ids->stop == OBS_INVALID_HOTKEY_ID;
}

static void host_append_hotkey_bindings(obs_data_array_t *dest, obs_hotkey_id id)
{
	obs_data_array_t *bindings;
	size_t count;
	size_t i;

	if (id == OBS_INVALID_HOTKEY_ID)
		return;

	bindings = obs_hotkey_save(id);
	if (!bindings)
		return;

	count = obs_data_array_count(bindings);
	for (i = 0; i < count; i++) {
		obs_data_t *item = obs_data_array_item(bindings, i);

		if (!item)
			continue;

		obs_data_array_push_back(dest, item);
		obs_data_release(item);
	}

	obs_data_array_release(bindings);
}

/* The buffer is always touched on the UI thread, regardless of the thread the
 * hotkey callback is delivered on. */
static void host_start_buffer_task(void *param)
{
	UNUSED_PARAMETER(param);

	pthread_mutex_lock(&host_mutex);
	if (host_installed)
		host_start_buffer_locked();
	pthread_mutex_unlock(&host_mutex);
}

static void host_stop_buffer_task(void *param)
{
	UNUSED_PARAMETER(param);

	pthread_mutex_lock(&host_mutex);
	if (host_installed)
		host_stop_buffer_locked();
	pthread_mutex_unlock(&host_mutex);
}

static bool host_buffer_is_active(void)
{
	bool active;

	pthread_mutex_lock(&host_mutex);
	active = host_buffer_active_locked();
	pthread_mutex_unlock(&host_mutex);

	return active;
}

static void host_start_hotkey_cb(void *data, obs_hotkey_id id, obs_hotkey_t *key, bool pressed)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(key);

	/* Releasing the key ends this press, exactly like OBS's hotkey pair. */
	if (!pressed) {
		host_start_owns_press = false;
		return;
	}

	if (host_start_owns_press)
		return;

	/* The same key may be bound to both actions; when the buffer is already
	 * running the stop side owns this press instead. */
	if (host_buffer_is_active())
		return;

	host_start_owns_press = true;
	obs_queue_task(OBS_TASK_UI, host_start_buffer_task, NULL, false);
}

static void host_stop_hotkey_cb(void *data, obs_hotkey_id id, obs_hotkey_t *key, bool pressed)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(key);

	if (!pressed || host_start_owns_press)
		return;

	if (!host_buffer_is_active())
		return;

	obs_queue_task(OBS_TASK_UI, host_stop_buffer_task, NULL, false);
}

/* Mirrors the bindings of the native replay buffer hotkeys onto our own start
 * and stop hotkeys, so pressing the key the user already configured for OBS
 * drives this buffer too. Called on install and on every panel sync to pick up
 * rebinding in the settings. */
static void host_sync_hotkey_bindings(void)
{
	struct host_native_hotkey_ids ids;
	obs_data_array_t *start_bindings;
	obs_data_array_t *stop_bindings;
	obs_data_t *signature_data;
	struct dstr signature;
	const char *json;

	if (host_start_hotkey == OBS_INVALID_HOTKEY_ID && host_stop_hotkey == OBS_INVALID_HOTKEY_ID)
		return;

	ids.start = OBS_INVALID_HOTKEY_ID;
	ids.stop = OBS_INVALID_HOTKEY_ID;
	obs_enum_hotkeys(host_find_native_hotkey, &ids);
	if (ids.start == OBS_INVALID_HOTKEY_ID && ids.stop == OBS_INVALID_HOTKEY_ID)
		return;

	start_bindings = obs_data_array_create();
	stop_bindings = obs_data_array_create();
	host_append_hotkey_bindings(start_bindings, ids.start);
	host_append_hotkey_bindings(stop_bindings, ids.stop);

	signature_data = obs_data_create();
	obs_data_set_array(signature_data, "start", start_bindings);
	obs_data_set_array(signature_data, "stop", stop_bindings);

	/* The JSON buffer belongs to the data object, so it is copied out before
	 * the object is released. */
	dstr_init(&signature);
	json = obs_data_get_json(signature_data);
	dstr_copy(&signature, json);
	obs_data_release(signature_data);

	if (dstr_cmp(&host_hotkey_signature, signature.array) != 0) {
		dstr_copy(&host_hotkey_signature, signature.array);
		obs_hotkey_load(host_start_hotkey, start_bindings);
		obs_hotkey_load(host_stop_hotkey, stop_bindings);
	}

	dstr_free(&signature);
	obs_data_array_release(start_bindings);
	obs_data_array_release(stop_bindings);
}

/* ------------------------------------------------------------------------- */
/* Tools menu                                                                */

static void host_menu_cb(void *private_data)
{
	bool installed;

	UNUSED_PARAMETER(private_data);

	/* The frontend cannot remove a tools entry, so the callback goes quiet once
	 * the plugin has been uninstalled. */
	pthread_mutex_lock(&host_mutex);
	installed = host_installed;
	pthread_mutex_unlock(&host_mutex);

	if (installed)
		replay_core_ui_toggle();
}

/* ------------------------------------------------------------------------- */
/* Dispatch                                                                  */

int32_t replay_host_call(int32_t op, const void *in, void *out)
{
	struct replay_host_export_out *export_reply;

	if (op == REPLAY_HOST_OP_TEXT) {
		const struct replay_host_text_in *request = in;
		struct replay_host_text_out *reply = out;
		const char *text;

		if (!request || !reply || !request->key)
			return REPLAY_HOST_UNAVAILABLE;

		text = obs_module_text(request->key);
		reply->text = (text && *text) ? text : request->key;
		return 0;
	}

	/* The panel asks for a teardown while it is still installed. */
	if (op == REPLAY_HOST_OP_SHUTDOWN) {
		pthread_mutex_lock(&host_mutex);
		host_release_output_locked();
		host_max_time_sec = -1;
		dstr_free(&host_output_dir);
		pthread_mutex_unlock(&host_mutex);
		return 0;
	}

	if (!host_installed)
		return REPLAY_HOST_UNAVAILABLE;

	switch (op) {
	case REPLAY_HOST_OP_SETTINGS: {
		struct replay_host_settings_out *reply = out;

		if (!reply)
			return REPLAY_HOST_UNAVAILABLE;

		pthread_mutex_lock(&host_mutex);
		host_op_settings_locked(reply);
		pthread_mutex_unlock(&host_mutex);
		return 0;
	}
	case REPLAY_HOST_OP_SET_COLLAPSED: {
		if (!in)
			return REPLAY_HOST_UNAVAILABLE;

		host_op_set_collapsed(in);
		return 0;
	}
	case REPLAY_HOST_OP_TOGGLE_BUFFER:
		pthread_mutex_lock(&host_mutex);
		host_toggle_buffer_locked();
		pthread_mutex_unlock(&host_mutex);
		return 0;
	case REPLAY_HOST_OP_BUFFER: {
		struct replay_host_buffer_out *reply = out;

		if (!reply)
			return REPLAY_HOST_UNAVAILABLE;

		pthread_mutex_lock(&host_mutex);
		reply->active = host_buffer_active_locked() ? 1 : 0;
		reply->reserved = 0;
		host_buffer_info_locked(&reply->start_usec, &reply->end_usec, &reply->max_time_usec);
		pthread_mutex_unlock(&host_mutex);
		return 0;
	}
	case REPLAY_HOST_OP_SET_MAX_TIME: {
		const struct replay_host_max_time_in *request = in;
		int64_t usec;
		int seconds;

		if (!request)
			return REPLAY_HOST_UNAVAILABLE;

		usec = request->usec > 0 ? request->usec : 0;
		seconds = host_clamp_int((int)((usec + 500000) / 1000000), 1, HOST_MAX_CACHE_SEC);

		pthread_mutex_lock(&host_mutex);
		host_max_time_sec = seconds;
		host_push_max_time_locked();
		pthread_mutex_unlock(&host_mutex);
		return 0;
	}
	case REPLAY_HOST_OP_SYNC:
		pthread_mutex_lock(&host_mutex);
		host_sync_max_time_locked();
		host_sync_output_path_locked();
		pthread_mutex_unlock(&host_mutex);

		/* The hotkey bindings are touched without the host lock held, so a
		 * hotkey callback delivered while they load cannot deadlock. */
		host_sync_hotkey_bindings();
		return 0;
	case REPLAY_HOST_OP_REQUEST_FRAME: {
		struct replay_host_accepted_out *reply = out;

		if (!in || !reply)
			return REPLAY_HOST_UNAVAILABLE;

		host_op_request_frame(in, reply);
		return 0;
	}
	case REPLAY_HOST_OP_COPY_FRAME: {
		struct replay_host_frame_out *reply = out;

		if (!in || !reply)
			return REPLAY_HOST_UNAVAILABLE;

		host_op_copy_frame(in, reply);
		return 0;
	}
	case REPLAY_HOST_OP_NEXT_FRAME: {
		struct replay_host_frame_out *reply = out;

		if (!in || !reply)
			return REPLAY_HOST_UNAVAILABLE;

		host_op_next_frame(in, reply);
		return 0;
	}
	case REPLAY_HOST_OP_PLAYER_START: {
		struct replay_host_accepted_out *reply = out;

		if (!in || !reply)
			return REPLAY_HOST_UNAVAILABLE;

		host_op_player_start(in, reply);
		return 0;
	}
	case REPLAY_HOST_OP_PLAYER_STOP:
		pthread_mutex_lock(&host_mutex);
		host_player_stop_locked();
		pthread_mutex_unlock(&host_mutex);
		return 0;
	case REPLAY_HOST_OP_EXPORT: {
		struct replay_host_export_out *reply = out;

		if (!in || !reply)
			return REPLAY_HOST_UNAVAILABLE;

		host_op_export(in, reply);
		return 0;
	}
	case REPLAY_HOST_OP_EXPORT_STATUS:
		export_reply = out;
		if (!export_reply)
			return REPLAY_HOST_UNAVAILABLE;

		pthread_mutex_lock(&host_mutex);
		host_export_status_locked(&export_reply->state, &export_reply->error);
		pthread_mutex_unlock(&host_mutex);
		return 0;
	case REPLAY_HOST_OP_KEYFRAME: {
		struct replay_host_keyframe_out *reply = out;

		if (!in || !reply)
			return REPLAY_HOST_UNAVAILABLE;

		host_op_keyframe(in, reply);
		return 0;
	}
	default:
		return REPLAY_HOST_UNAVAILABLE;
	}
}

/* ------------------------------------------------------------------------- */
/* Install / uninstall                                                       */

void replay_host_install(void)
{
	const char *label;

	pthread_mutex_lock(&host_mutex);

	if (host_installed) {
		pthread_mutex_unlock(&host_mutex);
		return;
	}

	host_installed = true;
	host_start_owns_press = false;
	dstr_init(&host_output_dir);
	dstr_init(&host_hotkey_signature);

	host_start_hotkey = obs_hotkey_register_frontend("obs-replay-pro.StartBuffer",
							 obs_module_text("ReplayPro.HotkeyStart"),
							 host_start_hotkey_cb, NULL);
	host_stop_hotkey = obs_hotkey_register_frontend("obs-replay-pro.StopBuffer",
							obs_module_text("ReplayPro.HotkeyStop"),
							host_stop_hotkey_cb, NULL);

	pthread_mutex_unlock(&host_mutex);

	/* The bindings are mirrored onto the native replay buffer hotkeys once the
	 * ids are published, without the host lock held. */
	host_sync_hotkey_bindings();

	/* The core may call straight back into replay_host_call while it starts, so
	 * it is started without the host lock held. */
	if (!replay_core_ui_start(replay_host_call))
		blog(LOG_WARNING, "[obs-replay-pro] the replay panel could not be started");

	/* The tools entry is a plain C frontend API, so the panel opens without a
	 * Qt dock. */
	label = obs_module_text("ReplayPro.DockTitle");
	if (!label || !*label)
		label = HOST_OUTPUT_NAME;
	obs_frontend_add_tools_menu_item(label, host_menu_cb, NULL);
}

void replay_host_uninstall(void)
{
	pthread_mutex_lock(&host_mutex);

	if (!host_installed) {
		pthread_mutex_unlock(&host_mutex);
		return;
	}

	/* Stop accepting calls from the core before its window goes away. */
	host_installed = false;
	host_start_owns_press = false;
	pthread_mutex_unlock(&host_mutex);

	replay_core_ui_shutdown();

	pthread_mutex_lock(&host_mutex);

	host_release_output_locked();
	host_max_time_sec = -1;
	dstr_free(&host_output_dir);

	if (host_start_hotkey != OBS_INVALID_HOTKEY_ID) {
		obs_hotkey_unregister(host_start_hotkey);
		host_start_hotkey = OBS_INVALID_HOTKEY_ID;
	}
	if (host_stop_hotkey != OBS_INVALID_HOTKEY_ID) {
		obs_hotkey_unregister(host_stop_hotkey);
		host_stop_hotkey = OBS_INVALID_HOTKEY_ID;
	}
	dstr_free(&host_hotkey_signature);

	pthread_mutex_unlock(&host_mutex);
}
