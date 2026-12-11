package timelinemodel

import (
	"testing"
)

const (
	testWidth  = 812
	testAxisY  = 20
	testRangeE = int64(60_000_000)
)

func newTestModel() *Model {
	model := New()
	model.SetMaxDuration(testRangeE)
	model.SetRange(0, testRangeE, 1000)
	return model
}

func xAt(usec int64) int {
	return 6 + int((usec+10_000_000)*800/80_000_000)
}

func TestFormatOffset(t *testing.T) {
	cases := []struct {
		usec int64
		want string
	}{
		{0, "00:00"},
		{65_000_000, "-01:05"},
		{-65_000_000, "+01:05"},
		{3_661_000_000, "-1:01:01"},
	}
	for _, c := range cases {
		if got := FormatOffset(c.usec); got != c.want {
			t.Fatalf("FormatOffset(%d) = %q, want %q", c.usec, got, c.want)
		}
	}
	if got := FormatTime(3_661_000_000); got != "1:01:01" {
		t.Fatalf("FormatTime = %q", got)
	}
}

func TestGeometry(t *testing.T) {
	model := newTestModel()
	snapshot := model.Snapshot()

	if snapshot.AxisEnd != 70_000_000 {
		t.Fatalf("axis end = %d", snapshot.AxisEnd)
	}
	if got := model.state.axisStart(); got != -10_000_000 {
		t.Fatalf("axis start = %d", got)
	}
	if got := model.state.positionAtTime(0, testWidth); got != xAt(0) {
		t.Fatalf("position of now = %d, want %d", got, xAt(0))
	}
	if got := model.state.positionAtTime(testRangeE, testWidth); got != xAt(testRangeE) {
		t.Fatalf("position of live edge = %d", got)
	}
	if got := model.state.timeAtPosition(xAt(30_000_000), testWidth); got != 30_000_000 {
		t.Fatalf("time at 30s pixel = %d", got)
	}
	/* The reserved part past the live edge maps past rangeEnd unclamped. */
	if got := model.state.rawTimeAtPosition(testWidth-grooveMargin, testWidth); got != 70_000_000 {
		t.Fatalf("raw time at right edge = %d", got)
	}
}

func TestSetRangeClampsPlayhead(t *testing.T) {
	model := newTestModel()
	model.SetPlayhead(50_000_000)
	model.SetRange(80_000_000, 90_000_000, 1000)

	snapshot := model.Snapshot()
	if snapshot.Playhead != 80_000_000 {
		t.Fatalf("playhead = %d", snapshot.Playhead)
	}
}

func TestShiftDragCreatesSelection(t *testing.T) {
	model := newTestModel()

	press := Event{X: xAt(10_000_000), Y: 100, Width: testWidth, AxisY: testAxisY,
		Button: ButtonLeft, Buttons: ButtonsLeft, Modifiers: ShiftModifier, NowMs: 1000,
		DoubleClickMs: 400, DragDistance: 5}
	if effects := model.MousePress(press); !effects.Changed {
		t.Fatal("press did not ask for a repaint")
	}
	if got := len(model.Selections()); got != 1 {
		t.Fatalf("selections after press = %d", got)
	}

	move := press
	move.X = xAt(30_000_000)
	move.NowMs = 1100
	model.MouseMove(move)

	release := move
	release.Button = ButtonLeft
	release.Buttons = 0
	release.NowMs = 1200
	if effects := model.MouseRelease(release); !effects.SelectionsChanged {
		t.Fatal("release did not report a selection change")
	}

	selections := model.Selections()
	if len(selections) != 1 {
		t.Fatalf("selections = %d", len(selections))
	}
	if selections[0].StartUsec != 10_000_000 || selections[0].EndUsec != 30_000_000 {
		t.Fatalf("selection = %+v", selections[0])
	}
}

