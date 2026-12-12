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

#include "core-bridge.h"
#include "replay-output.h"

#ifdef OBS_REPLAY_PRO_UI
#include "replay-dock.h"
#endif

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

bool obs_module_load(void)
{
	obs_register_output(&obs_replay_pro_output);

#ifdef OBS_REPLAY_PRO_UI
	replay_dock_register();
#endif

	obs_log(LOG_INFO, "OBS Replay Pro loaded successfully (version %s)", PLUGIN_VERSION);
	if (replay_core_available()) {
		if (replay_core_ui_start()) {
			obs_log(LOG_INFO, "GOUI replay window started inside OBS");
		} else {
			obs_log(LOG_WARNING, "GOUI replay window could not be started");
		}
		obs_log(LOG_INFO, "Replay core %s loaded", replay_core_version());
	} else {
		obs_log(LOG_WARNING, "Replay core not found, using the built-in fallback");
	}
	return true;
}

void obs_module_unload(void)
{
#ifdef OBS_REPLAY_PRO_UI
	replay_dock_unregister();
#endif
	replay_core_ui_stop();

	obs_log(LOG_INFO, "OBS Replay Pro unloaded");
}
