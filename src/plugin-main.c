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
#include "replay-host.h"
#include "replay-output.h"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

bool obs_module_load(void)
{
	obs_register_output(&obs_replay_pro_output);

	replay_host_install();

	obs_log(LOG_INFO, "OBS Replay Pro loaded successfully (version %s)", PLUGIN_VERSION);
	if (replay_core_available()) {
		obs_log(LOG_INFO, "Replay core %s loaded", replay_core_version());
	} else {
		obs_log(LOG_WARNING, "Replay core not found, using the built-in fallback");
	}
	if (!replay_core_ui_available()) {
		obs_log(LOG_WARNING, "Replay panel is not available in this core build");
	}
	return true;
}

void obs_module_unload(void)
{
	replay_host_uninstall();

	obs_log(LOG_INFO, "OBS Replay Pro unloaded");
}