func TestShiftClickWithoutDragIsDropped(t *testing.T) {
	model := newTestModel()

	press := Event{X: xAt(10_000_000), Y: 100, Width: testWidth, AxisY: testAxisY,
		Button: ButtonLeft, Buttons: ButtonsLeft, Modifiers: ShiftModifier, NowMs: 1000,
		DoubleClickMs: 400, DragDistance: 5}
	model.MousePress(press)

	release := press
	release.Buttons = 0
	release.NowMs = 1100
	model.MouseRelease(release)

	if got := len(model.Selections()); got != 0 {
		t.Fatalf("zero-length selection survived: %d", got)
	}
}

func TestClickSeeksAndReleaseKeepsPosition(t *testing.T) {
	model := newTestModel()

	press := Event{X: xAt(30_000_000), Y: 100, Width: testWidth, AxisY: testAxisY,
		Button: ButtonLeft, Buttons: ButtonsLeft, NowMs: 1000, DoubleClickMs: 400, DragDistance: 5}
	effects := model.MousePress(press)
	if !effects.PlayheadChanged || model.Snapshot().Playhead != 30_000_000 {
		t.Fatalf("seek effects = %+v, playhead = %d", effects, model.Snapshot().Playhead)
	}

	release := press
	release.Buttons = 0
	release.NowMs = 1100
	if effects := model.MouseRelease(release); effects.Changed {
		t.Fatal("release after a scrub should not repaint")
	}
}

func TestSecondPressOfDoubleClickRestoresPlayhead(t *testing.T) {
	model := newTestModel()

	press := Event{X: xAt(10_000_000), Y: 100, Width: testWidth, AxisY: testAxisY,
		Button: ButtonLeft, Buttons: ButtonsLeft, NowMs: 1000, DoubleClickMs: 400, DragDistance: 5}
	model.MousePress(press)
	if model.Snapshot().Playhead != 10_000_000 {
		t.Fatalf("first click did not seek")
	}

	second := press
	second.NowMs = 1100
	effects := model.MousePress(second)
	if !effects.PlayheadChanged || model.Snapshot().Playhead != 0 {
		t.Fatalf("double click did not restore the playhead: %d", model.Snapshot().Playhead)
	}
	if got := len(model.Selections()); got != 0 {
		t.Fatalf("double click created a selection: %d", got)
	}
}

func TestDoubleClickOnMarkerReportsClicked(t *testing.T) {
	model := newTestModel()
	model.SetPlayhead(30_000_000)

	press := Event{X: xAt(30_000_000), Y: testAxisY + 7, Width: testWidth, AxisY: testAxisY,
		Button: ButtonLeft, Buttons: ButtonsLeft, NowMs: 1000, DoubleClickMs: 400, DragDistance: 5}
	effects := model.MousePress(press)
	if effects.PlayheadChanged || model.Snapshot().Playhead != 30_000_000 {
		t.Fatal("pressing the marker must not move the playhead")
	}

	model.MouseRelease(press)

	effects = model.MouseDoubleClick(press)
	if !effects.MarkerClicked {
		t.Fatal("double click on the marker was not reported")
	}
}

func TestDoubleClickStartsLiveSelection(t *testing.T) {
	model := newTestModel()

	press := Event{X: xAt(20_000_000), Y: 100, Width: testWidth, AxisY: testAxisY,
		Button: ButtonLeft, Buttons: ButtonsLeft, NowMs: 1000, DoubleClickMs: 400, DragDistance: 5}
	model.MousePress(press)
	effects := model.MouseDoubleClick(press)
	if !effects.SelectionsChanged {
		t.Fatal("double click did not create a selection")
	}

	snapshot := model.Snapshot()
	if len(snapshot.Selections) != 1 {
		t.Fatalf("selections = %d", len(snapshot.Selections))
	}
	if snapshot.Selections[0].StartUsec != 20_000_000 || snapshot.Selections[0].EndUsec != testRangeE {
		t.Fatalf("selection = %+v", snapshot.Selections[0])
	}
	if !snapshot.SelectionFollowsLive {
		t.Fatal("new clip should follow the live edge")
	}
	if snapshot.Playhead != 0 {
		t.Fatalf("double click left the playhead at %d", snapshot.Playhead)
	}
}

