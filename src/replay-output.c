/******************************************************************************
    Copyright (C) 2023 by Lain Bailey <lain@obsproject.com>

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
#include "ffmpeg-mux.h"
#include "core-bridge.h"
#include "replay-output.h"
#include "replay-buffer.h"
#include "replay-frame-decoder.h"
#include "replay-interface.h"

#include <libavutil/avutil.h>
#include <libavutil/dict.h>
#include <libavutil/pixfmt.h>
#include <string.h>

#define do_log(level, format, ...) \
	blog(level, "[ffmpeg muxer: '%s'] " format, obs_output_get_name(stream->output), ##__VA_ARGS__)

#define warn(format, ...) do_log(LOG_WARNING, format, ##__VA_ARGS__)
#define info(format, ...) do_log(LOG_INFO, format, ##__VA_ARGS__)

static inline void replay_clear(struct ffmpeg_muxer *stream)
{
	if (stream->replay_mutex_initialized) {
		pthread_mutex_lock(&stream->replay_mutex);
	}

	while (stream->packets.size > 0) {
		struct encoder_packet pkt;
		deque_pop_front(&stream->packets, &pkt, sizeof(pkt));
		obs_encoder_packet_release(&pkt);
	}

	deque_free(&stream->packets);
	replay_buffer_player_destroy(stream->player);
	stream->player = NULL;
	replay_buffer_frame_decoder_destroy(stream->frame_decoder);
	stream->frame_decoder = NULL;
	replay_buffer_cache_clear(stream->replay_cache);
	stream->cur_size = 0;
	stream->cur_time = 0;
	stream->max_time = 0;
	stream->save_ts = 0;

	if (stream->replay_mutex_initialized) {
		pthread_mutex_unlock(&stream->replay_mutex);
	}
}

struct replay_retire {
	replay_buffer_cache_t *cache;
	replay_buffer_player_t *player;
	replay_buffer_frame_decoder_t *decoder;
};

static void *replay_retire_thread(void *data)
{
	struct replay_retire *retire = data;

	/* Runs off the encoder thread: the player/decoder threads may still be
	 * winding down, and the cache is torn down as a whole, so stopping hands
	 * back every packet block in one go instead of trimming GOP by GOP. Every
	 * cache reader resolves the pointer under the replay lock, so nothing can
	 * still be inside the cache here. */
	replay_buffer_player_destroy(retire->player);
	replay_buffer_frame_decoder_destroy(retire->decoder);
	replay_buffer_cache_destroy(retire->cache);
	bfree(retire);
	return NULL;
}

static void replay_join_retire(struct ffmpeg_muxer *stream)
{
	if (stream->retire_thread_joinable) {
		pthread_join(stream->retire_thread, NULL);
		stream->retire_thread_joinable = false;
	}
}

/* Stopping releases the cache as a whole instead of trimming it GOP by GOP or
 * block by block. Detach the cache object (along with the preview
 * player/decoder) under the replay lock, then destroy it as a unit on a
 * detached thread so the encoder thread never walks a long packet history.
 * Readers resolve the pointer under the same lock, and a later start creates a
 * fresh cache. */
static void replay_retire_buffer(struct ffmpeg_muxer *stream)
{
	if (stream->replay_mutex_initialized) {
		pthread_mutex_lock(&stream->replay_mutex);
	}

	/* Everything below is O(1) or a handful of queued packets. */
	while (stream->packets.size > 0) {
		struct encoder_packet pkt;
		deque_pop_front(&stream->packets, &pkt, sizeof(pkt));
		obs_encoder_packet_release(&pkt);
	}

	stream->cur_size = 0;
	stream->cur_time = 0;
	stream->max_time = 0;
	stream->save_ts = 0;

	replay_buffer_cache_t *cache = stream->replay_cache;
	replay_buffer_player_t *player = stream->player;
	replay_buffer_frame_decoder_t *decoder = stream->frame_decoder;
	stream->replay_cache = NULL;
	stream->player = NULL;
	stream->frame_decoder = NULL;

	if (stream->replay_mutex_initialized) {
		pthread_mutex_unlock(&stream->replay_mutex);
	}

	if (!cache && !player && !decoder) {
		return;
	}

	/* The previous retire finishes long before this one starts; join it so the
	 * thread handle can be reused. */
	replay_join_retire(stream);

	struct replay_retire *retire = bzalloc(sizeof(*retire));
	if (!retire) {
		/* Out of memory: reclaim in place rather than leak. */
		replay_buffer_player_destroy(player);
		replay_buffer_frame_decoder_destroy(decoder);
		replay_buffer_cache_destroy(cache);
		return;
	}

	retire->cache = cache;
	retire->player = player;
	retire->decoder = decoder;

	stream->retire_thread_joinable =
		pthread_create(&stream->retire_thread, NULL, replay_retire_thread, retire) == 0;
	if (!stream->retire_thread_joinable) {
		replay_retire_thread(retire);
	}
}

static void replay_clear_export_jobs(struct ffmpeg_muxer *stream);

static void ffmpeg_mux_destroy(void *data)
{
	struct ffmpeg_muxer *stream = data;

	/* The GPU encode thread may still be delivering a packet. Stop it from
	 * entering the replay, then wait for the one that is already inside
	 * before anything it touches is torn down: a late packet used to reach the
	 * cache after it was freed, which is where the buffer crashed on stop. */
	if (stream->replay_mutex_initialized) {
		pthread_mutex_lock(&stream->replay_mutex);
		os_atomic_set_bool(&stream->active, false);
		os_atomic_set_bool(&stream->stopping, false);
		stream->replay_shutdown = true;

		if (stream->replay_cond_initialized) {
			while (stream->replay_callbacks > 0) {
				pthread_cond_wait(&stream->replay_cond, &stream->replay_mutex);
			}
		}

		pthread_mutex_unlock(&stream->replay_mutex);
	}

	/* A save or a selection export may still be writing. Join it before any of
	 * the state it reads (the packet list, the paths, the mutexes) goes away. */
	if (stream->mux_thread_joinable) {
		pthread_join(stream->mux_thread, NULL);
		stream->mux_thread_joinable = false;
	}

	/* The last stop may still be reclaiming its buffer; wait for it before the
	 * cache pointer below is freed. */
	replay_join_retire(stream);

	replay_clear_export_jobs(stream);
	replay_clear(stream);
	replay_buffer_cache_destroy(stream->replay_cache);
	stream->replay_cache = NULL;
	if (stream->replay_cond_initialized) {
		pthread_cond_destroy(&stream->replay_cond);
		stream->replay_cond_initialized = false;
	}
	if (stream->replay_mutex_initialized) {
		pthread_mutex_destroy(&stream->replay_mutex);
		stream->replay_mutex_initialized = false;
	}
	for (size_t i = 0; i < stream->mux_packets.num; i++) {
		obs_encoder_packet_release(&stream->mux_packets.array[i]);
	}
	da_free(stream->mux_packets);
	deque_free(&stream->packets);

	os_process_pipe_destroy(stream->pipe);
	dstr_free(&stream->path);
	dstr_free(&stream->printable_path);
	dstr_free(&stream->selection_path);
	dstr_free(&stream->stream_key);
	dstr_free(&stream->muxer_settings);
	if (stream->save_mutex_initialized) {
		pthread_mutex_destroy(&stream->save_mutex);
	}
	bfree(stream);
}

static inline bool capturing(struct ffmpeg_muxer *stream)
{
	return os_atomic_load_bool(&stream->capturing);
}

bool stopping(struct ffmpeg_muxer *stream)
{
	return os_atomic_load_bool(&stream->stopping);
}

bool active(struct ffmpeg_muxer *stream)
{
	return os_atomic_load_bool(&stream->active);
}

static void collect_video_params(struct ffmpeg_muxer *stream, obs_encoder_t *vencoder,
				 struct replay_core_video_track *out)
{
	obs_data_t *settings = obs_encoder_get_settings(vencoder);
	int bitrate = (int)obs_data_get_int(settings, "bitrate");
	video_t *video = obs_get_video();
	const struct video_output_info *info = video_output_get_info(video);

	int codec_tag = (int)obs_data_get_int(settings, "codec_type");
#if __BYTE_ORDER == __LITTLE_ENDIAN
	codec_tag = ((codec_tag >> 24) & 0x000000FF) | ((codec_tag << 8) & 0x00FF0000) |
		    ((codec_tag >> 8) & 0x0000FF00) | ((codec_tag << 24) & 0xFF000000);
#endif

	obs_data_release(settings);

	enum AVColorPrimaries pri = AVCOL_PRI_UNSPECIFIED;
	enum AVColorTransferCharacteristic trc = AVCOL_TRC_UNSPECIFIED;
	enum AVColorSpace spc = AVCOL_SPC_UNSPECIFIED;
	switch (info->colorspace) {
	case VIDEO_CS_601:
		pri = AVCOL_PRI_SMPTE170M;
		trc = AVCOL_TRC_SMPTE170M;
		spc = AVCOL_SPC_SMPTE170M;
		break;
	case VIDEO_CS_DEFAULT:
	case VIDEO_CS_709:
		pri = AVCOL_PRI_BT709;
		trc = AVCOL_TRC_BT709;
		spc = AVCOL_SPC_BT709;
		break;
	case VIDEO_CS_SRGB:
		pri = AVCOL_PRI_BT709;
		trc = AVCOL_TRC_IEC61966_2_1;
		spc = AVCOL_SPC_BT709;
		break;
	case VIDEO_CS_2100_PQ:
		pri = AVCOL_PRI_BT2020;
		trc = AVCOL_TRC_SMPTE2084;
		spc = AVCOL_SPC_BT2020_NCL;
		break;
	case VIDEO_CS_2100_HLG:
		pri = AVCOL_PRI_BT2020;
		trc = AVCOL_TRC_ARIB_STD_B67;
		spc = AVCOL_SPC_BT2020_NCL;
	}

