package dockmodel

import (
	"testing"

	"github.com/DuLerWeil/obs-replay-pro/core/internal/timelinemodel"
)

type fakeTimeline struct {
	selections []timelinemodel.Selection
}

func (f *fakeTimeline) Selections() []timelinemodel.Selection { return f.selections }

func TestSyncBufferActivatesOnLiveEdge(t *testing.T) {
	model := New(nil)

	effects := model.SyncBuffer(true, 0, 0, 60000000)
	if !effects.Changed || !effects.RangeChanged || !effects.ResetZoom || !effects.ClearPreview {
		t.Fatalf("activation effects = %+v", effects)
	}
	if !effects.MaxDurationChanged || effects.MaxDuration != 60000000 {
		t.Fatalf("activation max duration = %+v", effects)
	}
	if !effects.StatusCleared {
		t.Fatal("activation should clear the export status")
	}

	snapshot := model.Snapshot()
	if !snapshot.BufferActive || !snapshot.FollowLive {
		t.Fatalf("snapshot = %+v", snapshot)
	}
	if snapshot.MaxDuration != 60000000 {
		t.Fatalf("max duration = %d", snapshot.MaxDuration)
	}
}

func TestSyncBufferFollowsLiveEdge(t *testing.T) {
	model := New(nil)
	model.SyncBuffer(true, 0, 0, 0)

	effects := model.SyncBuffer(true, 1000000, 4000000, 0)
	if !effects.RangeChanged || effects.RangeStart != 1000000 || effects.RangeEnd != 4000000 {
		t.Fatalf("range effects = %+v", effects)
	}
	if !effects.PlayheadChanged || effects.Playhead != 4000000 {
		t.Fatalf("playhead effects = %+v", effects)
	}
}

func TestSyncBufferClampsManualPlayhead(t *testing.T) {
	model := New(nil)
	model.SyncBuffer(true, 1000000, 2000000, 0)
	model.SeekTo(1200000, 0)

	effects := model.SyncBuffer(true, 1500000, 3000000, 0)
	if !effects.PlayheadChanged || effects.Playhead != 1500000 {
		t.Fatalf("clamp effects = %+v", effects)
	}

	if model.Snapshot().FollowLive {
		t.Fatal("a manual seek must stop following the live edge")
	}
}

func TestSyncBufferDropsRangeOnEmptyWindow(t *testing.T) {
	model := New(nil)
	model.SyncBuffer(true, 1000000, 4000000, 0)

	effects := model.SyncBuffer(true, 0, 0, 0)
	if !effects.RangeChanged || effects.RangeStart != 0 || effects.RangeEnd != 0 {
		t.Fatalf("empty window effects = %+v", effects)
	}
}

func TestSyncBufferDeactivationStopsPlayback(t *testing.T) {
	model := New(nil)
	model.SyncBuffer(true, 0, 10000000, 0)
	model.SeekTo(1000000, 0)
	model.TogglePlayback(0)
	model.PlaybackStarted(true, 0)

	effects := model.SyncBuffer(false, 0, 0, 0)
	if !effects.StopPlayer || effects.IntervalMs != IdleIntervalMs {
		t.Fatalf("deactivation effects = %+v", effects)
	}
	if !effects.ClearPreview || !effects.PlayheadChanged || effects.Playhead != 0 {
		t.Fatalf("deactivation state effects = %+v", effects)
	}
	if model.Snapshot().Playing {
		t.Fatal("playback should stop with the buffer")
	}
}

func TestSeekAndScrubThrottle(t *testing.T) {
	model := New(nil)
	model.SyncBuffer(true, 0, 10000000, 0)

	effects := model.SeekTo(3000000, 1000)
	if effects.Playhead != 3000000 || !effects.PreviewRequest || effects.PreviewUsec != 3000000 {
		t.Fatalf("seek effects = %+v", effects)
	}

	first := effects.PreviewRequestID

	effects = model.Scrub(3500000, 1050)
	if effects.PreviewRequest {
		t.Fatal("scrub must throttle within ScrubPreviewMs")
	}

	effects = model.Scrub(3600000, 1000+ScrubPreviewMs)
	if !effects.PreviewRequest || effects.PreviewRequestID != first+1 {
		t.Fatalf("scrub effects = %+v", effects)
	}
}