func TestRightDoubleClickEndsClip(t *testing.T) {
	model := newTestModel()

	click := Event{X: xAt(20_000_000), Y: 100, Width: testWidth, AxisY: testAxisY,
		Button: ButtonLeft, Buttons: ButtonsLeft, NowMs: 1000, DoubleClickMs: 400, DragDistance: 5}
	model.MousePress(click)
	model.MouseDoubleClick(click)

	end := Event{X: xAt(30_000_000), Y: 100, Width: testWidth, AxisY: testAxisY,
		Button: ButtonRight, Buttons: ButtonsRight, NowMs: 2000, DoubleClickMs: 400, DragDistance: 5}
	model.MousePress(end)

	end.NowMs = 2100
	effects := model.MousePress(end)
	if !effects.SelectionsChanged {
		t.Fatal("right double click did not end the clip")
	}

	snapshot := model.Snapshot()
	if snapshot.SelectionFollowsLive {
		t.Fatal("explicit end should stop following the live edge")
	}
	if snapshot.Selections[0].StartUsec != 20_000_000 || snapshot.Selections[0].EndUsec != 30_000_000 {
		t.Fatalf("selection = %+v", snapshot.Selections[0])
	}
}

func TestDoubleClickPastLiveEdgeGoesLive(t *testing.T) {
	model := newTestModel()

	press := Event{X: testWidth - 6, Y: 100, Width: testWidth, AxisY: testAxisY,
		Button: ButtonLeft, Buttons: ButtonsLeft, NowMs: 1000, DoubleClickMs: 400, DragDistance: 5}
	effects := model.MouseDoubleClick(press)
	if !effects.GoLive {
		t.Fatal("double click past the live edge did not request go-live")
	}
}

func TestRightDoubleClickPastLiveEdgeClearsSelections(t *testing.T) {
	model := newTestModel()
	model.SetSelections([]Selection{{StartUsec: 10_000_000, EndUsec: 20_000_000}})

	press := Event{X: testWidth - 6, Y: 100, Width: testWidth, AxisY: testAxisY,
		Button: ButtonRight, Buttons: ButtonsRight, NowMs: 1000, DoubleClickMs: 400, DragDistance: 5}
	model.MousePress(press)
	press.NowMs = 1100
	effects := model.MousePress(press)
	if !effects.SelectionsChanged || len(model.Selections()) != 0 {
		t.Fatal("right double click past the live edge did not clear the clips")
	}
}

func TestWheelZoomAndReset(t *testing.T) {
	model := newTestModel()

	effects := model.Wheel(120, xAt(30_000_000), testWidth)
	if !effects.Changed {
		t.Fatal("wheel did not zoom")
	}
	zoomed := model.Snapshot()
	if zoomed.ZoomSpan <= 0 || zoomed.ZoomSpan >= 80_000_000 {
		t.Fatalf("zoom span = %d", zoomed.ZoomSpan)
	}
	if zoomed.AxisEnd != 60_000_000 {
		t.Fatalf("axis end after zoom = %d", zoomed.AxisEnd)
	}

	for i := 0; i < 20; i++ {
		model.Wheel(-120, xAt(30_000_000), testWidth)
	}
	if got := model.Snapshot(); got.ZoomSpan != 0 || got.AxisEnd != 70_000_000 {
		t.Fatalf("zoom did not reset: %+v", got)
	}
}

func TestPanShiftsZoomedAxis(t *testing.T) {
	model := newTestModel()
	model.Wheel(120, xAt(30_000_000), testWidth)

	press := Event{X: xAt(30_000_000), Y: 100, Width: testWidth, AxisY: testAxisY,
		Button: ButtonRight, Buttons: ButtonsRight, NowMs: 1000, DoubleClickMs: 400, DragDistance: 5}
	model.MousePress(press)

	move := press
	move.X = xAt(20_000_000)
	move.NowMs = 1100
	effects := model.MouseMove(move)
	if !effects.Changed {
		t.Fatal("pan did not move the axis")
	}
	if got := model.Snapshot().AxisEnd; got != 67_500_000 {
		t.Fatalf("axis end after pan = %d", got)
	}
	if effects.Cursor != CursorClosedHand {
		t.Fatalf("pan cursor = %d", effects.Cursor)
	}

	release := move
	release.Buttons = 0
	effects = model.MouseRelease(release)
	if effects.Cursor != CursorPointing {
		t.Fatalf("cursor after pan = %d", effects.Cursor)
	}
}