	const enum AVColorRange range = (info->range == VIDEO_RANGE_FULL) ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
	const enum AVChromaLocation chroma_location = AVCHROMA_LOC_UNSPECIFIED;

	const int max_luminance = (trc == AVCOL_TRC_SMPTE2084) ? (int)obs_get_video_hdr_nominal_peak_level()
							       : ((trc == AVCOL_TRC_ARIB_STD_B67) ? 1000 : 0);

	out->codec = obs_encoder_get_codec(vencoder);
	out->bitrate = bitrate;
	out->width = obs_output_get_width(stream->output);
	out->height = obs_output_get_height(stream->output);
	out->color_primaries = (int)pri;
	out->color_trc = (int)trc;
	out->colorspace = (int)spc;
	out->color_range = (int)range;
	out->chroma_location = (int)chroma_location;
	out->max_luminance = max_luminance;
	out->fps_num = (int)info->fps_num;
	out->fps_den = (int)info->fps_den;
	out->codec_tag = codec_tag;
}

static void collect_audio_params(obs_encoder_t *aencoder, struct replay_core_audio_track *out)
{
	obs_data_t *settings = obs_encoder_get_settings(aencoder);
	audio_t *audio = obs_get_audio();

	out->codec = obs_encoder_get_codec(aencoder);
	out->name = obs_encoder_get_name(aencoder);
	out->bitrate = (int)obs_data_get_int(settings, "bitrate");
	out->sample_rate = (int)obs_encoder_get_sample_rate(aencoder);
	out->frame_size = (int)obs_encoder_get_frame_size(aencoder);
	out->priming_samples = (int)obs_encoder_get_priming_samples(aencoder);
	out->channels = (int)audio_output_get_channels(audio);

	obs_data_release(settings);
}

static void log_muxer_params(struct ffmpeg_muxer *stream, const char *settings)
{
	int ret;

	AVDictionary *dict = NULL;
	if ((ret = av_dict_parse_string(&dict, settings, "=", " ", 0))) {
		warn("Failed to parse muxer settings: %s\n%s", av_err2str(ret), settings);

		av_dict_free(&dict);
		return;
	}

	if (av_dict_count(dict) > 0) {
		struct dstr str = {0};

		AVDictionaryEntry *entry = NULL;
		while ((entry = av_dict_get(dict, "", entry, AV_DICT_IGNORE_SUFFIX))) {
			dstr_catf(&str, "\n\t%s=%s", entry->key, entry->value);
		}

		info("Using muxer settings:%s", str.array);
		dstr_free(&str);
	}

	av_dict_free(&dict);
}

static void resolve_muxer_settings(struct ffmpeg_muxer *stream, struct dstr *mux)
{
	if (dstr_is_empty(&stream->muxer_settings)) {
		obs_data_t *settings = obs_output_get_settings(stream->output);
		dstr_copy(mux, obs_data_get_string(settings, "muxer_settings"));
		obs_data_release(settings);
	} else {
		dstr_copy(mux, stream->muxer_settings.array);
	}

	log_muxer_params(stream, mux->array);
}

/* Fallback used when the Go core is not installed. Keep the argument order in
 * sync with core/internal/muxargs. */
static void append_mux_args(os_process_args_t *args, const struct replay_core_mux_request *request)
{
	const struct replay_core_video_track *video = request->video;

	os_process_args_add_arg(args, request->path);
	os_process_args_add_argf(args, "%d", video ? 1 : 0);
	os_process_args_add_argf(args, "%d", request->audio_count);

	if (video) {
		os_process_args_add_arg(args, video->codec);
		os_process_args_add_argf(args, "%d", video->bitrate);
		os_process_args_add_argf(args, "%d", video->width);
		os_process_args_add_argf(args, "%d", video->height);
		os_process_args_add_argf(args, "%d", video->color_primaries);
		os_process_args_add_argf(args, "%d", video->color_trc);
		os_process_args_add_argf(args, "%d", video->colorspace);
		os_process_args_add_argf(args, "%d", video->color_range);
		os_process_args_add_argf(args, "%d", video->chroma_location);
		os_process_args_add_argf(args, "%d", video->max_luminance);
		os_process_args_add_argf(args, "%d", video->fps_num);
		os_process_args_add_argf(args, "%d", video->fps_den);
		os_process_args_add_argf(args, "%d", video->codec_tag);
	}

	if (request->audio_count > 0) {
		os_process_args_add_arg(args, request->audio[0].codec);

		for (int i = 0; i < request->audio_count; i++) {
			const struct replay_core_audio_track *track = &request->audio[i];

			os_process_args_add_arg(args, track->name);
			os_process_args_add_argf(args, "%d", track->bitrate);
			os_process_args_add_argf(args, "%d", track->sample_rate);
			os_process_args_add_argf(args, "%d", track->frame_size);
			os_process_args_add_argf(args, "%d", track->priming_samples);
			os_process_args_add_argf(args, "%d", track->channels);
		}
	}

	os_process_args_add_arg(args, request->stream_key);
	os_process_args_add_arg(args, request->muxer_settings);
}

/* Appends the arguments produced by the Go core. Returns false when the core is
 * missing or rejected the request, so the caller can take the fallback. */
static bool append_mux_args_from_core(os_process_args_t *args, const struct replay_core_mux_request *request)
{
	size_t len = 0;
	const char *buffer = replay_core_build_mux_args(request, &len);

	if (!buffer || len == 0) {
		replay_core_free_args(buffer);
		return false;
	}

	const char *end = buffer + len;
	for (const char *arg = buffer; arg < end; arg += strlen(arg) + 1) {
		os_process_args_add_arg(args, arg);
	}

	replay_core_free_args(buffer);
	return true;
}

#ifdef _WIN32
#define FFMPEG_MUX "obs-ffmpeg-mux.exe"
#else
#define FFMPEG_MUX "obs-ffmpeg-mux"
#endif

static void build_command_line(struct ffmpeg_muxer *stream, os_process_args_t **args, const char *path)
{
	obs_encoder_t *vencoder = obs_output_get_video_encoder(stream->output);
	obs_encoder_t *aencoders[MAX_AUDIO_MIXES];
	struct replay_core_video_track video = {0};
	struct replay_core_audio_track audio[MAX_AUDIO_MIXES] = {0};
	struct replay_core_mux_request request = {0};
	struct dstr mux = {0};
	int num_tracks = 0;

	for (;;) {
		obs_encoder_t *aencoder = obs_output_get_audio_encoder(stream->output, num_tracks);
		if (!aencoder) {
			break;
		}

		aencoders[num_tracks] = aencoder;
		num_tracks++;

		/* libobs stops at MAX_AUDIO_MIXES; keep the arrays below in bounds
		 * even if that limit ever changes. */
		if (num_tracks == MAX_AUDIO_MIXES) {
			break;
		}
	}

	char *exe = os_get_executable_path_ptr(FFMPEG_MUX);
	*args = os_process_args_create(exe);
	bfree(exe);

	dstr_copy(&stream->path, path);

	if (vencoder) {
		collect_video_params(stream, vencoder, &video);
	}
	for (int i = 0; i < num_tracks; i++) {
		collect_audio_params(aencoders[i], &audio[i]);
	}

	resolve_muxer_settings(stream, &mux);

	request.path = path;
	request.stream_key = dstr_is_empty(&stream->stream_key) ? "" : stream->stream_key.array;
	request.muxer_settings = mux.array ? mux.array : "";
	request.video = vencoder ? &video : NULL;
	request.audio = audio;
	request.audio_count = num_tracks;

	if (append_mux_args_from_core(*args, &request)) {
		info("Built the ffmpeg-mux command line with replay core %s", replay_core_version());
	} else {
		if (replay_core_available()) {
			warn("Replay core could not build the ffmpeg-mux command line, using the fallback");
		}
		append_mux_args(*args, &request);
	}

	dstr_free(&mux);
}

void start_pipe(struct ffmpeg_muxer *stream, const char *path)
{
	os_process_args_t *args = NULL;
	build_command_line(stream, &args, path);
	stream->pipe = os_process_pipe_create2(args, "w");
	os_process_args_destroy(args);
}

int deactivate(struct ffmpeg_muxer *stream, int code)
{
	int ret = -1;

	if (stream->is_hls) {
		if (stream->mux_thread_joinable) {
			os_event_signal(stream->stop_event);
			os_sem_post(stream->write_sem);
			pthread_join(stream->mux_thread, NULL);
			stream->mux_thread_joinable = false;
		}
	}

	if (active(stream)) {
		ret = os_process_pipe_destroy(stream->pipe);
		stream->pipe = NULL;

		os_atomic_set_bool(&stream->active, false);
		os_atomic_set_bool(&stream->sent_headers, false);

		info("Output of file '%s' stopped",
		     dstr_is_empty(&stream->printable_path) ? stream->path.array : stream->printable_path.array);
	}

	if (code) {
		obs_output_signal_stop(stream->output, code);
	} else if (stopping(stream)) {
		obs_output_end_data_capture(stream->output);
	}

	if (stream->is_hls) {
		pthread_mutex_lock(&stream->write_mutex);

		while (stream->packets.size) {
			struct encoder_packet packet;
			deque_pop_front(&stream->packets, &packet, sizeof(packet));
			obs_encoder_packet_release(&packet);
		}

		pthread_mutex_unlock(&stream->write_mutex);
	}

	os_atomic_set_bool(&stream->stopping, false);
	return ret;
}

