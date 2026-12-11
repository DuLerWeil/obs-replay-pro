package exportplan

import (
	"reflect"
	"testing"
)

func videoPacket(dtsUsec, dts, pts, timebaseDen int64) Packet {
	return Packet{Type: TypeVideo, DtsUsec: dtsUsec, Dts: dts, Pts: pts, TimebaseDen: timebaseDen}
}

func audioPacket(track uint32, dtsUsec, dts, pts, timebaseDen int64) Packet {
	return Packet{Type: TypeAudio, TrackIdx: track, DtsUsec: dtsUsec, Dts: dts, Pts: pts, TimebaseDen: timebaseDen}
}

func TestPlanRebasesEachTrackAndInterleavesByDts(t *testing.T) {
	packets := []Packet{
		videoPacket(1_000_000, 90_000, 90_000, 90_000),
		audioPacket(0, 980_000, 47_040, 47_040, 48_000),
		videoPacket(1_033_333, 93_000, 93_000, 90_000),
		audioPacket(0, 1_000_000, 48_000, 48_000, 48_000),
		audioPacket(1, 990_000, 47_520, 47_520, 48_000),
	}

	got := Plan(packets, 0)

	// The first packet of each track becomes that track's origin, so three
	// packets land on zero. The later prepared one goes in front, matching the
	// backward insertion scan of the reference implementation.
	want := []Prepared{
		{SourceIndex: 4, DtsUsec: 0, Dts: 0, Pts: 0},
		{SourceIndex: 1, DtsUsec: 0, Dts: 0, Pts: 0},
		{SourceIndex: 0, DtsUsec: 0, Dts: 0, Pts: 0},
		{SourceIndex: 3, DtsUsec: 20_000, Dts: 960, Pts: 960},
		{SourceIndex: 2, DtsUsec: 33_333, Dts: 3_000, Pts: 3_000},
	}

	if !reflect.DeepEqual(got, want) {
		t.Fatalf("Plan mismatch\n got: %+v\nwant: %+v", got, want)
	}
}

func TestPlanAppliesMergeOffsetInEachTimebase(t *testing.T) {
	packets := []Packet{
		videoPacket(4_000_000, 360_000, 360_000, 90_000),
		audioPacket(0, 3_980_000, 191_040, 191_040, 48_000),
	}

	got := Plan(packets, 2_500_000)

	want := []Prepared{
		// audio: (3_980_000-3_980_000)+2_500_000, dts 0 + 2_500_000*48_000/1e6
		{SourceIndex: 1, DtsUsec: 2_500_000, Dts: 120_000, Pts: 120_000},
		// video: (4_000_000-4_000_000)+2_500_000, dts 0 + 2_500_000*90_000/1e6
		{SourceIndex: 0, DtsUsec: 2_500_000, Dts: 225_000, Pts: 225_000},
	}

	if !reflect.DeepEqual(got, want) {
		t.Fatalf("Plan mismatch\n got: %+v\nwant: %+v", got, want)
	}
}

func TestPlanWithoutVideoUsesAudioOriginOnly(t *testing.T) {
	packets := []Packet{
		audioPacket(0, 5_000, 240, 240, 48_000),
		audioPacket(0, 7_000, 336, 336, 48_000),
	}

	got := Plan(packets, 0)

	want := []Prepared{
		{SourceIndex: 0, DtsUsec: 0, Dts: 0, Pts: 0},
		{SourceIndex: 1, DtsUsec: 2_000, Dts: 96, Pts: 96},
	}

	if !reflect.DeepEqual(got, want) {
		t.Fatalf("Plan mismatch\n got: %+v\nwant: %+v", got, want)
	}
}

func TestPlanTruncatesMergeOffsetLikeIntegerDivision(t *testing.T) {
	packets := []Packet{audioPacket(0, 0, 0, 0, 48_000)}

	got := Plan(packets, 1)

	// 1 * 48000 / 1000000 truncates to zero.
	want := []Prepared{{SourceIndex: 0, DtsUsec: 1, Dts: 0, Pts: 0}}

	if !reflect.DeepEqual(got, want) {
		t.Fatalf("Plan mismatch\n got: %+v\nwant: %+v", got, want)
	}
}

func TestPlanIgnoresUntrackedAudioOffset(t *testing.T) {
	packets := []Packet{audioPacket(200, 9_000, 9_000, 9_000, 48_000)}

	got := Plan(packets, 0)

	want := []Prepared{{SourceIndex: 0, DtsUsec: 9_000, Dts: 9_000, Pts: 9_000}}

	if !reflect.DeepEqual(got, want) {
		t.Fatalf("Plan mismatch\n got: %+v\nwant: %+v", got, want)
	}
}

func TestPlanEmpty(t *testing.T) {
	if got := Plan(nil, 1_000_000); got != nil {
		t.Fatalf("Plan(nil) = %+v, want nil", got)
	}
}
