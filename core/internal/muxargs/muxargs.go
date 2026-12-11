// Package muxargs builds the argument list handed to the obs-ffmpeg-mux helper.
//
// The helper parses its arguments positionally (see plugins/obs-ffmpeg/
// ffmpeg-mux/ffmpeg-mux.c in obs-studio), so every field has to be emitted even
// when it is zero. Keeping the layout here means the C++/Qt shell only has to
// collect encoder settings.
package muxargs

import (
	"errors"
	"fmt"
	"strconv"
)

// Version is reported in the plugin log and by the bridge.
const Version = "0.3.0"

// MaxAudioTracks mirrors MAX_AUDIO_MIXES in libobs.
const MaxAudioTracks = 6

// Video carries the video encoder settings ffmpeg-mux expects.
type Video struct {
	Codec          string
	Bitrate        int
	Width          int
	Height         int
	ColorPrimaries int
	ColorTRC       int
	ColorSpace     int
	ColorRange     int
	ChromaLocation int
	MaxLuminance   int
	FPSNum         int
	FPSDen         int
	CodecTag       int
}

// Audio carries one audio track. Codec is only used for the first track, which
// ffmpeg-mux takes as the audio codec of the whole file; Name is the per-track
// argument the helper calls "audio track name".
type Audio struct {
	Codec          string
	Name           string
	Bitrate        int
	SampleRate     int
	FrameSize      int
	PrimingSamples int
	Channels       int
}

// Request is everything needed to describe one helper process invocation.
type Request struct {
	Path          string
	StreamKey     string
	MuxerSettings string
	Video         *Video
	Audio         []Audio
}

// Build returns the helper arguments in the order ffmpeg-mux reads them. The
// executable name is not included; the caller supplies argv[0].
func Build(request Request) ([]string, error) {
	if request.Path == "" {
		return nil, errors.New("muxargs: empty output path")
	}
	if len(request.Audio) > MaxAudioTracks {
		return nil, fmt.Errorf("muxargs: %d audio tracks, at most %d supported", len(request.Audio), MaxAudioTracks)
	}

	args := make([]string, 0, 20+len(request.Audio)*6)

	args = append(args, request.Path)
	args = append(args, boolArg(request.Video != nil))
	args = append(args, strconv.Itoa(len(request.Audio)))

	if video := request.Video; video != nil {
		args = append(args,
			video.Codec,
			strconv.Itoa(video.Bitrate),
			strconv.Itoa(video.Width),
			strconv.Itoa(video.Height),
			strconv.Itoa(video.ColorPrimaries),
			strconv.Itoa(video.ColorTRC),
			strconv.Itoa(video.ColorSpace),
			strconv.Itoa(video.ColorRange),
			strconv.Itoa(video.ChromaLocation),
			strconv.Itoa(video.MaxLuminance),
			strconv.Itoa(video.FPSNum),
			strconv.Itoa(video.FPSDen),
			strconv.Itoa(video.CodecTag),
		)
	}

	if len(request.Audio) > 0 {
		args = append(args, request.Audio[0].Codec)
		for _, track := range request.Audio {
			args = append(args,
				track.Name,
				strconv.Itoa(track.Bitrate),
				strconv.Itoa(track.SampleRate),
				strconv.Itoa(track.FrameSize),
				strconv.Itoa(track.PrimingSamples),
				strconv.Itoa(track.Channels),
			)
		}
	}

	args = append(args, request.StreamKey, request.MuxerSettings)
	return args, nil
}

// Encode turns the argument list into a NUL separated, NUL terminated buffer so
// it can cross the cgo boundary as a single pointer. Arguments cannot contain a
// NUL byte, so the receiver can walk the buffer with strlen.
func Encode(args []string) []byte {
	size := 0
	for _, arg := range args {
		size += len(arg) + 1
	}

	buffer := make([]byte, 0, size)
	for _, arg := range args {
		buffer = append(buffer, arg...)
		buffer = append(buffer, 0)
	}
	return buffer
}

func boolArg(value bool) string {
	if value {
		return "1"
	}
	return "0"
}