void ffmpeg_mux_stop(void *data, uint64_t ts)
{
	struct ffmpeg_muxer *stream = data;

	if (capturing(stream) || ts == 0) {
		stream->stop_ts = (int64_t)ts / 1000LL;
		os_atomic_set_bool(&stream->stopping, true);
		os_atomic_set_bool(&stream->capturing, false);
	}
}

static void signal_failure(struct ffmpeg_muxer *stream)
{
	char error[1024];
	int ret;
	int code;

	size_t len;

	len = os_process_pipe_read_err(stream->pipe, (uint8_t *)error, sizeof(error) - 1);

	if (len > 0) {
		error[len] = 0;
		warn("ffmpeg-mux: %s", error);
		obs_output_set_last_error(stream->output, error);
	}

	ret = deactivate(stream, 0);

	switch (ret) {
	case FFM_UNSUPPORTED:
		code = OBS_OUTPUT_UNSUPPORTED;
		break;
	default:
		if (stream->is_network) {
			code = OBS_OUTPUT_DISCONNECTED;
		} else {
			code = OBS_OUTPUT_ENCODE_ERROR;
		}
	}

	obs_output_signal_stop(stream->output, code);
	os_atomic_set_bool(&stream->capturing, false);
}

static void find_best_filename(struct dstr *path, bool space)
{
	int num = 2;

	if (!os_file_exists(path->array)) {
		return;
	}

	const char *ext = strrchr(path->array, '.');
	if (!ext) {
		return;
	}

	size_t extstart = ext - path->array;
	struct dstr testpath;
	dstr_init_copy_dstr(&testpath, path);
	for (;;) {
		dstr_resize(&testpath, extstart);
		dstr_catf(&testpath, space ? " (%d)" : "_%d", num++);
		dstr_cat(&testpath, ext);

		if (!os_file_exists(testpath.array)) {
			dstr_free(path);
			dstr_init_move(path, &testpath);
			break;
		}
	}
}

/* Inserts a marker before the extension, leaving the container the ffmpeg
 * helper infers from the name intact ("Replay ....mkv" -> "Replay ..._trimmed.mkv"). */
static void insert_filename_suffix(struct dstr *path, const char *suffix)
{
	if (!suffix || !*suffix) {
		return;
	}

	const char *slash = strrchr(path->array, '/');
	const char *dot = strrchr(path->array, '.');
	const size_t pos = (dot && (!slash || dot > slash)) ? (size_t)(dot - path->array) : path->len;
	dstr_insert(path, pos, suffix);
}

static void generate_filename(struct ffmpeg_muxer *stream, struct dstr *dst, bool overwrite, const char *suffix)
{
	obs_data_t *settings = obs_output_get_settings(stream->output);
	const char *dir = obs_data_get_string(settings, "directory");
	const char *fmt = obs_data_get_string(settings, "format");
	const char *ext = obs_data_get_string(settings, "extension");
	bool space = obs_data_get_bool(settings, "allow_spaces");

	char *filename = os_generate_formatted_filename(ext, space, fmt);

	dstr_copy(dst, dir);
#ifdef _WIN32
	/* Windows accepts both separators, but the suffix helpers below look for
	 * '/'. POSIX keeps the path untouched: a backslash is a valid filename. */
	dstr_replace(dst, "\\", "/");
#endif
	if (dstr_end(dst) != '/') {
		dstr_cat_ch(dst, '/');
	}
	dstr_cat(dst, filename);
	/* The marker goes in before the uniqueness pass, so a repeated export is
	 * numbered like any other file instead of reusing a taken name. */
	insert_filename_suffix(dst, suffix);

	char *slash = strrchr(dst->array, '/');
	if (slash) {
		*slash = 0;
		os_mkdirs(dst->array);
		*slash = '/';
	}

	if (!overwrite) {
		find_best_filename(dst, space);
	}

	bfree(filename);
	obs_data_release(settings);
}

bool write_packet(struct ffmpeg_muxer *stream, struct encoder_packet *packet)
{
	bool is_video = packet->type == OBS_ENCODER_VIDEO;
	size_t ret;

	struct ffm_packet_info info = {.pts = packet->pts,
				       .dts = packet->dts,
				       .size = (uint32_t)packet->size,
				       .index = (int)packet->track_idx,
				       .type = is_video ? FFM_PACKET_VIDEO : FFM_PACKET_AUDIO,
				       .keyframe = packet->keyframe};

	if (stream->split_file) {
		if (is_video) {
			info.dts -= stream->video_pts_offset;
			info.pts -= stream->video_pts_offset;
		} else {
			info.dts -= stream->audio_dts_offsets[info.index];
			info.pts -= stream->audio_dts_offsets[info.index];
		}
	}

	ret = os_process_pipe_write(stream->pipe, (const uint8_t *)&info, sizeof(info));
	if (ret != sizeof(info)) {
		warn("os_process_pipe_write for info structure failed");
		/* Replay saves and selection exports run on their own helper
		 * process; a failure there must fail that file only, not stop the
		 * live replay through signal_failure(). */
		if (!stream->replay_mux) {
			signal_failure(stream);
		}
		return false;
	}

	ret = os_process_pipe_write(stream->pipe, packet->data, packet->size);
	if (ret != packet->size) {
		warn("os_process_pipe_write for packet data failed");
		if (!stream->replay_mux) {
			signal_failure(stream);
		}
		return false;
	}

	stream->total_bytes += packet->size;

	if (stream->split_file) {
		stream->cur_size += packet->size;
	}

	return true;
}

static bool send_audio_headers(struct ffmpeg_muxer *stream, obs_encoder_t *aencoder, size_t idx)
{
	struct encoder_packet packet = {.type = OBS_ENCODER_AUDIO, .timebase_den = 1, .track_idx = idx};

	if (!obs_encoder_get_extra_data(aencoder, &packet.data, &packet.size)) {
		return false;
	}
	return write_packet(stream, &packet);
}

static bool send_video_headers(struct ffmpeg_muxer *stream)
{
	obs_encoder_t *vencoder = obs_output_get_video_encoder(stream->output);

	struct encoder_packet packet = {.type = OBS_ENCODER_VIDEO, .timebase_den = 1};

	if (!obs_encoder_get_extra_data(vencoder, &packet.data, &packet.size)) {
		return false;
	}
	return write_packet(stream, &packet);
}

bool send_headers(struct ffmpeg_muxer *stream)
{
	obs_encoder_t *aencoder;
	size_t idx = 0;

	if (!send_video_headers(stream)) {
		return false;
	}

	do {
		aencoder = obs_output_get_audio_encoder(stream->output, idx);
		if (aencoder) {
			if (!send_audio_headers(stream, aencoder, idx)) {
				return false;
			}
			idx++;
		}
	} while (aencoder);

	return true;
}

uint64_t ffmpeg_mux_total_bytes(void *data)
{
	struct ffmpeg_muxer *stream = data;
	return stream->total_bytes;
}

static const char *replay_getname(void *type)
{
	UNUSED_PARAMETER(type);
	return obs_module_text("OBSReplayPro");
}

static void save_replay_proc(void *data, calldata_t *cd)
{

	UNUSED_PARAMETER(cd);
	struct ffmpeg_muxer *stream = data;

	if (os_atomic_load_bool(&stream->active)) {
		obs_encoder_t *vencoder = obs_output_get_video_encoder(stream->output);
		if (obs_encoder_paused(vencoder)) {
			info("Could not save buffer because the encoder is paused");
			return;
		}

		stream->save_ts = os_gettime_ns() / 1000LL;
	}
}

static void get_last_replay(void *data, calldata_t *cd)
{
	struct ffmpeg_muxer *stream = data;
	if (!os_atomic_load_bool(&stream->muxing)) {
		calldata_set_string(cd, "path", stream->path.array);
	}
}

static void get_replay_info(void *data, calldata_t *cd)
{
	struct ffmpeg_muxer *stream = data;
	struct replay_buffer_cache_info info;

	/* One lock, one snapshot: the timeline must not see a start time from
	 * before an eviction next to a keyframe count from after it. The replay
	 * lock also keeps a stop from destroying the cache mid-query. */
	pthread_mutex_lock(&stream->replay_mutex);
	replay_buffer_cache_get_info(stream->replay_cache, &info);
	pthread_mutex_unlock(&stream->replay_mutex);

	calldata_set_int(cd, "start_time_usec", info.start_usec);
	calldata_set_int(cd, "end_time_usec", info.end_usec);
	calldata_set_int(cd, "keyframe_count", (long long)info.keyframe_count);
	/* The configured length limit, not the length buffered so far, so the UI can
	 * draw a fixed timeline instead of one that grows while the buffer fills. */
	calldata_set_int(cd, "max_time_usec", info.max_time_usec);
	calldata_set_int(cd, "packet_count", (long long)info.packet_count);
	calldata_set_int(cd, "bytes", info.bytes);
	calldata_set_int(cd, "dropped_packets", (long long)info.dropped_packets);
	calldata_set_int(cd, "dropped_bytes", (long long)info.dropped_bytes);
	calldata_set_int(cd, "dropped_keyframes", (long long)info.dropped_keyframes);
	calldata_set_int(cd, "push_failures", (long long)info.push_failures);
}

