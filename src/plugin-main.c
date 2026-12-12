/*
OBS Replay Pro
Copyright (C) 2026 DuLerWeil

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

#include <obs-module.h>
#include <plugin-support.h>
#include <util/platform.h>

#include "core-bridge.h"
#include "replay-output.h"

#ifdef OBS_REPLAY_PRO_UI
#include "replay-dock.h"
#endif

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

#ifdef OBS_REPLAY_PRO_UI
static bool legacy_dock_registered;
static bool goui_controller_created;
#endif

static volatile bool raw_video_seen;
static volatile bool raw_audio_seen;
static float media_ui_tick_elapsed;
static bool raw_callbacks_registered;

static void raw_video_callback(void *param, struct video_data *frame)
{
	(void)param;
	if (frame && frame->data[0])
		os_atomic_set_bool(&raw_video_seen, true);
}

static void raw_audio_callback(void *param, size_t mix_idx, struct audio_data *data)
{
	(void)param;
	(void)mix_idx;
	if (data && data->frames > 0 && data->data[0])
		os_atomic_set_bool(&raw_audio_seen, true);
}

static void media_ui_tick(void *param, float seconds)
{
	(void)param;
	media_ui_tick_elapsed += seconds;
	if (media_ui_tick_elapsed < 0.25f)
		return;

	media_ui_tick_elapsed = 0.0f;
	replay_core_ui_update_media_state(os_atomic_load_bool(&raw_video_seen),
					  os_atomic_load_bool(&raw_audio_seen));
}

bool obs_module_load(void)
{
	obs_register_output(&obs_replay_pro_output);

	obs_log(LOG_INFO, "OBS Replay Pro loaded successfully (version %s)", PLUGIN_VERSION);
	bool goui_started = false;
	if (replay_core_available()) {
		obs_log(LOG_INFO, "Replay core %s loaded", replay_core_version());
#ifdef OBS_REPLAY_PRO_UI
		/* The in-process GOUI host currently relies on the Qt-backed OBS
		 * controller for output/encoder orchestration. Do not show a GOUI
		 * window with inert controls in builds that omit that controller. */
		goui_started = replay_core_ui_start();
		if (goui_started) {
			replay_dock_create_controller();
			goui_controller_created = true;
			obs_log(LOG_INFO, "GOUI replay window started inside OBS");
		} else {
			obs_log(LOG_WARNING, "GOUI replay window could not be started");
			replay_dock_register();
			legacy_dock_registered = true;
			obs_log(LOG_INFO, "Using the Qt dock as the compatibility fallback");
		}
#else
		obs_log(LOG_INFO, "GOUI host disabled because the Qt OBS controller is not built");
#endif
	} else {
		obs_log(LOG_WARNING, "Replay core not found, using the built-in fallback");
#ifdef OBS_REPLAY_PRO_UI
		replay_dock_register();
		legacy_dock_registered = true;
		obs_log(LOG_INFO, "Using the Qt dock as the compatibility fallback");
#endif
	}

	if (goui_started) {
		/* Raw callbacks are independent of the encoded replay output. They
		 * only observe callback presence; OBS-owned buffers are never retained. */
		os_atomic_set_bool(&raw_video_seen, false);
		os_atomic_set_bool(&raw_audio_seen, false);
		media_ui_tick_elapsed = 0.0f;
		obs_add_raw_video_callback(NULL, raw_video_callback, NULL);
		for (size_t mix = 0; mix < MAX_AUDIO_MIXES; mix++)
			obs_add_raw_audio_callback(mix, NULL, raw_audio_callback, NULL);
		obs_add_tick_callback(media_ui_tick, NULL);
		raw_callbacks_registered = true;
	}
	return true;
}

void obs_module_unload(void)
{
	if (raw_callbacks_registered) {
		obs_remove_tick_callback(media_ui_tick, NULL);
		obs_remove_raw_video_callback(raw_video_callback, NULL);
		for (size_t mix = 0; mix < MAX_AUDIO_MIXES; mix++)
			obs_remove_raw_audio_callback(mix, raw_audio_callback, NULL);
		raw_callbacks_registered = false;
	}

#ifdef OBS_REPLAY_PRO_UI
	if (goui_controller_created) {
		replay_dock_destroy_controller();
		goui_controller_created = false;
	}
	if (legacy_dock_registered) {
		replay_dock_unregister();
		legacy_dock_registered = false;
	}
#endif
	replay_core_ui_stop();

	obs_log(LOG_INFO, "OBS Replay Pro unloaded");
}
