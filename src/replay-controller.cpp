#include "replay-controller.h"

#include "core-bridge.h"
#include "replay-interface.h"
#include "replay-output.h"

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <util/bmem.h>
#include <util/config-file.h>
#include <util/platform.h>

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace {

constexpr const char *kOutputId = "obs_replay_pro";
constexpr const char *kOutputName = "OBS Replay Pro";

struct ReplayController {
	obs_output_t *output = nullptr;
	obs_encoder_t *video = nullptr;
	obs_encoder_t *audio = nullptr;
	void *timeline = nullptr;
	void *dock = nullptr;
	int max_time_sec = 60;
	float tick_elapsed = 0.0f;
};

ReplayController *g_controller = nullptr;

int configuredBufferSeconds()
{
	config_t *config = obs_frontend_get_profile_config();
	if (!config)
		return 60;
	const char *mode = config_get_string(config, "Output", "Mode");
	const bool advanced = mode && std::strcmp(mode, "Advanced") == 0;
	int64_t seconds = config_get_int(config, advanced ? "AdvOut" : "SimpleOutput", "RecRBTime");
	if (seconds <= 0)
		seconds = config_get_int(config, advanced ? "SimpleOutput" : "AdvOut", "RecRBTime");
	return static_cast<int>(std::clamp<int64_t>(seconds > 0 ? seconds : 60, 1, 24 * 60 * 60));
}

bool createOutput(ReplayController *controller)
{
	if (controller->output)
		return true;

	char *directory = obs_frontend_get_current_record_output_path();
	if (!directory || !*directory) {
		bfree(directory);
		blog(LOG_WARNING, "[obs-replay-pro] OBS recording directory is unavailable");
		return false;
	}

	obs_data_t *settings = obs_data_create();
	obs_data_set_string(settings, "directory", directory);
	obs_data_set_string(settings, "format", "%CCYY-%MM-%DD %hh-%mm-%ss");
	obs_data_set_string(settings, "extension", "mp4");
	obs_data_set_int(settings, "max_time_sec", controller->max_time_sec);
	controller->output = obs_output_create(kOutputId, kOutputName, settings, nullptr);
	obs_data_release(settings);
	bfree(directory);
	if (!controller->output) {
		blog(LOG_ERROR, "[obs-replay-pro] failed to create replay output");
		return false;
	}

	obs_data_t *video_settings = obs_data_create();
	obs_data_set_string(video_settings, "rate_control", "CBR");
	obs_data_set_int(video_settings, "bitrate", 8000);
	obs_data_set_int(video_settings, "keyint_sec", 2);
	obs_data_set_string(video_settings, "preset", "veryfast");
	controller->video = obs_video_encoder_create("obs_x264", "obs-replay-pro-video", video_settings, nullptr);
	obs_data_release(video_settings);
	if (controller->video) {
		obs_encoder_set_video(controller->video, obs_get_video());
		obs_output_set_video_encoder(controller->output, controller->video);
	}

	obs_data_t *audio_settings = obs_data_create();
	obs_data_set_int(audio_settings, "bitrate", 160);
	controller->audio = obs_audio_encoder_create("ffmpeg_aac", "obs-replay-pro-audio", audio_settings, 0, nullptr);
	obs_data_release(audio_settings);
	if (controller->audio) {
		obs_encoder_set_audio(controller->audio, obs_get_audio());
		obs_output_set_audio_encoder(controller->output, controller->audio, 0);
	}

	if (!controller->video || !controller->audio) {
		blog(LOG_WARNING, "[obs-replay-pro] replay output created with an unavailable encoder");
	}
	return true;
}

bool outputActive(const ReplayController *controller)
{
	return controller && controller->output && obs_output_active(controller->output);
}

void updateBufferState(ReplayController *controller)
{
	if (!controller || !controller->dock)
		return;

	int64_t start = 0;
	int64_t end = 0;
	int64_t max_time = int64_t(controller->max_time_sec) * 1000000;
	const bool active = outputActive(controller);
	if (active) {
		uint8_t storage[2048];
		calldata_t cd;
		calldata_init_fixed(&cd, storage, sizeof(storage));
		proc_handler_call(obs_output_get_proc_handler(controller->output), REPLAY_PROC_GET_INFO, &cd);
		start = calldata_int(&cd, "start_time_usec");
		end = calldata_int(&cd, "end_time_usec");
		const int64_t configured = calldata_int(&cd, "max_time_usec");
		if (configured > 0)
			max_time = configured;
		calldata_free(&cd);
	}

	replay_core_dock_effects effects = {};
	replay_core_dock_sync_buffer(controller->dock, active ? 1 : 0, start, end, max_time, &effects);

	int export_state = REPLAY_EXPORT_IDLE;
	int export_error = REPLAY_EXPORT_ERR_NONE;
	if (active) {
		uint8_t storage[512];
		calldata_t cd;
		calldata_init_fixed(&cd, storage, sizeof(storage));
		proc_handler_call(obs_output_get_proc_handler(controller->output), REPLAY_PROC_GET_EXPORT_STATUS, &cd);
		export_state = (int)calldata_int(&cd, "state");
		export_error = (int)calldata_int(&cd, "error");
		calldata_free(&cd);
	}
	replay_core_dock_apply_export_status(controller->dock, export_state, export_error, &effects);

	replay_core_dock_state state = {};
	replay_core_dock_snapshot(controller->dock, &state);
	replay_core_ui_update_dock_state(state.buffer_active, state.buffer_start, state.buffer_end,
					 state.max_duration_usec, state.playhead, state.playing,
					 state.export_state, state.export_error, state.selection_count);
}

void startBuffer(ReplayController *controller)
{
	if (!createOutput(controller) || outputActive(controller))
		return;
	controller->max_time_sec = configuredBufferSeconds();
	obs_data_t *settings = obs_output_get_settings(controller->output);
	obs_data_set_int(settings, "max_time_sec", controller->max_time_sec);
	obs_output_update(controller->output, settings);
	obs_data_release(settings);
	if (!controller->video || !controller->audio) {
		blog(LOG_ERROR, "[obs-replay-pro] cannot start replay buffer without video and audio encoders");
		return;
	}
	if (!obs_output_start(controller->output))
		blog(LOG_WARNING, "[obs-replay-pro] failed to start replay buffer");
	updateBufferState(controller);
}

void stopBuffer(ReplayController *controller)
{
	if (outputActive(controller))
		obs_output_stop(controller->output);
	updateBufferState(controller);
}

void saveReplay(ReplayController *controller)
{
	if (!outputActive(controller))
		return;
	uint8_t storage[256];
	calldata_t cd;
	calldata_init_fixed(&cd, storage, sizeof(storage));
	proc_handler_call(obs_output_get_proc_handler(controller->output), REPLAY_PROC_SAVE, &cd);
	calldata_free(&cd);
}

void exportAll(ReplayController *controller)
{
	if (!outputActive(controller))
		return;
	replay_core_dock_state state = {};
	replay_core_dock_snapshot(controller->dock, &state);
	if (state.buffer_end <= state.buffer_start)
		return;

	// The output's multi-range proc is the supported path for exporting the
	// whole window. A single-selection export proc has different semantics.
	int64_t ranges[2] = {state.buffer_start, state.buffer_end};
	uint8_t storage[512];
	calldata_t cd;
	calldata_init_fixed(&cd, storage, sizeof(storage));
	calldata_set_int(&cd, "count", 1);
	calldata_set_ptr(&cd, "ranges", ranges);
	calldata_set_int(&cd, "mode", REPLAY_EXPORT_MODE_SEPARATE);
	proc_handler_call(obs_output_get_proc_handler(controller->output), REPLAY_PROC_EXPORT_SELECTIONS, &cd);
	const int result = (int)calldata_int(&cd, "result");
	calldata_free(&cd);
	if (result != REPLAY_EXPORT_ERR_NONE) {
		blog(LOG_WARNING, "[obs-replay-pro] full-buffer export rejected: %d", result);
		return;
	}
	replay_core_dock_effects effects = {};
	replay_core_dock_apply_export_status(controller->dock, REPLAY_EXPORT_RUNNING,
					      REPLAY_EXPORT_ERR_NONE, &effects);
}

void seekTo(ReplayController *controller, int64_t usec)
{
	replay_core_dock_effects effects = {};
	replay_core_dock_seek(controller->dock, usec, int64_t(os_gettime_ns() / 1000000), &effects);
}

void tick(void *opaque, float seconds)
{
	auto *controller = static_cast<ReplayController *>(opaque);
	if (!controller)
		return;
	controller->tick_elapsed += seconds;
	if (controller->tick_elapsed < 0.05f)
		return;
	controller->tick_elapsed = 0.0f;

	switch (replay_core_ui_take_action()) {
	case REPLAY_UI_ACTION_TOGGLE_BUFFER:
		if (outputActive(controller))
			stopBuffer(controller);
		else
			startBuffer(controller);
		break;
	case REPLAY_UI_ACTION_SAVE_REPLAY:
		saveReplay(controller);
		break;
	case REPLAY_UI_ACTION_EXPORT_ALL:
		exportAll(controller);
		break;
	case REPLAY_UI_ACTION_SEEK_BACKWARD: {
		replay_core_dock_state state = {};
		replay_core_dock_snapshot(controller->dock, &state);
		if (state.buffer_active)
			seekTo(controller, std::max(state.buffer_start, state.playhead - 5000000));
		break;
	}
	case REPLAY_UI_ACTION_SEEK_FORWARD: {
		replay_core_dock_state state = {};
		replay_core_dock_snapshot(controller->dock, &state);
		if (state.buffer_active)
			seekTo(controller, std::min(state.buffer_end, state.playhead + 5000000));
		break;
	}
	case REPLAY_UI_ACTION_GO_LIVE: {
		replay_core_dock_effects effects = {};
		replay_core_dock_go_live(controller->dock, int64_t(os_gettime_ns() / 1000000), &effects);
		break;
	}
	default:
		break;
	}

	updateBufferState(controller);
}

void destroy(ReplayController *controller)
{
	if (!controller)
		return;
	obs_remove_tick_callback(tick, controller);
	if (outputActive(controller))
		obs_output_stop(controller->output);
	if (controller->output)
		obs_output_release(controller->output);
	if (controller->video)
		obs_encoder_release(controller->video);
	if (controller->audio)
		obs_encoder_release(controller->audio);
	if (controller->dock)
		replay_core_dock_destroy(controller->dock);
	if (controller->timeline)
		replay_core_timeline_destroy(controller->timeline);
	delete controller;
}

} // namespace

bool replay_controller_start(void)
{
	if (g_controller)
		return true;
	auto *controller = new ReplayController();
	controller->max_time_sec = configuredBufferSeconds();
	controller->timeline = replay_core_timeline_create();
	controller->dock = controller->timeline ? replay_core_dock_create(controller->timeline) : nullptr;
	if (!controller->dock) {
		destroy(controller);
		return false;
	}
	g_controller = controller;
	obs_add_tick_callback(tick, controller);
	blog(LOG_INFO, "[obs-replay-pro] Qt-free OBS replay controller started");
	return true;
}

void replay_controller_stop(void)
{
	auto *controller = g_controller;
	g_controller = nullptr;
	destroy(controller);
}