/* Fills the ordinal/dts/duration outputs of the find_* procs, or reports
 * REPLAY_INVALID_ORDINAL when the cache moved on between the lookup and
 * the info query. */
static void set_replay_keyframe_result(calldata_t *cd, bool found, size_t ordinal,
				       const struct replay_buffer_keyframe_info *frame_info)
{
	if (!found) {
		calldata_set_int(cd, "ordinal", REPLAY_INVALID_ORDINAL);
		calldata_set_int(cd, "dts_usec", 0);
		calldata_set_int(cd, "duration_usec", 0);
		return;
	}

	calldata_set_int(cd, "ordinal", (long long)ordinal);
	calldata_set_int(cd, "dts_usec", frame_info->dts_usec);
	calldata_set_int(cd, "duration_usec", frame_info->duration_usec);
}

static void find_replay_keyframe(void *data, calldata_t *cd)
{
	struct ffmpeg_muxer *stream = data;
	const int64_t time_usec = calldata_int(cd, "time_usec");
	struct replay_buffer_keyframe_info frame_info = {0};
	size_t ordinal = 0;

	/* The buffer keeps rolling between the two calls, so the ordinal may have
	 * been evicted. Report no keyframe instead of a zero timestamp. The replay
	 * lock keeps a stop from destroying the cache mid-query. */
	pthread_mutex_lock(&stream->replay_mutex);
	const bool found = replay_buffer_cache_find_keyframe(stream->replay_cache, time_usec, &ordinal) &&
			   replay_buffer_cache_get_keyframe_info(stream->replay_cache, ordinal, &frame_info);
	pthread_mutex_unlock(&stream->replay_mutex);
	set_replay_keyframe_result(cd, found, ordinal, &frame_info);
}

static void find_prev_replay_keyframe(void *data, calldata_t *cd)
{
	struct ffmpeg_muxer *stream = data;
	const int64_t time_usec = calldata_int(cd, "time_usec");
	struct replay_buffer_keyframe_info frame_info = {0};
	size_t ordinal = 0;

	pthread_mutex_lock(&stream->replay_mutex);
	const bool found = replay_buffer_cache_find_prev_keyframe(stream->replay_cache, time_usec, &ordinal) &&
			   replay_buffer_cache_get_keyframe_info(stream->replay_cache, ordinal, &frame_info);
	pthread_mutex_unlock(&stream->replay_mutex);
	set_replay_keyframe_result(cd, found, ordinal, &frame_info);
}

static void find_next_replay_keyframe(void *data, calldata_t *cd)
{
	struct ffmpeg_muxer *stream = data;
	const int64_t time_usec = calldata_int(cd, "time_usec");
	struct replay_buffer_keyframe_info frame_info = {0};
	size_t ordinal = 0;

	pthread_mutex_lock(&stream->replay_mutex);
	const bool found = replay_buffer_cache_find_next_keyframe(stream->replay_cache, time_usec, &ordinal) &&
			   replay_buffer_cache_get_keyframe_info(stream->replay_cache, ordinal, &frame_info);
	pthread_mutex_unlock(&stream->replay_mutex);
	set_replay_keyframe_result(cd, found, ordinal, &frame_info);
}

static void request_replay_full_frame(void *data, calldata_t *cd)
{
	struct ffmpeg_muxer *stream = data;
	const int64_t time_usec = calldata_int(cd, "time_usec");
	const uint64_t request_id = (uint64_t)calldata_int(cd, "request_id");
	bool accepted = false;

	pthread_mutex_lock(&stream->replay_mutex);
	if (stream->frame_decoder) {
		accepted = replay_buffer_frame_decoder_request(stream->frame_decoder, time_usec, request_id);
	}
	pthread_mutex_unlock(&stream->replay_mutex);

	calldata_set_int(cd, "accepted", accepted ? 1 : 0);
}

static void copy_replay_full_frame(void *data, calldata_t *cd)
{
	struct ffmpeg_muxer *stream = data;
	const uint64_t request_id = (uint64_t)calldata_int(cd, "request_id");
	const long long capacity_int = calldata_int(cd, "capacity");
	const size_t capacity = capacity_int > 0 ? (size_t)capacity_int : 0;
	uint8_t *dst = calldata_ptr(cd, "dst");
	int status = REPLAY_FRAME_FAILED;
	uint32_t width = 0;
	uint32_t height = 0;
	size_t size = 0;

	pthread_mutex_lock(&stream->replay_mutex);
	if (stream->frame_decoder) {
		replay_buffer_frame_decoder_copy(stream->frame_decoder, request_id, dst, capacity, &status, &width,
						 &height, &size);
	}
	pthread_mutex_unlock(&stream->replay_mutex);

	calldata_set_int(cd, "status", status);
	calldata_set_int(cd, "width", width);
	calldata_set_int(cd, "height", height);
	calldata_set_int(cd, "size", (long long)size);
}

static void get_replay_export_status(void *data, calldata_t *cd)
{
	struct ffmpeg_muxer *stream = data;

	calldata_set_int(cd, "state", os_atomic_load_long(&stream->export_state));
	calldata_set_int(cd, "error", os_atomic_load_long(&stream->export_error));
}

static void set_replay_limits(void *data, calldata_t *cd)
{
	struct ffmpeg_muxer *stream = data;
	const int64_t max_time_sec = calldata_int(cd, "max_time_sec");

	obs_data_t *settings = obs_data_create();
	obs_data_set_int(settings, "max_time_sec", max_time_sec);
	obs_output_update(stream->output, settings);
	obs_data_release(settings);

	stream->max_time = max_time_sec * 1000000LL;
	pthread_mutex_lock(&stream->replay_mutex);
	replay_buffer_cache_set_limits(stream->replay_cache, stream->max_time);
	pthread_mutex_unlock(&stream->replay_mutex);
}

static void start_replay_playback(void *data, calldata_t *cd)
{
	struct ffmpeg_muxer *stream = data;
	const int64_t time_usec = calldata_int(cd, "time_usec");
	bool accepted = false;

	pthread_mutex_lock(&stream->replay_mutex);
	if (stream->player && active(stream)) {
		accepted = replay_buffer_player_start(stream->player, time_usec);
	}
	pthread_mutex_unlock(&stream->replay_mutex);

	calldata_set_int(cd, "accepted", accepted ? 1 : 0);
}

static void stop_replay_playback(void *data, calldata_t *cd)
{
	UNUSED_PARAMETER(cd);
	struct ffmpeg_muxer *stream = data;

	pthread_mutex_lock(&stream->replay_mutex);
	if (stream->player) {
		replay_buffer_player_stop(stream->player);
	}
	pthread_mutex_unlock(&stream->replay_mutex);
}

static void next_replay_playback_frame(void *data, calldata_t *cd)
{
	struct ffmpeg_muxer *stream = data;
	const long long capacity_int = calldata_int(cd, "capacity");
	const size_t capacity = capacity_int > 0 ? (size_t)capacity_int : 0;
	uint8_t *dst = calldata_ptr(cd, "dst");
	long long target_usec = INT64_MIN;
	calldata_get_int(cd, "target_usec", &target_usec);
	uint32_t width = 0;
	uint32_t height = 0;
	size_t size = 0;
	int64_t dts_usec = 0;
	int status = REPLAY_PLAYBACK_FAILED;

	pthread_mutex_lock(&stream->replay_mutex);
	if (stream->player) {
		status = replay_buffer_player_next_frame(stream->player, dst, capacity, (int64_t)target_usec, &width,
							 &height, &size, &dts_usec);
	}
	pthread_mutex_unlock(&stream->replay_mutex);

	calldata_set_int(cd, "status", status);
	calldata_set_int(cd, "width", width);
	calldata_set_int(cd, "height", height);
	calldata_set_int(cd, "size", (long long)size);
	calldata_set_int(cd, "dts_usec", dts_usec);
}

static bool replay_begin_mux(struct ffmpeg_muxer *stream);
static void replay_prepare_packets(struct ffmpeg_muxer *stream, replay_buffer_snapshot_t *snapshot,
				   int64_t base_offset_usec);
static void replay_make_temp_path(const char *final_path, struct dstr *temp_path);
static void replay_free_mux_packets(struct ffmpeg_muxer *stream);
static void replay_clear_export_jobs(struct ffmpeg_muxer *stream);
static void *replay_mux_thread(void *data);