func TestTickPreviewIdleThrottle(t *testing.T) {
	model := New(nil)
	model.SyncBuffer(true, 0, 10000000, 0)

	effects := model.TickPreview(1000, true)
	if !effects.PreviewRequest || effects.PreviewUsec != 10000000 {
		t.Fatalf("first tick effects = %+v", effects)
	}

	if effects = model.TickPreview(1000+IdlePreviewMs-1, true); effects.PreviewRequest {
		t.Fatal("idle preview must wait IdlePreviewMs")
	}

	effects = model.TickPreview(1000+IdlePreviewMs, true)
	if !effects.PreviewRequest {
		t.Fatal("idle preview is due after IdlePreviewMs")
	}

	model.SetPreviewPending(true)
	if effects = model.TickPreview(1000+IdlePreviewMs*2, true); effects.PreviewRequest {
		t.Fatal("no new request while one is pending")
	}
}

func TestTickPreviewHiddenOrInactive(t *testing.T) {
	model := New(nil)
	model.SyncBuffer(true, 0, 10000000, 0)

	if effects := model.TickPreview(0, false); effects.PreviewRequest {
		t.Fatal("a hidden dock does not request previews")
	}

	model.SyncBuffer(false, 0, 0, 0)
	if effects := model.TickPreview(1000, true); effects.PreviewRequest {
		t.Fatal("an inactive buffer does not request previews")
	}
}

func TestPlaybackFlow(t *testing.T) {
	model := New(nil)
	model.SyncBuffer(true, 0, 10000000, 0)
	model.SeekTo(1000000, 0)

	effects := model.TogglePlayback(0)
	if !effects.PlayRequest || effects.PlayStartUsec != 1000000 {
		t.Fatalf("toggle effects = %+v", effects)
	}

	effects = model.PlaybackStarted(true, 0)
	if !effects.Changed || effects.IntervalMs != PlayIntervalMs {
		t.Fatalf("started effects = %+v", effects)
	}
	if !model.Snapshot().Playing {
		t.Fatal("playback should run")
	}

	if target := model.PlaybackTarget(2000000000); target != 3000000 {
		t.Fatalf("target = %d", target)
	}

	if effects = model.PlaybackFrame(0, PlaybackReady, 4000000, 3000000, 1920, 1080, 8294400); effects.FrameDue {
		t.Fatal("a frame ahead of the clock is not due")
	}

	effects = model.PlaybackFrame(0, PlaybackReady, 3000000, 3000000, 1920, 1080, 8294400)
	if !effects.FrameDue {
		t.Fatalf("frame effects = %+v", effects)
	}

	effects = model.PlaybackAdvanced(2000000)
	if !effects.PlayheadChanged || effects.Playhead != 2000000 {
		t.Fatalf("advanced effects = %+v", effects)
	}

	effects = model.PlaybackFrame(0, PlaybackReady, 10000000, 2000000, 1920, 1080, 8294400)
	if !effects.StopPlayer || !effects.PlayheadChanged || effects.Playhead != 10000000 {
		t.Fatalf("end effects = %+v", effects)
	}
	if model.Snapshot().Playing {
		t.Fatal("playback should stop at the buffer end")
	}
}

func TestPlaybackEndStatus(t *testing.T) {
	model := New(nil)
	model.SyncBuffer(true, 0, 10000000, 0)
	model.TogglePlayback(0)
	model.PlaybackStarted(true, 0)

	effects := model.PlaybackFrame(0, PlaybackEnd, 0, 0, 0, 0, 0)
	if !effects.StopPlayer || !effects.PreviewRequest || effects.PreviewUsec != 10000000 {
		t.Fatalf("end status effects = %+v", effects)
	}
}

