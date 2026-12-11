// Command obs-replay-core is the Go core of OBS Replay Pro.
//
// It is built as a C shared library (-buildmode=c-shared) and loaded on demand
// by src/core-bridge.c. The C/C++ side keeps everything that needs libobs or
// Qt; this side owns the replay logic that does not: the ffmpeg-mux command
// line, and (in later stages) the buffer index and export planning.
package main

/*
#include <stddef.h>
#include <stdlib.h>

// Keep these layouts in sync with src/core-bridge.h.
typedef struct replay_core_video_track {
	const char *codec;
	int bitrate;
	int width;
	int height;
	int color_primaries;
	int color_trc;
	int colorspace;
	int color_range;
	int chroma_location;
	int max_luminance;
	int fps_num;
	int fps_den;
	int codec_tag;
} replay_core_video_track;

typedef struct replay_core_audio_track {
	const char *codec;
	const char *name;
	int bitrate;
	int sample_rate;
	int frame_size;
	int priming_samples;
	int channels;
} replay_core_audio_track;

typedef struct replay_core_mux_request {
	const char *path;
	const char *stream_key;
	const char *muxer_settings;
	const replay_core_video_track *video;
	const replay_core_audio_track *audio;
	int audio_count;
} replay_core_mux_request;
*/
import "C"

import (
	"sync"
	"unsafe"

	"github.com/DuLerWeil/obs-replay-pro/core/internal/muxargs"
)

var (
	versionOnce sync.Once
	versionPtr  *C.char
)

//export replay_core_version
func replay_core_version() *C.char {
	versionOnce.Do(func() {
		versionPtr = C.CString(muxargs.Version)
	})
	return versionPtr
}

//export replay_core_build_mux_args
func replay_core_build_mux_args(request *C.replay_core_mux_request, outLen *C.size_t) *C.char {
	if request == nil || outLen == nil {
		return nil
	}
	*outLen = 0

	converted := muxargs.Request{
		Path:          C.GoString(request.path),
		StreamKey:     C.GoString(request.stream_key),
		MuxerSettings: C.GoString(request.muxer_settings),
	}

	if video := request.video; video != nil {
		converted.Video = &muxargs.Video{
			Codec:          C.GoString(video.codec),
			Bitrate:        int(video.bitrate),
			Width:          int(video.width),
			Height:         int(video.height),
			ColorPrimaries: int(video.color_primaries),
			ColorTRC:       int(video.color_trc),
			ColorSpace:     int(video.colorspace),
			ColorRange:     int(video.color_range),
			ChromaLocation: int(video.chroma_location),
			MaxLuminance:   int(video.max_luminance),
			FPSNum:         int(video.fps_num),
			FPSDen:         int(video.fps_den),
			CodecTag:       int(video.codec_tag),
		}
	}

	if count := int(request.audio_count); count > 0 && request.audio != nil {
		converted.Audio = make([]muxargs.Audio, count)
		for i, track := range unsafe.Slice(request.audio, count) {
			converted.Audio[i] = muxargs.Audio{
				Codec:          C.GoString(track.codec),
				Name:           C.GoString(track.name),
				Bitrate:        int(track.bitrate),
				SampleRate:     int(track.sample_rate),
				FrameSize:      int(track.frame_size),
				PrimingSamples: int(track.priming_samples),
				Channels:       int(track.channels),
			}
		}
	}

	args, err := muxargs.Build(converted)
	if err != nil {
		return nil
	}

	encoded := muxargs.Encode(args)
	buffer := C.malloc(C.size_t(len(encoded)))
	if buffer == nil {
		return nil
	}
	copy(unsafe.Slice((*byte)(buffer), len(encoded)), encoded)

	*outLen = C.size_t(len(encoded))
	return (*C.char)(buffer)
}

//export replay_core_free_args
func replay_core_free_args(args *C.char) {
	C.free(unsafe.Pointer(args))
}

func main() {}