static void export_replay_selection(void *data, calldata_t *cd)
{
	struct ffmpeg_muxer *stream = data;
	const int64_t start_usec = calldata_int(cd, "start_usec");
	const int64_t end_usec = calldata_int(cd, "end_usec");
	int64_t actual_start = 0;
	int64_t actual_end = 0;
	int result = REPLAY_EXPORT_ERR_INVALID;

	if (!active(stream)) {
		result = REPLAY_EXPORT_ERR_INACTIVE;
	} else if (start_usec >= end_usec) {
		result = REPLAY_EXPORT_ERR_INVALID;
	} else {
		/* Resolve the range and take packet references in one pass. The
		 * snapshot also reports the range the cache actually settled on, so
		 * there is no second scan and no window between validation and
		 * snapshot creation. The replay lock keeps a stop from destroying the
		 * cache mid-query. */
		pthread_mutex_lock(&stream->replay_mutex);
		replay_buffer_cache_t *cache = stream->replay_cache;
		replay_buffer_snapshot_t *snapshot =
			cache ? replay_buffer_cache_create_range_snapshot(cache, start_usec, end_usec, &actual_start,
									  &actual_end)
			      : NULL;
		pthread_mutex_unlock(&stream->replay_mutex);

		if (!cache) {
			result = REPLAY_EXPORT_ERR_INACTIVE;
		} else if (!snapshot) {
			blog(LOG_WARNING, "[replay] export: %.3fs - %.3fs does not resolve to a range",
			     (double)start_usec / 1000000.0, (double)end_usec / 1000000.0);
			result = REPLAY_EXPORT_ERR_INVALID;
		} else if (!replay_begin_mux(stream)) {
			replay_buffer_snapshot_release(snapshot);
			result = REPLAY_EXPORT_ERR_BUSY;
		} else {
			stream->selection_export = true;
			/* Only the GOPs the writer has not reached yet are protected; the
			 * snapshot already holds its own references, but the buffered copy
			 * must stay resolvable until it is written. A stop may already have
			 * replaced the cache; pinning a fresh one would be meaningless. */
			pthread_mutex_lock(&stream->replay_mutex);
			if (stream->replay_cache == cache) {
				replay_buffer_cache_set_pin(cache, actual_start, actual_end);
			}
			pthread_mutex_unlock(&stream->replay_mutex);
			replay_prepare_packets(stream, snapshot, 0);
			blog(LOG_INFO, "[replay] export: %zu packets for %.3fs - %.3fs", stream->mux_packets.num,
			     (double)actual_start / 1000000.0, (double)actual_end / 1000000.0);
			replay_buffer_snapshot_release(snapshot);

			/* Write to a temporary file first so a failed export never
			 * leaves a partial file behind. */
			/* A marker in the name keeps trimmed exports apart from whole-buffer
			 * saves and from each other in the output folder. */
			generate_filename(stream, &stream->selection_path, false, "_trimmed");
			replay_make_temp_path(stream->selection_path.array, &stream->path);
			os_unlink(stream->path.array);

			os_atomic_set_long(&stream->export_error, REPLAY_EXPORT_ERR_NONE);
			os_atomic_set_long(&stream->export_state, REPLAY_EXPORT_RUNNING);

			stream->mux_thread_joinable =
				pthread_create(&stream->mux_thread, NULL, replay_mux_thread, stream) == 0;
			if (!stream->mux_thread_joinable) {
				warn("Failed to create replay selection muxer thread");
				replay_free_mux_packets(stream);
				stream->selection_export = false;
				os_atomic_set_long(&stream->export_state, REPLAY_EXPORT_FAILED);
				os_atomic_set_long(&stream->export_error, REPLAY_EXPORT_ERR_WRITE);
				os_atomic_set_bool(&stream->muxing, false);
				/* No thread was started to release the protection for us. */
				pthread_mutex_lock(&stream->replay_mutex);
				replay_buffer_cache_clear_pin(stream->replay_cache);
				pthread_mutex_unlock(&stream->replay_mutex);
				result = REPLAY_EXPORT_ERR_WRITE;
			} else {
				result = REPLAY_EXPORT_ERR_NONE;
			}
		}
	}

	calldata_set_int(cd, "result", result);
	calldata_set_int(cd, "actual_start_usec", actual_start);
	calldata_set_int(cd, "actual_end_usec", actual_end);
}

/* Exports several timeline selections at once. Each range is resolved and
 * snapshotted independently, then the mux thread either writes one file per
 * range (REPLAY_EXPORT_MODE_SEPARATE) or concatenates all of them into a single
 * file (REPLAY_EXPORT_MODE_MERGE). Ranges that do not resolve to a keyframe
 * backed interval are skipped; actual_count reports how many were accepted. */
static void export_replay_selections(void *data, calldata_t *cd)
{
	struct ffmpeg_muxer *stream = data;
	const long long count = calldata_int(cd, "count");
	const int mode = (int)calldata_int(cd, "mode");
	const int64_t *ranges = calldata_ptr(cd, "ranges");
	int result = REPLAY_EXPORT_ERR_INVALID;
	int actual_count = 0;

	if (!active(stream)) {
		result = REPLAY_EXPORT_ERR_INACTIVE;
	} else if (!ranges || count <= 0 || count > 1024) {
		result = REPLAY_EXPORT_ERR_INVALID;
	} else if (!replay_begin_mux(stream)) {
		result = REPLAY_EXPORT_ERR_BUSY;
	} else {
		int64_t pin_start = INT64_MAX;
		int64_t pin_end = INT64_MIN;

		replay_clear_export_jobs(stream);

		/* The replay lock keeps a stop from destroying the cache while a range
		 * is being resolved; each snapshot takes its own references. */
		replay_buffer_cache_t *cache = NULL;

		for (long long i = 0; i < count; i++) {
			const int64_t start_usec = ranges[i * 2];
			const int64_t end_usec = ranges[i * 2 + 1];
			int64_t actual_start = 0;
			int64_t actual_end = 0;

			if (start_usec >= end_usec) {
				continue;
			}

			pthread_mutex_lock(&stream->replay_mutex);
			cache = stream->replay_cache;
			replay_buffer_snapshot_t *snapshot =
				cache ? replay_buffer_cache_create_range_snapshot(cache, start_usec, end_usec, &actual_start,
										  &actual_end)
				      : NULL;
			pthread_mutex_unlock(&stream->replay_mutex);
			if (!snapshot) {
				continue;
			}

			struct replay_export_job job = {0};
			dstr_init(&job.final_path);
			dstr_init(&job.temp_path);
			job.start_usec = actual_start;
			job.end_usec = actual_end;

			da_push_back(stream->export_snapshots, &snapshot);
			da_push_back(stream->export_jobs, &job);

			if (actual_start < pin_start) {
				pin_start = actual_start;
			}
			if (actual_end > pin_end) {
				pin_end = actual_end;
			}
		}

		actual_count = (int)stream->export_jobs.num;

		if (actual_count == 0 || pin_start >= pin_end) {
			replay_clear_export_jobs(stream);
			os_atomic_set_bool(&stream->muxing, false);
			result = REPLAY_EXPORT_ERR_INVALID;
		} else {
			stream->export_multi = true;
			stream->export_merge = mode == REPLAY_EXPORT_MODE_MERGE;
			stream->selection_export = true;
			pthread_mutex_lock(&stream->replay_mutex);
			if (stream->replay_cache == cache) {
				replay_buffer_cache_set_pin(cache, pin_start, pin_end);
			}
			pthread_mutex_unlock(&stream->replay_mutex);

			if (stream->export_merge) {
				struct replay_export_job *job = &stream->export_jobs.array[0];
				generate_filename(stream, &job->final_path, false, "_merged");
				replay_make_temp_path(job->final_path.array, &job->temp_path);
				os_unlink(job->temp_path.array);
			} else {
				for (size_t i = 0; i < stream->export_jobs.num; i++) {
					struct replay_export_job *job = &stream->export_jobs.array[i];
					struct dstr suffix;
					dstr_init(&suffix);
					dstr_catf(&suffix, "_trimmed_%d", (int)i + 1);
					generate_filename(stream, &job->final_path, false, suffix.array);
					dstr_free(&suffix);
					replay_make_temp_path(job->final_path.array, &job->temp_path);
					os_unlink(job->temp_path.array);
				}
			}

			os_atomic_set_long(&stream->export_error, REPLAY_EXPORT_ERR_NONE);
			os_atomic_set_long(&stream->export_state, REPLAY_EXPORT_RUNNING);

			stream->mux_thread_joinable =
				pthread_create(&stream->mux_thread, NULL, replay_mux_thread, stream) == 0;
			if (!stream->mux_thread_joinable) {
				warn("Failed to create replay selections muxer thread");
				stream->export_multi = false;
				stream->selection_export = false;
				replay_free_mux_packets(stream);
				replay_clear_export_jobs(stream);
				os_atomic_set_long(&stream->export_state, REPLAY_EXPORT_FAILED);
				os_atomic_set_long(&stream->export_error, REPLAY_EXPORT_ERR_WRITE);
				os_atomic_set_bool(&stream->muxing, false);
				pthread_mutex_lock(&stream->replay_mutex);
				replay_buffer_cache_clear_pin(stream->replay_cache);
				pthread_mutex_unlock(&stream->replay_mutex);
				result = REPLAY_EXPORT_ERR_WRITE;
			} else {
				result = REPLAY_EXPORT_ERR_NONE;
			}
		}
	}

	calldata_set_int(cd, "result", result);
	calldata_set_int(cd, "actual_count", actual_count);
}