func TestHoverReportsTheClipUnderTheCursor(t *testing.T) {
	model := newTestModel()
	model.SetSelections([]Selection{{StartUsec: 10_000_000, EndUsec: 30_000_000}})

	move := Event{X: xAt(20_000_000), Y: 100, Width: testWidth, AxisY: testAxisY, NowMs: 1000}
	effects := model.MouseMove(move)
	if model.Snapshot().Hover != 0 || !effects.Changed {
		t.Fatalf("hover = %d", model.Snapshot().Hover)
	}
	if effects.Cursor != CursorPointing {
		t.Fatalf("cursor = %d", effects.Cursor)
	}

	move.X = xAt(50_000_000)
	effects = model.MouseMove(move)
	if model.Snapshot().Hover != -1 || !effects.Changed {
		t.Fatalf("hover away = %d", model.Snapshot().Hover)
	}
}

func TestSetRangeMovesLiveSelection(t *testing.T) {
	model := newTestModel()
	model.SetSelections(nil)
	model.MoveSelectionEndpoint(20_000_000)
	if !model.Snapshot().SelectionFollowsLive {
		t.Fatal("clip should follow the live edge")
	}

	effects := model.SetRange(10_000_000, 70_000_000, 2000)
	if !effects.SelectionsChanged {
		t.Fatal("live clip did not report a change")
	}
	selections := model.Selections()
	if selections[0].StartUsec != 20_000_000 || selections[0].EndUsec != 70_000_000 {
		t.Fatalf("live selection = %+v", selections[0])
	}
}

func TestSetRangeDropsRolledOutClip(t *testing.T) {
	model := newTestModel()
	model.SetSelections([]Selection{{StartUsec: 10_000_000, EndUsec: 30_000_000}})

	effects := model.SetRange(20_000_000, 60_000_000, 2000)
	if effects.SelectionsChanged {
		t.Fatal("clamped clip still has a usable length")
	}
	if got := model.Selections()[0]; got.StartUsec != 20_000_000 || got.EndUsec != 30_000_000 {
		t.Fatalf("clamped selection = %+v", got)
	}

	effects = model.SetRange(29_950_000, 60_000_000, 2100)
	if !effects.SelectionsChanged {
		t.Fatal("too short clip was not dropped")
	}
	if got := len(model.Selections()); got != 0 {
		t.Fatalf("selections = %d", got)
	}
}

func TestMoveSelectionEndpointSnapsNearestEnd(t *testing.T) {
	model := newTestModel()

	effects := model.MoveSelectionEndpoint(20_000_000)
	if !effects.SelectionsChanged || !model.Snapshot().SelectionFollowsLive {
		t.Fatal("marker did not start a live-following clip")
	}

	model.MoveSelectionEndpoint(55_000_000)
	selections := model.Selections()
	if selections[0].StartUsec != 20_000_000 || selections[0].EndUsec != 55_000_000 {
		t.Fatalf("selection = %+v", selections[0])
	}
	if model.Snapshot().SelectionFollowsLive {
		t.Fatal("explicit end should stop following")
	}

	model.MoveSelectionEndpoint(10_000_000)
	if got := model.Selections()[0]; got.StartUsec != 10_000_000 || got.EndUsec != 55_000_000 {
		t.Fatalf("start snap = %+v", got)
	}
}

func TestLeaveClearsHover(t *testing.T) {
	model := newTestModel()
	model.SetSelections([]Selection{{StartUsec: 10_000_000, EndUsec: 30_000_000}})
	model.MouseMove(Event{X: xAt(20_000_000), Y: 100, Width: testWidth, AxisY: testAxisY})

	effects := model.Leave()
	if !effects.Changed || model.Snapshot().Hover != -1 {
		t.Fatalf("hover survived leave: %d", model.Snapshot().Hover)
	}
	if effects.Cursor != CursorArrow {
		t.Fatalf("cursor = %d", effects.Cursor)
	}
}