func TestTogglePlaybackPauses(t *testing.T) {
	model := New(nil)
	model.SyncBuffer(true, 0, 10000000, 0)
	model.TogglePlayback(0)
	model.PlaybackStarted(true, 0)

	effects := model.TogglePlayback(500)
	if !effects.StopPlayer || effects.IntervalMs != IdleIntervalMs {
		t.Fatalf("pause effects = %+v", effects)
	}
	if !effects.PreviewRequest {
		t.Fatalf("pause should decode the current frame: %+v", effects)
	}
	if model.Snapshot().Playing {
		t.Fatal("playback should be paused")
	}
}

func TestTogglePlaybackIgnoresEmptyBuffer(t *testing.T) {
	model := New(nil)
	model.SyncBuffer(true, 0, 0, 0)

	if effects := model.TogglePlayback(0); effects.PlayRequest {
		t.Fatal("an empty buffer cannot play")
	}
}

func TestRowsOffsetByBufferStart(t *testing.T) {
	timeline := &fakeTimeline{selections: []timelinemodel.Selection{
		{StartUsec: 500000, EndUsec: 2000000},
		{StartUsec: 3000000, EndUsec: 4200000},
	}}
	model := New(timeline)
	model.SyncBuffer(true, 1000000, 5000000, 0)

	rows := model.Rows()
	if len(rows) != 2 {
		t.Fatalf("rows = %+v", rows)
	}
	if rows[0].StartUsec != 0 || rows[0].EndUsec != 1000000 || rows[0].SpanUsec != 1000000 {
		t.Fatalf("first row = %+v", rows[0])
	}
	if rows[1].StartUsec != 2000000 || rows[1].EndUsec != 3200000 || rows[1].Index != 1 {
		t.Fatalf("second row = %+v", rows[1])
	}

	snapshot := model.Snapshot()
	if snapshot.SelectionCount != 2 || !snapshot.CanExportMerge || !snapshot.CanClear {
		t.Fatalf("snapshot = %+v", snapshot)
	}
}

func TestExportRanges(t *testing.T) {
	timeline := &fakeTimeline{selections: []timelinemodel.Selection{
		{StartUsec: 500000, EndUsec: 2000000},
	}}
	model := New(timeline)
	model.SyncBuffer(true, 1000000, 5000000, 0)

	ranges := model.ExportRanges(false)
	if len(ranges) != 1 || ranges[0].StartUsec != 500000 || ranges[0].EndUsec != 2000000 {
		t.Fatalf("selection ranges = %+v", ranges)
	}

	ranges = model.ExportRanges(true)
	if len(ranges) != 1 || ranges[0].StartUsec != 1000000 || ranges[0].EndUsec != 5000000 {
		t.Fatalf("whole buffer range = %+v", ranges)
	}

	model.SyncBuffer(true, 0, 0, 0)
	if ranges = model.ExportRanges(true); ranges != nil {
		t.Fatalf("empty buffer ranges = %+v", ranges)
	}
}

func TestExportGatingWhileRunning(t *testing.T) {
	timeline := &fakeTimeline{selections: []timelinemodel.Selection{
		{StartUsec: 0, EndUsec: 1000000},
		{StartUsec: 2000000, EndUsec: 3000000},
	}}
	model := New(timeline)
	model.SyncBuffer(true, 0, 5000000, 0)

	effects := model.ApplyExportStatus(ExportRunning, 0)
	if !effects.StatusChanged {
		t.Fatalf("status effects = %+v", effects)
	}

	snapshot := model.Snapshot()
	if snapshot.CanExportSeparate || snapshot.CanExportMerge || snapshot.CanExportAll || snapshot.CanClear {
		t.Fatalf("export must be gated while running: %+v", snapshot)
	}
	if !snapshot.CanPlay {
		t.Fatal("playing is independent from the export state")
	}

	model.ApplyExportStatus(ExportIdle, 0)
	if !model.Snapshot().CanExportMerge {
		t.Fatal("export is available again once idle")
	}
}