static void *replay_create(obs_data_t *settings, obs_output_t *output)
{
	UNUSED_PARAMETER(settings);
	struct ffmpeg_muxer *stream = bzalloc(sizeof(*stream));
	stream->output = output;

	if (pthread_mutex_init(&stream->replay_mutex, NULL) != 0) {
		bfree(stream);
		return NULL;
	}
	stream->replay_mutex_initialized = true;

	if (pthread_cond_init(&stream->replay_cond, NULL) != 0) {
		pthread_mutex_destroy(&stream->replay_mutex);
		stream->replay_mutex_initialized = false;
		bfree(stream);
		return NULL;
	}
	stream->replay_cond_initialized = true;

	if (pthread_mutex_init(&stream->save_mutex, NULL) != 0) {
		pthread_cond_destroy(&stream->replay_cond);
		stream->replay_cond_initialized = false;
		pthread_mutex_destroy(&stream->replay_mutex);
		stream->replay_mutex_initialized = false;
		bfree(stream);
		return NULL;
	}
	stream->save_mutex_initialized = true;

	stream->replay_cache = replay_buffer_cache_create(0);
	if (!stream->replay_cache) {
		pthread_mutex_destroy(&stream->save_mutex);
		pthread_cond_destroy(&stream->replay_cond);
		stream->replay_cond_initialized = false;
		pthread_mutex_destroy(&stream->replay_mutex);
		bfree(stream);
		return NULL;
	}

	os_atomic_set_long(&stream->export_state, REPLAY_EXPORT_IDLE);
	os_atomic_set_long(&stream->export_error, REPLAY_EXPORT_ERR_NONE);

	proc_handler_t *ph = obs_output_get_proc_handler(output);
	proc_handler_add(ph, "void " REPLAY_PROC_SAVE "()", save_replay_proc, stream);
	proc_handler_add(ph, "void " REPLAY_PROC_GET_LAST_REPLAY "(out string path)", get_last_replay, stream);
	proc_handler_add(ph,
			 "void " REPLAY_PROC_GET_INFO
			 "(out int start_time_usec, out int end_time_usec, out int keyframe_count, "
			 "out int max_time_usec, out int packet_count, out int bytes, "
			 "out int dropped_packets, out int dropped_bytes, out int dropped_keyframes, "
			 "out int push_failures)",
			 get_replay_info, stream);

	proc_handler_add(ph,
			 "void " REPLAY_PROC_FIND_KEYFRAME
			 "(int time_usec, out int ordinal, out int dts_usec, out int duration_usec)",
			 find_replay_keyframe, stream);
	proc_handler_add(ph,
			 "void " REPLAY_PROC_FIND_PREV_KEYFRAME
			 "(int time_usec, out int ordinal, out int dts_usec, out int duration_usec)",
			 find_prev_replay_keyframe, stream);
	proc_handler_add(ph,
			 "void " REPLAY_PROC_FIND_NEXT_KEYFRAME
			 "(int time_usec, out int ordinal, out int dts_usec, out int duration_usec)",
			 find_next_replay_keyframe, stream);
	proc_handler_add(ph, "void " REPLAY_PROC_REQUEST_FULL_FRAME "(int time_usec, int request_id, out int accepted)",
			 request_replay_full_frame, stream);
	proc_handler_add(ph,
			 "void " REPLAY_PROC_COPY_FULL_FRAME
			 "(int request_id, int capacity, in ptr dst, out int status, out int width, "
			 "out int height, out int size)",
			 copy_replay_full_frame, stream);

	proc_handler_add(ph,
			 "void " REPLAY_PROC_EXPORT_SELECTION
			 "(int start_usec, int end_usec, out int result, out int actual_start_usec, "
			 "out int actual_end_usec)",
			 export_replay_selection, stream);
	proc_handler_add(ph,
			 "void " REPLAY_PROC_EXPORT_SELECTIONS
			 "(int count, in ptr ranges, int mode, out int result, out int actual_count)",
			 export_replay_selections, stream);
	proc_handler_add(ph, "void " REPLAY_PROC_GET_EXPORT_STATUS "(out int state, out int error)",
			 get_replay_export_status, stream);
	proc_handler_add(ph, "void " REPLAY_PROC_SET_LIMITS "(int max_time_sec)", set_replay_limits, stream);

	proc_handler_add(ph, "void " REPLAY_PROC_PLAYER_START "(int time_usec, out int accepted)",
			 start_replay_playback, stream);
	proc_handler_add(ph, "void " REPLAY_PROC_PLAYER_STOP "()", stop_replay_playback, stream);
	proc_handler_add(ph,
			 "void " REPLAY_PROC_PLAYER_NEXT_FRAME
			 "(int capacity, in ptr dst, int target_usec, out int status, out int width, out int height, "
			 "out int size, out int dts_usec)",
			 next_replay_playback_frame, stream);

	signal_handler_t *sh = obs_output_get_signal_handler(output);
	signal_handler_add(sh, "void saved()");
	signal_handler_add(sh, "void saving(ptr output)");

	return stream;
}

static void replay_destroy(void *data)
{
	ffmpeg_mux_destroy(data);
}

static bool replay_start(void *data)
{
	struct ffmpeg_muxer *stream = data;

	if (!obs_output_can_begin_data_capture(stream->output, 0)) {
		return false;
	}
	if (!obs_output_initialize_encoders(stream->output, 0)) {
		return false;
	}

	obs_data_t *s = obs_output_get_settings(stream->output);
	stream->max_time = obs_data_get_int(s, "max_time_sec") * 1000000LL;
	obs_data_release(s);

	pthread_mutex_lock(&stream->replay_mutex);

	/* Stopping released the whole cache; a new session starts from a fresh
	 * one. */
	if (!stream->replay_cache) {
		stream->replay_cache = replay_buffer_cache_create(0);
	}
	if (!stream->replay_cache) {
		pthread_mutex_unlock(&stream->replay_mutex);
		return false;
	}

	replay_buffer_cache_set_limits(stream->replay_cache, stream->max_time);
	replay_buffer_player_destroy(stream->player);
	replay_buffer_frame_decoder_destroy(stream->frame_decoder);
	stream->frame_decoder =
		replay_buffer_frame_decoder_create(obs_output_get_video_encoder(stream->output), stream->replay_cache);
	stream->player =
		replay_buffer_player_create(obs_output_get_video_encoder(stream->output), stream->replay_cache);
	pthread_mutex_unlock(&stream->replay_mutex);

	os_atomic_set_bool(&stream->active, true);
	os_atomic_set_bool(&stream->capturing, true);
	stream->total_bytes = 0;
	obs_output_begin_data_capture(stream->output, 0);

	return true;
}

/* Rebases one packet so the first video/audio packet lands at base_offset_usec
 * on the output timeline. For a single export base_offset_usec is 0; when
 * selections are merged every range after the first is shifted by the total
 * duration of the ranges before it, which concatenates them without gaps. */
static void insert_packet(mux_packets_t *packets, struct encoder_packet *packet, int64_t video_offset,
			  int64_t *audio_offsets, int64_t video_pts_offset, int64_t *audio_dts_offsets,
			  int64_t base_offset_usec)
{
	struct encoder_packet pkt;
	size_t idx;
	int64_t raw_base = 0;

	obs_encoder_packet_ref(&pkt, packet);

	if (pkt.timebase_den > 0) {
		raw_base = base_offset_usec * (int64_t)pkt.timebase_den / 1000000;
	}

	if (pkt.type == OBS_ENCODER_VIDEO) {
		pkt.dts_usec -= video_offset;
		pkt.dts -= video_pts_offset;
		pkt.pts -= video_pts_offset;
	} else {
		pkt.dts_usec -= audio_offsets[pkt.track_idx];
		pkt.dts -= audio_dts_offsets[pkt.track_idx];
		pkt.pts -= audio_dts_offsets[pkt.track_idx];
	}

	pkt.dts_usec += base_offset_usec;
	pkt.dts += raw_base;
	pkt.pts += raw_base;

	for (idx = packets->num; idx > 0; idx--) {
		struct encoder_packet *p = packets->array + (idx - 1);
		if (p->dts_usec < pkt.dts_usec) {
			break;
		}
	}

	da_insert(*packets, idx, &pkt);
}

/* Applies a plan entry to a reference of the source packet and inserts it in
 * dts_usec order, so a merged export keeps landing packets interleaved with the
 * ones already prepared. */
static void insert_prepared_packet(mux_packets_t *packets, struct encoder_packet *source,
				   const struct replay_core_prepared_packet *prepared)
{
	struct encoder_packet pkt;

	obs_encoder_packet_ref(&pkt, source);
	pkt.dts_usec = (int64_t)prepared->dts_usec;
	pkt.dts = (int64_t)prepared->dts;
	pkt.pts = (int64_t)prepared->pts;

	size_t idx;
	for (idx = packets->num; idx > 0; idx--) {
		if (packets->array[idx - 1].dts_usec < pkt.dts_usec) {
			break;
		}
	}

	da_insert(*packets, idx, &pkt);
}

/* Orders the snapshot through the Go core. Returns false when the core is
 * missing or rejected the request, so the caller can fall back to the C
 * reordering below. */
