package muxargs

import (
	"reflect"
	"testing"
)

func TestBuildFullRequest(t *testing.T) {
	video := &Video{
		Codec:          "h264_texture_amf",
		Bitrate:        20000,
		Width:          1920,
		Height:         1080,
		ColorPrimaries: 1,
		ColorTRC:       1,
		ColorSpace:     1,
		ColorRange:     1,
		ChromaLocation: 0,
		MaxLuminance:   0,
		FPSNum:         60,
		FPSDen:         1,
		CodecTag:       0,
	}
	request := Request{
		Path:          "D:/captures/Replay.mkv",
		StreamKey:     "key",
		MuxerSettings: "frag_keyframe=1",
		Video:         video,
		Audio: []Audio{
			{Codec: "aac", Name: "Track 1", Bitrate: 160, SampleRate: 48000, FrameSize: 1024, PrimingSamples: 1024, Channels: 2},
			{Codec: "aac", Name: "Track 2", Bitrate: 128, SampleRate: 44100, FrameSize: 1024, PrimingSamples: 1024, Channels: 2},
		},
	}

	args, err := Build(request)
	if err != nil {
		t.Fatalf("Build returned error: %v", err)
	}

	want := []string{
		"D:/captures/Replay.mkv",
		"1",
		"2",
		"h264_texture_amf", "20000", "1920", "1080", "1", "1", "1", "1", "0", "0", "60", "1", "0",
		"aac",
		"Track 1", "160", "48000", "1024", "1024", "2",
		"Track 2", "128", "44100", "1024", "1024", "2",
		"key",
		"frag_keyframe=1",
	}

	if !reflect.DeepEqual(args, want) {
		t.Fatalf("unexpected arguments\n got: %q\nwant: %q", args, want)
	}
}

func TestBuildWithoutTracks(t *testing.T) {
	args, err := Build(Request{Path: "replay.mkv"})
	if err != nil {
		t.Fatalf("Build returned error: %v", err)
	}

	want := []string{"replay.mkv", "0", "0", "", ""}
	if !reflect.DeepEqual(args, want) {
		t.Fatalf("unexpected arguments\n got: %q\nwant: %q", args, want)
	}
}

func TestBuildRejectsInvalidRequest(t *testing.T) {
	if _, err := Build(Request{}); err == nil {
		t.Fatal("expected an error for an empty path")
	}

	request := Request{Path: "replay.mkv"}
	for i := 0; i <= MaxAudioTracks; i++ {
		request.Audio = append(request.Audio, Audio{})
	}
	if _, err := Build(request); err == nil {
		t.Fatal("expected an error for too many audio tracks")
	}
}

func TestEncodeProducesNulSeparatedBuffer(t *testing.T) {
	encoded := Encode([]string{"a", "", "bc"})
	want := []byte{'a', 0, 0, 'b', 'c', 0}

	if !reflect.DeepEqual(encoded, want) {
		t.Fatalf("unexpected encoding\n got: %v\nwant: %v", encoded, want)
	}
}