static bool replay_prepare_packets_from_core(struct ffmpeg_muxer *stream, replay_buffer_snapshot_t *snapshot,
					    size_t num_packets, int64_t base_offset_usec)
{
	if (!replay_core_available() || num_packets == 0) {
		return false;
	}

	struct replay_core_packet_meta *metas = bmalloc(sizeof(*metas) * num_packets);
	if (!metas) {
		return false;
	}

	for (size_t i = 0; i < num_packets; i++) {
		struct encoder_packet *pkt = replay_buffer_snapshot_get_packet(snapshot, i);

		metas[i].dts_usec = pkt->dts_usec;
		metas[i].dts = pkt->dts;
		metas[i].pts = pkt->pts;
		metas[i].timebase_den = pkt->timebase_den;
		metas[i].packet_type = (int32_t)pkt->type;
		metas[i].track_idx = (uint32_t)pkt->track_idx;
	}

	size_t planned = 0;
	struct replay_core_prepared_packet *plan =
		replay_core_plan_packets(metas, num_packets, base_offset_usec, &planned);
	bfree(metas);

	if (!plan || planned != num_packets) {
		replay_core_free_prepared(plan);
		return false;
	}

	for (size_t i = 0; i < planned; i++) {
		const int32_t source = plan[i].source_index;
		if (source < 0 || (size_t)source >= num_packets) {
			continue;
		}

		insert_prepared_packet(&stream->mux_packets,
				       replay_buffer_snapshot_get_packet(snapshot, (size_t)source), &plan[i]);
	}

	replay_core_free_prepared(plan);
	return true;
}

static void replay_free_mux_packets(struct ffmpeg_muxer *stream)
{
	for (size_t i = 0; i < stream->mux_packets.num; i++) {
		obs_encoder_packet_release(&stream->mux_packets.array[i]);
	}
	da_free(stream->mux_packets);
}

/* Releases the snapshots and file jobs of a multi-selection export. da_free()
 * leaves empty arrays behind, so this is safe to call before a new export and
 * once more from the mux thread when it is done. */
static void replay_clear_export_jobs(struct ffmpeg_muxer *stream)
{
	for (size_t i = 0; i < stream->export_jobs.num; i++) {
		dstr_free(&stream->export_jobs.array[i].final_path);
		dstr_free(&stream->export_jobs.array[i].temp_path);
	}
	da_free(stream->export_jobs);

	for (size_t i = 0; i < stream->export_snapshots.num; i++) {
		replay_buffer_snapshot_release(stream->export_snapshots.array[i]);
	}
	da_free(stream->export_snapshots);
}

static void replay_make_temp_path(const char *final_path, struct dstr *temp_path)
{
	const char *slash = strrchr(final_path, '/');
	const char *dot = strrchr(final_path, '.');

	dstr_copy(temp_path, final_path);
	/* Keep the original extension so the ffmpeg helper can still infer the
	 * container from the path. */
	if (dot && (!slash || dot > slash)) {
		dstr_insert(temp_path, (size_t)(dot - final_path), ".part");
	} else {
		dstr_cat(temp_path, ".part");
	}
}

/* Writes the packets already prepared in stream->mux_packets to a helper
 * process and moves the finished temporary file into place. Used by the
 * multi-selection export, which reuses the packet list once per file. */
static bool replay_write_packet_list(struct ffmpeg_muxer *stream, const char *temp_path, const char *final_path)
{
	bool error = false;

	start_pipe(stream, temp_path);

	if (!stream->pipe) {
		warn("Failed to create process pipe");
		return false;
	}

	if (!send_headers(stream)) {
		warn("Could not write headers for file '%s'", temp_path);
		error = true;
	} else {
		/* Advance the export watermark at most every 100 ms; taking the cache
		 * lock per packet would cost more than the protection is worth. */
		bool have_pin_progress = false;
		int64_t pin_progress_reported = 0;

		for (size_t i = 0; i < stream->mux_packets.num; i++) {
			struct encoder_packet *pkt = &stream->mux_packets.array[i];
			if (!write_packet(stream, pkt)) {
				warn("Could not write packet for file '%s'", temp_path);
				error = true;
				break;
			}

			if (!have_pin_progress || pkt->dts_usec - pin_progress_reported >= 100000) {
				pin_progress_reported = pkt->dts_usec;
				have_pin_progress = true;
				pthread_mutex_lock(&stream->replay_mutex);
				replay_buffer_cache_set_pin_progress(stream->replay_cache, pkt->dts_usec);
				pthread_mutex_unlock(&stream->replay_mutex);
			}
		}
	}

	const int exit_code = os_process_pipe_destroy(stream->pipe);
	stream->pipe = NULL;
	if (exit_code != 0) {
		warn("Replay selection muxer exited with code %d", exit_code);
		error = true;
	}

	if (!error) {
		if (os_rename(temp_path, final_path) != 0) {
			warn("Failed to rename '%s' to '%s'", temp_path, final_path);
			error = true;
		}
	}

	/* Never leave a partial file behind. */
	if (error) {
		os_unlink(temp_path);
	}

	return !error;
}

/* Runs a multi-selection export: either one file per range or a single file
 * with the ranges concatenated in the order they were supplied. */
static bool replay_mux_multi(struct ffmpeg_muxer *stream)
{
	bool ok = true;

	if (stream->export_merge) {
		replay_free_mux_packets(stream);

		int64_t base_offset_usec = 0;
		for (size_t i = 0; i < stream->export_snapshots.num; i++) {
			replay_buffer_snapshot_t *snapshot = stream->export_snapshots.array[i];
			struct replay_export_job *job = &stream->export_jobs.array[i];

			replay_prepare_packets(stream, snapshot, base_offset_usec);
			base_offset_usec += job->end_usec - job->start_usec;
		}

		if (stream->export_jobs.num == 0 || stream->mux_packets.num == 0) {
			ok = false;
		} else {
			struct replay_export_job *job = &stream->export_jobs.array[0];
			ok = replay_write_packet_list(stream, job->temp_path.array, job->final_path.array);
			if (ok) {
				info("Wrote merged replay selections to '%s'", job->final_path.array);
			}
		}
	} else {
		for (size_t i = 0; i < stream->export_snapshots.num; i++) {
			replay_buffer_snapshot_t *snapshot = stream->export_snapshots.array[i];
			struct replay_export_job *job = &stream->export_jobs.array[i];

			replay_free_mux_packets(stream);
			replay_prepare_packets(stream, snapshot, 0);

			if (stream->mux_packets.num == 0 ||
			    !replay_write_packet_list(stream, job->temp_path.array, job->final_path.array)) {
				ok = false;
				break;
			}

			info("Wrote replay selection %zu to '%s'", i + 1, job->final_path.array);
		}
	}

	replay_free_mux_packets(stream);
	return ok;
}

static void *replay_mux_thread(void *data)
{
	struct ffmpeg_muxer *stream = data;

	stream->replay_mux = true;

	if (stream->export_multi) {
		const bool ok = replay_mux_multi(stream);

		/* Publish completion before releasing the snapshots: the UI only reads
		 * the final paths while the job list is still alive. */
		os_atomic_set_bool(&stream->muxing, false);
		stream->replay_mux = false;
		stream->export_multi = false;
		stream->selection_export = false;

		os_atomic_set_long(&stream->export_error, ok ? REPLAY_EXPORT_ERR_NONE : REPLAY_EXPORT_ERR_WRITE);
		os_atomic_set_long(&stream->export_state, ok ? REPLAY_EXPORT_DONE : REPLAY_EXPORT_FAILED);
		pthread_mutex_lock(&stream->replay_mutex);
		replay_buffer_cache_clear_pin(stream->replay_cache);
		pthread_mutex_unlock(&stream->replay_mutex);
		replay_clear_export_jobs(stream);
		return NULL;
	}

	const bool selection_export = stream->selection_export;
	bool error = false;

	/* This thread owns its own helper process: write failures are reported
	 * through the mux result and must not deactivate the replay. */
	stream->replay_mux = true;

	start_pipe(stream, stream->path.array);

	if (!stream->pipe) {
		warn("Failed to create process pipe");
		error = true;
		goto finish;
	}

	if (!send_headers(stream)) {
		warn("Could not write headers for file '%s'", stream->path.array);
		error = true;
		goto finish;
	}

	/* Publishing the watermark for every packet would take the cache lock at
	 * packet rate; one update per 100 ms is far inside one GOP and enough for
	 * eviction to keep up with the writer. */
	bool have_pin_progress = false;
	int64_t pin_progress_reported = 0;

	for (size_t i = 0; i < stream->mux_packets.num; i++) {
		struct encoder_packet *pkt = &stream->mux_packets.array[i];
		if (!write_packet(stream, pkt)) {
			warn("Could not write packet for file '%s'", stream->path.array);
			error = true;
			goto finish;
		}

		if (selection_export && (!have_pin_progress || pkt->dts_usec - pin_progress_reported >= 100000)) {
			pin_progress_reported = pkt->dts_usec;
			have_pin_progress = true;
			pthread_mutex_lock(&stream->replay_mutex);
			replay_buffer_cache_set_pin_progress(stream->replay_cache, pkt->dts_usec);
			pthread_mutex_unlock(&stream->replay_mutex);
		}
	}

finish: {
	/* The muxer exit code is only available after the pipe is closed, so
		 * check it before renaming the temporary file into place. Whole-buffer
		 * saves keep their existing behaviour and ignore the exit code. */
	const int exit_code = os_process_pipe_destroy(stream->pipe);
	stream->pipe = NULL;
	if (selection_export && exit_code != 0) {
		warn("Replay selection muxer exited with code %d", exit_code);
		error = true;
	}
}

	for (size_t i = 0; i < stream->mux_packets.num; i++) {
		obs_encoder_packet_release(&stream->mux_packets.array[i]);
	}
	da_free(stream->mux_packets);

	if (selection_export) {
		if (!error) {
			if (os_rename(stream->path.array, stream->selection_path.array) != 0) {
				warn("Failed to rename '%s' to '%s'", stream->path.array, stream->selection_path.array);
				error = true;
			} else {
				dstr_copy(&stream->path, stream->selection_path.array);
				info("Wrote replay selection to '%s'", stream->path.array);
			}
		}

		/* Never leave a partial file behind, neither the temporary one nor
		 * an unusable renamed result. */
		if (error) {
			os_unlink(stream->path.array);
		}

		stream->selection_export = false;
	} else if (!error) {
		info("Wrote replay to '%s'", stream->path.array);
	}

	/* muxing must be cleared before signalling: get_last_replay only returns
	 * the path when no mux is in flight. The export result is published after
	 * that, so a reader that observes DONE also observes the final path. */
	os_atomic_set_bool(&stream->muxing, false);
	stream->replay_mux = false;

	if (selection_export) {
		os_atomic_set_long(&stream->export_error, error ? REPLAY_EXPORT_ERR_WRITE : REPLAY_EXPORT_ERR_NONE);
		os_atomic_set_long(&stream->export_state, error ? REPLAY_EXPORT_FAILED : REPLAY_EXPORT_DONE);
		/* The export is over, whether it succeeded or not: everything that was
		 * protected can now be retired by the normal rules. This is the backend
		 * completion, not the UI watchdog. */
		pthread_mutex_lock(&stream->replay_mutex);
		replay_buffer_cache_clear_pin(stream->replay_cache);
		pthread_mutex_unlock(&stream->replay_mutex);
	}

	/* Only a whole-buffer save is a "replay saved": the frontend answers that
	 * signal with a status bar message, AutoRemux and a frontend event, while a
	 * selection export reports its own result. */
	if (!error && !selection_export) {
		calldata_t cd = {0};
		signal_handler_t *sh = obs_output_get_signal_handler(stream->output);
		signal_handler_signal(sh, "saved", &cd);
	}

	return NULL;
}

/* Serializes whole-buffer saves and selection exports. Only the start is
 * guarded: the mux thread runs without the lock and muxing keeps the other
 * path out while it writes. Called from the output thread (save) and from the
 * UI thread (export); never blocks on a running mux. */
static bool replay_begin_mux(struct ffmpeg_muxer *stream)
{
	bool started = false;

	pthread_mutex_lock(&stream->save_mutex);

	if (!os_atomic_load_bool(&stream->muxing)) {
		if (stream->mux_thread_joinable) {
			pthread_join(stream->mux_thread, NULL);
			stream->mux_thread_joinable = false;
		}

		os_atomic_set_bool(&stream->muxing, true);
		started = true;
	}

	pthread_mutex_unlock(&stream->save_mutex);
	return started;
}

static void replay_prepare_packets(struct ffmpeg_muxer *stream, replay_buffer_snapshot_t *snapshot,
				   int64_t base_offset_usec)
{
	const size_t num_packets = replay_buffer_snapshot_get_packet_count(snapshot);

	da_reserve(stream->mux_packets, stream->mux_packets.num + num_packets);

	if (replay_prepare_packets_from_core(stream, snapshot, num_packets, base_offset_usec)) {
		return;
	}

	/* ---------------------------- */
	/* reorder packets */

	bool found_video = false;
	bool found_audio[MAX_AUDIO_MIXES] = {0};
	int64_t video_offset = 0;
	int64_t video_pts_offset = 0;
	int64_t audio_offsets[MAX_AUDIO_MIXES] = {0};
	int64_t audio_dts_offsets[MAX_AUDIO_MIXES] = {0};

	for (size_t i = 0; i < num_packets; i++) {
		struct encoder_packet *pkt = replay_buffer_snapshot_get_packet(snapshot, i);

		if (pkt->type == OBS_ENCODER_VIDEO) {
			if (!found_video) {
				video_pts_offset = pkt->pts;
				video_offset = video_pts_offset * 1000000 / pkt->timebase_den;
				found_video = true;
			}
		} else {
			if (!found_audio[pkt->track_idx]) {
				found_audio[pkt->track_idx] = true;
				audio_offsets[pkt->track_idx] = pkt->dts_usec;
				audio_dts_offsets[pkt->track_idx] = pkt->dts;
			}
		}

		insert_packet(&stream->mux_packets, pkt, video_offset, audio_offsets, video_pts_offset,
			      audio_dts_offsets, base_offset_usec);
	}
}

static bool replay_save(struct ffmpeg_muxer *stream)
{
	if (!replay_begin_mux(stream)) {
		return false;
	}

	/* Taken under the replay lock so a stop cannot destroy the cache while the
	 * snapshot is being built. */
	pthread_mutex_lock(&stream->replay_mutex);
	replay_buffer_snapshot_t *snapshot = replay_buffer_cache_create_snapshot(stream->replay_cache);
	pthread_mutex_unlock(&stream->replay_mutex);

	if (!snapshot) {
		warn("Failed to create replay snapshot");
		os_atomic_set_bool(&stream->muxing, false);
		return false;
	}

	stream->selection_export = false;
	replay_prepare_packets(stream, snapshot, 0);
	replay_buffer_snapshot_release(snapshot);

	calldata_t cd = {0};
	calldata_set_ptr(&cd, "output", stream->output);
	signal_handler_t *sh = obs_output_get_signal_handler(stream->output);
	signal_handler_signal(sh, "saving", &cd);
	calldata_free(&cd);

	generate_filename(stream, &stream->path, true, NULL);

	stream->mux_thread_joinable = pthread_create(&stream->mux_thread, NULL, replay_mux_thread, stream) == 0;
	if (!stream->mux_thread_joinable) {
		warn("Failed to create muxer thread");
		replay_free_mux_packets(stream);
		os_atomic_set_bool(&stream->muxing, false);
		return false;
	}

	return true;
}

static void deactivate_replay_buffer(struct ffmpeg_muxer *stream, int code)
{
	if (code) {
		obs_output_signal_stop(stream->output, code);
	} else if (stopping(stream)) {
		obs_output_end_data_capture(stream->output);
	}

	os_atomic_set_bool(&stream->active, false);
	os_atomic_set_bool(&stream->sent_headers, false);
	os_atomic_set_bool(&stream->stopping, false);
	replay_retire_buffer(stream);
}

static void replay_data_process(struct ffmpeg_muxer *stream, struct encoder_packet *packet);

/* Marks the callback as in flight so ffmpeg_mux_destroy() can wait for it.
 * Returns false when the output is already shutting down. */
static bool replay_callback_enter(struct ffmpeg_muxer *stream)
{
	if (!stream->replay_mutex_initialized) {
		return active(stream);
	}

	pthread_mutex_lock(&stream->replay_mutex);
	const bool ok = active(stream) && !stream->replay_shutdown;
	if (ok) {
		stream->replay_callbacks++;
	}
	pthread_mutex_unlock(&stream->replay_mutex);
	return ok;
}

static void replay_callback_leave(struct ffmpeg_muxer *stream)
{
	if (!stream->replay_mutex_initialized) {
		return;
	}

	pthread_mutex_lock(&stream->replay_mutex);
	stream->replay_callbacks--;
	if (stream->replay_cond_initialized) {
		pthread_cond_signal(&stream->replay_cond);
	}
	pthread_mutex_unlock(&stream->replay_mutex);
}

static void replay_data(void *data, struct encoder_packet *packet)
{
	struct ffmpeg_muxer *stream = data;

	if (!active(stream)) {
		return;
	}

	if (!replay_callback_enter(stream)) {
		return;
	}

	replay_data_process(stream, packet);

	replay_callback_leave(stream);
}

static void replay_data_process(struct ffmpeg_muxer *stream, struct encoder_packet *packet)
{

	/* encoder failure */
	if (!packet) {
		deactivate_replay_buffer(stream, OBS_OUTPUT_ENCODE_ERROR);
		return;
	}

	if (stopping(stream)) {
		if (packet->sys_dts_usec >= stream->stop_ts) {
			deactivate_replay_buffer(stream, 0);
			return;
		}
	}

	/* Resolve the cache under the replay lock: a stop detaches and destroys it
	 * under the same lock, so a packet can never reach a freed cache. */
	pthread_mutex_lock(&stream->replay_mutex);
	replay_buffer_cache_push(stream->replay_cache, packet);
	pthread_mutex_unlock(&stream->replay_mutex);

	if (stream->save_ts && packet->sys_dts_usec >= stream->save_ts) {
		if (os_atomic_load_bool(&stream->muxing)) {
			return;
		}

		/* A selection export may have started between the check above and
		 * here; keep save_ts so the save is retried on the next packet
		 * instead of blocking the output thread. */
		if (replay_save(stream)) {
			stream->save_ts = 0;
		}
	}
}

static void replay_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "max_time_sec", 15);
	obs_data_set_default_string(s, "format", "%CCYY-%MM-%DD %hh-%mm-%ss");
	obs_data_set_default_string(s, "extension", "mp4");
	obs_data_set_default_bool(s, "allow_spaces", true);
}

struct obs_output_info obs_replay_pro_output = {
	.id = "obs_replay_pro",
	.flags = OBS_OUTPUT_AV | OBS_OUTPUT_ENCODED | OBS_OUTPUT_MULTI_TRACK | OBS_OUTPUT_CAN_PAUSE,
	.get_name = replay_getname,
	.create = replay_create,
	.destroy = replay_destroy,
	.start = replay_start,
	.stop = ffmpeg_mux_stop,
	.encoded_packet = replay_data,
	.get_total_bytes = ffmpeg_mux_total_bytes,
	.get_defaults = replay_defaults,
};
