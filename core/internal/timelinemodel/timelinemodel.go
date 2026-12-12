// Package timelinemodel owns the interaction state of the replay timeline.
//
// The Qt widget only paints what this model reports: every gesture (seek,
// shape a selection, scrub, zoom, pan, drop a clip) is decided here, so the
// behaviour can be changed and rebuilt without touching the C++ shell. The
// model works in the cache's microsecond clock and in widget pixels; the
// widget width and axis line are passed with each event because they depend on
// the font metrics of the Qt side.
package timelinemodel

import (
	"fmt"
	"sync"
)

const (
	// MinSelectionUsec is the shortest clip worth keeping; shorter ranges are
	// clicks without a drag and get trimmed away.
	MinSelectionUsec = int64(100000)
	// MinZoomSpan is the closest the wheel zoom can get.
	MinZoomSpan = int64(2000000)

	grooveMargin  = 6
	grooveInset   = 12
	markerHeight  = 8
	markHalfWidth = 5
	hitPadding    = 3
	rulerSpacing  = 72
	liveEmitMs    = 250
)

// TickSteps are the whole-second ruler steps, coarsest last.
var TickSteps = [...]int{1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600}

// Qt values the C++ shell forwards verbatim.
const (
	ButtonLeft    = 1
	ButtonRight   = 2
	ButtonsLeft   = 1
	ButtonsRight  = 2
	ShiftModifier = 0x02000000
)

// Selection is a range on the timeline in the cache's microsecond clock.
type Selection struct {
	StartUsec int64
	EndUsec   int64
}

// Cursor is the mouse cursor the widget should show after an event.
type Cursor int32

const (
	CursorUnchanged  Cursor = -1
	CursorArrow      Cursor = 0
	CursorPointing   Cursor = 1
	CursorClosedHand Cursor = 2
)

// Effects is what one call changed; the shell turns the flags into signals,
// repaints and cursor updates.
type Effects struct {
	Changed           bool
	PlayheadChanged   bool
	SelectionsChanged bool
	GoLive            bool
	MarkerClicked     bool
	Cursor            Cursor
}

// NewEffects returns the neutral result of a call that changed nothing.
func NewEffects() Effects {
	return Effects{Cursor: CursorUnchanged}
}

// merge folds a nested call's effects into the caller's.
func merge(base, nested Effects) Effects {
	base.Changed = base.Changed || nested.Changed
	base.PlayheadChanged = base.PlayheadChanged || nested.PlayheadChanged
	base.SelectionsChanged = base.SelectionsChanged || nested.SelectionsChanged
	base.GoLive = base.GoLive || nested.GoLive
	base.MarkerClicked = base.MarkerClicked || nested.MarkerClicked
	if nested.Cursor != CursorUnchanged {
		base.Cursor = nested.Cursor
	}
	return base
}

// Event carries one Qt input event. Width is the widget width and AxisY the
// axis line; both drive the pixel mapping and the marker hit box.
type Event struct {
	X             int
	Y             int
	Width         int
	AxisY         int
	Button        int
	Buttons       int
	Modifiers     int
	NowMs         int64
	DoubleClickMs int
	DragDistance  int
}

// Snapshot is the paint-side view of the model.
type Snapshot struct {
	RangeStart           int64
	RangeEnd             int64
	Playhead             int64
	MaxDuration          int64
	ZoomSpan             int64
	AxisEnd              int64
	Highlighted          int
	Hover                int
	SelectionFollowsLive bool
	Selections           []Selection
}

type state struct {
	rangeStart  int64
	rangeEnd    int64
	playhead    int64
	maxDuration int64
	// zoomSpan is zero when the axis shows the whole buffer.
	zoomSpan int64
	// zoomAxisEnd is the right edge of a zoomed axis.
	zoomAxisEnd int64

	selections []Selection

	hover       int
	highlighted int

	selectionFollowsLive bool

	scrubbing         bool
	draggingSelection bool
	pressHitMarker    bool
	panning           bool
	panMoved          bool

	panAnchorX       int
	panAnchorAxisEnd int64
	dragAnchor       int64

	positionBeforePress int64
	positionPressMoved  bool

	lastLiveEmitMs int64

	lastRightPressMs int64
	lastRightPressX  int
	lastRightPressY  int
	lastLeftPressMs  int64
	lastLeftPressX   int
	lastLeftPressY   int
}

// Model is the timeline state. Every exported method is safe to call from the
// C bridge, which is synchronous but not pinned to one thread.
type Model struct {
	mu    sync.Mutex
	state state
}

// New returns an empty timeline with no buffered range.
func New() *Model {
	return &Model{state: state{hover: -1, highlighted: -1}}
}

/* ---------------------------------------------------------------- geometry */

func grooveWidth(width int) int {
	if width-grooveInset < 1 {
		return 1
	}
	return width - grooveInset
}

// FullAxisSpan is the buffer length the axis would show without zoom: the
// configured cache duration, or the buffered window when that is longer.
func (s *state) fullAxisSpan() int64 {
	return maxInt64(s.maxDuration, s.rangeEnd-s.rangeStart)
}

// AxisLead reserves one sixth of the span past the live edge for the ruler's
// "+mm:ss" labels.
func (s *state) axisLead() int64 {
	return s.fullAxisSpan() / 6
}

// AxisSpan is the visible time span of the axis.
func (s *state) axisSpan() int64 {
	full := s.fullAxisSpan() + 2*s.axisLead()
	if s.zoomSpan > 0 && s.zoomSpan < full {
		return s.zoomSpan
	}
	return full
}

// LiveAxisEnd is the axis right edge when the scale is not zoomed.
func (s *state) liveAxisEnd() int64 {
	return s.rangeEnd + s.axisLead()
}

// AxisEnd is the current right edge, zoomed or live.
func (s *state) axisEndValue() int64 {
	if s.zoomSpan > 0 {
		return s.zoomAxisEnd
	}
	return s.liveAxisEnd()
}

// AxisStart is the current left edge.
func (s *state) axisStart() int64 {
	return s.axisEndValue() - s.axisSpan()
}

// RawTimeAtPosition maps x to a time without clamping it into the buffer, so
// the reserved part past the live edge stays distinguishable.
func (s *state) rawTimeAtPosition(x, width int) int64 {
	span := s.axisSpan()
	groove := grooveWidth(width)
	if span <= 0 || groove <= 0 {
		return s.rangeStart
	}

	clamped := clampInt(x, grooveMargin, grooveMargin+groove)
	ratio := float64(clamped-grooveMargin) / float64(groove)
	return s.axisStart() + int64(ratio*float64(span))
}

// TimeAtPosition maps x to a buffered moment.
func (s *state) timeAtPosition(x, width int) int64 {
	return clampInt64(s.rawTimeAtPosition(x, width), s.rangeStart, s.rangeEnd)
}

// PositionAtTime maps a moment to a pixel inside the groove.
func (s *state) positionAtTime(usec int64, width int) int {
	span := s.axisSpan()
	groove := grooveWidth(width)
	if span <= 0 {
		return grooveMargin
	}

	ratio := float64(clampInt64(usec, s.axisStart(), s.axisEndValue())-s.axisStart()) / float64(span)
	return grooveMargin + int(ratio*float64(groove))
}

func (s *state) clampZoom() {
	full := s.fullAxisSpan() + 2*s.axisLead()
	if s.zoomSpan <= 0 || s.zoomSpan >= full {
		s.zoomSpan = 0
		s.zoomAxisEnd = s.liveAxisEnd()
		return
	}

	s.zoomAxisEnd = clampInt64(s.zoomAxisEnd, s.rangeStart, s.liveAxisEnd())
}

/* ------------------------------------------------------------------- reads */

// Snapshot returns the paint-side state and a copy of the selections.
func (m *Model) Snapshot() Snapshot {
	m.mu.Lock()
	defer m.mu.Unlock()

	s := &m.state
	snapshot := Snapshot{
		RangeStart:           s.rangeStart,
		RangeEnd:             s.rangeEnd,
		Playhead:             s.playhead,
		MaxDuration:          s.maxDuration,
		ZoomSpan:             s.zoomSpan,
		AxisEnd:              s.axisEndValue(),
		Highlighted:          s.highlighted,
		Hover:                s.hover,
		SelectionFollowsLive: s.selectionFollowsLive,
		Selections:           make([]Selection, len(s.selections)),
	}
	copy(snapshot.Selections, s.selections)
	return snapshot
}

// Selections returns a copy of the current clips.
func (m *Model) Selections() []Selection {
	m.mu.Lock()
	defer m.mu.Unlock()

	out := make([]Selection, len(m.state.selections))
	copy(out, m.state.selections)
	return out
}

/* ----------------------------------------------------------------- setters */

// SetRange reports the buffered window. A live-following selection keeps its
// end on the new live edge; fixed clips are clamped and dropped when the
// rolled-out history no longer covers them.
func (m *Model) SetRange(startUsec, endUsec, nowMs int64) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	return m.state.setRange(startUsec, endUsec, nowMs)
}

func (s *state) setRange(startUsec, endUsec, nowMs int64) Effects {
	effects := NewEffects()

	if startUsec < 0 {
		startUsec = 0
	}
	if endUsec < startUsec {
		endUsec = startUsec
	}

	if s.rangeEnd > s.rangeStart {
		if s.playhead < startUsec {
			s.playhead = startUsec
		}
		if s.playhead > endUsec {
			s.playhead = endUsec
		}
	} else {
		s.playhead = startUsec
	}

	if s.rangeStart == startUsec && s.rangeEnd == endUsec {
		return effects
	}

	s.rangeStart = startUsec
	s.rangeEnd = endUsec
	s.clampZoom()

	if s.selectionFollowsLive {
		if len(s.selections) == 0 {
			s.selectionFollowsLive = false
		} else if s.updateLiveSelection(nowMs) {
			effects.SelectionsChanged = true
		}
	}

	dropped := false
	for i := len(s.selections) - 1; i >= 0; i-- {
		selection := &s.selections[i]
		selection.StartUsec = clampInt64(selection.StartUsec, s.rangeStart, s.rangeEnd)
		selection.EndUsec = clampInt64(selection.EndUsec, s.rangeStart, s.rangeEnd)
		if selection.EndUsec-selection.StartUsec < MinSelectionUsec {
			s.selections = append(s.selections[:i], s.selections[i+1:]...)
			dropped = true
		}
	}
	if s.hover >= len(s.selections) {
		s.hover = -1
	}
	if s.highlighted >= len(s.selections) {
		s.highlighted = -1
	}
	if dropped {
		effects.SelectionsChanged = true
	}

	effects.Changed = true
	return effects
}

// updateLiveSelection moves the end of the live-following clip to the buffer
// edge and reports whether the dock's list needs rebuilding. The list is only
// rebuilt a few times a second while the end itself moves on every tick.
func (s *state) updateLiveSelection(nowMs int64) bool {
	if s.rangeEnd <= s.rangeStart {
		return false
	}

	selection := &s.selections[len(s.selections)-1]
	selection.EndUsec = s.rangeEnd
	selection.StartUsec = clampInt64(selection.StartUsec, s.rangeStart, s.rangeEnd)

	if selection.EndUsec-selection.StartUsec < MinSelectionUsec {
		s.selections = s.selections[:len(s.selections)-1]
		s.selectionFollowsLive = false
		if s.highlighted >= len(s.selections) {
			s.highlighted = -1
		}
		return true
	}

	if nowMs-s.lastLiveEmitMs >= liveEmitMs {
		s.lastLiveEmitMs = nowMs
		return true
	}
	return false
}

// SetPlayhead moves the playback point inside the buffered window.
func (m *Model) SetPlayhead(usec int64) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	return m.state.setPlayhead(usec)
}

func (s *state) setPlayhead(usec int64) Effects {
	effects := NewEffects()

	if usec < s.rangeStart {
		usec = s.rangeStart
	}
	if s.rangeEnd > s.rangeStart && usec > s.rangeEnd {
		usec = s.rangeEnd
	}
	if s.playhead == usec {
		return effects
	}

	s.playhead = usec
	effects.Changed = true
	return effects
}

// SetMaxDuration reports the configured cache duration.
func (m *Model) SetMaxDuration(usec int64) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	effects := NewEffects()
	if usec < 0 {
		usec = 0
	}
	if m.state.maxDuration == usec {
		return effects
	}

	m.state.maxDuration = usec
	m.state.clampZoom()
	effects.Changed = true
	return effects
}

// ResetZoom returns the axis to the whole buffer.
func (m *Model) ResetZoom() Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	effects := NewEffects()
	if m.state.zoomSpan == 0 {
		return effects
	}

	m.state.zoomSpan = 0
	m.state.zoomAxisEnd = m.state.liveAxisEnd()
	effects.Changed = true
	return effects
}

// SetSelections replaces every clip, as the dock does when restoring a view.
func (m *Model) SetSelections(selections []Selection) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	effects := NewEffects()
	s := &m.state
	s.selections = append(s.selections[:0], selections...)
	if s.highlighted >= len(s.selections) {
		s.highlighted = -1
	}
	effects.Changed = true
	return effects
}

// SetHighlighted emphasises one clip, -1 for none.
func (m *Model) SetHighlighted(index int) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	if index < 0 || index >= len(m.state.selections) {
		index = -1
	}
	if m.state.highlighted == index {
		return NewEffects()
	}

	m.state.highlighted = index
	return Effects{Changed: true, Cursor: CursorUnchanged}
}

// RemoveSelection deletes one clip.
func (m *Model) RemoveSelection(index int) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	effects := NewEffects()
	s := &m.state
	if index < 0 || index >= len(s.selections) {
		return effects
	}

	s.selections = append(s.selections[:index], s.selections[index+1:]...)
	if s.highlighted == index {
		s.highlighted = -1
	} else if s.highlighted > index {
		s.highlighted--
	}

	if s.selectionFollowsLive && len(s.selections) == 0 {
		s.selectionFollowsLive = false
	}
	if s.hover >= len(s.selections) {
		s.hover = -1
	}

	effects.Changed = true
	effects.SelectionsChanged = true
	return effects
}

// ClearSelections deletes every clip.
func (m *Model) ClearSelections() Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	return m.state.clearSelections()
}

func (s *state) clearSelections() Effects {
	effects := NewEffects()

	s.selectionFollowsLive = false
	s.highlighted = -1
	if len(s.selections) == 0 {
		return effects
	}

	s.selections = s.selections[:0]
	s.hover = -1
	effects.Changed = true
	effects.SelectionsChanged = true
	return effects
}

// MoveSelectionEndpoint snaps the nearest end of the last clip to usec, the
// gesture behind the preview's keyframe snapping.
func (m *Model) MoveSelectionEndpoint(usec int64) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	effects := NewEffects()
	s := &m.state
	time := clampInt64(usec, s.rangeStart, s.rangeEnd)

	if len(s.selections) == 0 {
		/* No clip yet: the marker is the start and the end stays at the live
		 * edge, so the clip keeps growing instead of ending here. */
		if s.rangeEnd-time < MinSelectionUsec {
			return effects
		}

		s.selections = append(s.selections, Selection{StartUsec: time, EndUsec: s.rangeEnd})
		s.selectionFollowsLive = true
		effects.Changed = true
		effects.SelectionsChanged = true
		return effects
	}

	selection := &s.selections[len(s.selections)-1]
	end := selection.EndUsec
	if s.selectionFollowsLive {
		end = s.rangeEnd
	}
	toStart := absInt64(time - selection.StartUsec)
	toEnd := absInt64(time - end)

	if toStart <= toEnd {
		if end-time < MinSelectionUsec {
			return effects
		}

		selection.StartUsec = time
		selection.EndUsec = end
	} else {
		if time-selection.StartUsec < MinSelectionUsec {
			return effects
		}

		selection.EndUsec = time
		/* An explicitly placed end stops following the buffer. */
		s.selectionFollowsLive = false
	}

	effects.Changed = true
	effects.SelectionsChanged = true
	return effects
}

/* ----------------------------------------------------------------- gestures */

// SetSelectionEndAt ends the clip under the cursor (or starts one from the
// buffer's beginning) at the moment the given x maps to.
func (m *Model) SetSelectionEndAt(x, width int) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	return m.state.setSelectionEndAt(x, width)
}

func (s *state) setSelectionEndAt(x, width int) Effects {
	if s.rawTimeAtPosition(x, width) > s.rangeEnd {
		return s.clearSelections()
	}

	time := s.timeAtPosition(x, width)

	start := s.rangeStart
	if len(s.selections) > 0 {
		last := s.selections[len(s.selections)-1]
		if last.EndUsec-last.StartUsec >= MinSelectionUsec {
			start = last.StartUsec
		}
	}

	effects := NewEffects()
	if time-start < MinSelectionUsec {
		return effects
	}

	if len(s.selections) == 0 {
		s.selections = append(s.selections, Selection{StartUsec: start, EndUsec: time})
	} else {
		s.selections[len(s.selections)-1] = Selection{StartUsec: start, EndUsec: time}
	}

	s.selectionFollowsLive = false
	effects.Changed = true
	effects.SelectionsChanged = true
	return effects
}

// trimLastSelection drops a zero-length clip left behind by a click without a
// drag.
func (s *state) trimLastSelection() {
	if len(s.selections) == 0 {
		return
	}

	selection := s.selections[len(s.selections)-1]
	if selection.EndUsec-selection.StartUsec < MinSelectionUsec {
		s.selections = s.selections[:len(s.selections)-1]
		if s.highlighted >= len(s.selections) {
			s.highlighted = -1
		}
	}
}

// playheadHit reports whether the point is inside the playhead marker's hit
// box: the triangle plus a symmetric slop on both axes.
func (s *state) playheadHit(x, y, width, axisY int) bool {
	if s.rangeEnd <= s.rangeStart {
		return false
	}

	markTop := axisY + 3
	markBottom := markTop + markerHeight
	playheadX := s.positionAtTime(s.playhead, width)

	return absInt(x-playheadX) <= markHalfWidth+hitPadding && y >= markTop-hitPadding &&
		y <= markBottom+hitPadding
}

func doubleClickDetected(lastMs int64, lastX, lastY int, nowMs int64, x, y int, intervalMs, distance int) bool {
	return lastMs != 0 && nowMs-lastMs <= int64(intervalMs) &&
		absInt(x-lastX)+absInt(y-lastY) <= distance
}

// MousePress starts a gesture. Right presses either end a clip (double click,
// detected here because Windows does not deliver it for the right button) or
// pan the zoomed axis; left presses seek, scrub or shape a clip.
func (m *Model) MousePress(event Event) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	return m.state.mousePress(event)
}

func (s *state) mousePress(event Event) Effects {
	effects := NewEffects()

	if event.Button == ButtonRight {
		s.positionPressMoved = false
		s.pressHitMarker = false

		doubleClick := doubleClickDetected(s.lastRightPressMs, s.lastRightPressX, s.lastRightPressY,
			event.NowMs, event.X, event.Y, event.DoubleClickMs, event.DragDistance)
		s.lastRightPressMs = event.NowMs
		s.lastRightPressX = event.X
		s.lastRightPressY = event.Y

		if doubleClick && s.rangeEnd > s.rangeStart {
			s.lastRightPressMs = 0
			s.panning = false
			return s.setSelectionEndAt(event.X, event.Width)
		}

		s.panning = s.zoomSpan > 0
		s.panMoved = false
		s.panAnchorX = event.X
		s.panAnchorAxisEnd = s.axisEndValue()
		return effects
	}

	if event.Button != ButtonLeft {
		return effects
	}

	if s.rangeEnd <= s.rangeStart {
		/* The empty scale has no moment to seek to. */
		return effects
	}

	doubleClick := doubleClickDetected(s.lastLeftPressMs, s.lastLeftPressX, s.lastLeftPressY,
		event.NowMs, event.X, event.Y, event.DoubleClickMs, event.DragDistance)
	s.lastLeftPressMs = event.NowMs
	s.lastLeftPressX = event.X
	s.lastLeftPressY = event.Y

	/* Some platforms deliver the second click of a double click as another
	 * plain press. Undo the seek the first click made, so a double click only
	 * edits the clip and leaves the playhead where it was. */
	if doubleClick && event.Modifiers&ShiftModifier == 0 {
		s.lastLeftPressMs = 0
		s.positionPressMoved = false
		s.scrubbing = false
		s.pressHitMarker = s.playheadHit(event.X, event.Y, event.Width, event.AxisY)
		if s.playhead != s.positionBeforePress {
			effects = merge(effects, s.setPlayhead(s.positionBeforePress))
			effects.PlayheadChanged = true
		}
		effects.Changed = true
		return effects
	}

	s.hover = -1
	s.positionBeforePress = s.playhead
	s.positionPressMoved = true
	s.pressHitMarker = s.playheadHit(event.X, event.Y, event.Width, event.AxisY)

	if event.Modifiers&ShiftModifier != 0 {
		/* Shift drags a clip: one that still ends at the live edge moves its
		 * start right away. Otherwise a fresh clip begins here. */
		s.draggingSelection = true
		s.dragAnchor = s.timeAtPosition(event.X, event.Width)
		s.positionPressMoved = false
		s.pressHitMarker = false

		if s.selectionFollowsLive && len(s.selections) > 0 {
			selection := &s.selections[len(s.selections)-1]
			selection.StartUsec = minInt64(s.dragAnchor, s.rangeEnd)
			selection.EndUsec = s.rangeEnd
			effects.SelectionsChanged = true
		} else {
			s.selections = append(s.selections, Selection{StartUsec: s.dragAnchor, EndUsec: s.dragAnchor})
			s.selectionFollowsLive = false
		}

		effects.Changed = true
		return effects
	}

	s.draggingSelection = false

	if s.pressHitMarker {
		/* Pressing the playhead itself never moves it; the press only exists so
		 * a double click can act on the marker. */
		s.positionPressMoved = false
		s.scrubbing = false
	} else {
		s.scrubbing = true
		effects = merge(effects, s.setPlayhead(s.timeAtPosition(event.X, event.Width)))
		effects.PlayheadChanged = true
	}

	effects.Changed = true
	return effects
}

// MouseMove continues the active gesture: panning, scrubbing, dragging a clip
// or hovering one.
func (m *Model) MouseMove(event Event) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	return m.state.mouseMove(event)
}

func (s *state) mouseMove(event Event) Effects {
	effects := NewEffects()

	if s.panning {
		if event.Buttons&ButtonsRight == 0 {
			s.panning = false
			s.panMoved = false
		} else {
			dx := event.X - s.panAnchorX
			if !s.panMoved && absInt(dx) <= event.DragDistance {
				return effects
			}

			s.panMoved = true
			/* A real drag is never half of a double click. */
			s.lastRightPressMs = 0
			span := s.axisSpan()
			width := grooveWidth(event.Width)
			shift := int64(dx) * span / int64(width)
			/* Dragging right reveals older moments and dragging left the newer
			 * ones; the window stays inside the buffered history. */
			lower := minInt64(s.rangeStart+span, s.liveAxisEnd())
			s.zoomAxisEnd = clampInt64(s.panAnchorAxisEnd-shift, lower, s.liveAxisEnd())
			effects.Cursor = CursorClosedHand
			effects.Changed = true
			return effects
		}
	}

	/* A lost release happens when the buffer stops mid-drag and the dock hides,
	 * so trust the button state rather than the last press. */
	if (s.scrubbing || s.draggingSelection) && event.Buttons&ButtonsLeft == 0 {
		s.scrubbing = false
		s.draggingSelection = false
		s.trimLastSelection()
		effects.Changed = true
		effects.SelectionsChanged = true
		return effects
	}

	if s.scrubbing {
		effects = merge(effects, s.setPlayhead(s.timeAtPosition(event.X, event.Width)))
		effects.PlayheadChanged = true
		return effects
	}

	if s.draggingSelection {
		if len(s.selections) > 0 {
			time := s.timeAtPosition(event.X, event.Width)
			selection := &s.selections[len(s.selections)-1]

			if s.selectionFollowsLive {
				selection.StartUsec = minInt64(time, s.rangeEnd)
				selection.EndUsec = s.rangeEnd
			} else {
				selection.StartUsec = minInt64(s.dragAnchor, time)
				selection.EndUsec = maxInt64(s.dragAnchor, time)
			}

			effects.Changed = true
		}
		return effects
	}

	inside := event.X >= grooveMargin && event.X <= grooveMargin+grooveWidth(event.Width)
	hover := -1
	if inside && s.rangeEnd > s.rangeStart {
		for i := len(s.selections) - 1; i >= 0; i-- {
			left := s.positionAtTime(s.selections[i].StartUsec, event.Width)
			right := s.positionAtTime(s.selections[i].EndUsec, event.Width)
			if event.X >= left-2 && event.X <= right+2 {
				hover = i
				break
			}
		}
	}

	if hover != s.hover {
		s.hover = hover
		effects.Changed = true
	}

	if inside {
		effects.Cursor = CursorPointing
	} else {
		effects.Cursor = CursorArrow
	}
	return effects
}

// MouseRelease finishes a gesture.
func (m *Model) MouseRelease(event Event) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	return m.state.mouseRelease(event)
}

func (s *state) mouseRelease(event Event) Effects {
	effects := NewEffects()

	if event.Button == ButtonRight {
		if s.panning {
			s.panning = false
			s.panMoved = false
			effects.Cursor = CursorPointing
			effects.Changed = true
		}
		return effects
	}

	if event.Button != ButtonLeft {
		return effects
	}

	if s.scrubbing {
		s.scrubbing = false
		/* positionPressMoved stays set: a double click right after the click
		 * still needs to know the playhead has to be restored. */
		return effects
	}

	if !s.draggingSelection {
		return effects
	}

	s.draggingSelection = false

	if len(s.selections) > 0 {
		selection := &s.selections[len(s.selections)-1]
		selection.StartUsec = clampInt64(selection.StartUsec, s.rangeStart, s.rangeEnd)
		selection.EndUsec = clampInt64(selection.EndUsec, s.rangeStart, s.rangeEnd)
	}

	/* A Shift click without a drag leaves nothing behind. */
	s.trimLastSelection()

	effects.Changed = true
	effects.SelectionsChanged = true
	return effects
}

// MouseDoubleClick edits a clip, snaps the playhead marker or drives the live
// edge, depending on what sits under the cursor.
func (m *Model) MouseDoubleClick(event Event) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	return m.state.mouseDoubleClick(event)
}

func (s *state) mouseDoubleClick(event Event) Effects {
	effects := NewEffects()

	if s.rangeEnd <= s.rangeStart {
		return effects
	}

	rawTime := s.rawTimeAtPosition(event.X, event.Width)

	/* A right double click ends the clip; it must never be mistaken for a
	 * pan. */
	if event.Button == ButtonRight {
		s.panning = false
		s.panMoved = false
	}

	/* The first click of the pair has already seeked; a double click works on
	 * the clip and must not leave the playhead where the click happened. */
	if s.positionPressMoved {
		s.positionPressMoved = false
		if s.playhead != s.positionBeforePress {
			effects = merge(effects, s.setPlayhead(s.positionBeforePress))
			effects.PlayheadChanged = true
		}
	}

	hitMarker := event.Button == ButtonLeft &&
		(s.pressHitMarker || s.playheadHit(event.X, event.Y, event.Width, event.AxisY))
	s.pressHitMarker = false

	if hitMarker {
		/* Snapping stays in the dock: it knows how to find the keyframe there. */
		effects.MarkerClicked = true
		return effects
	}

	/* The axis reserves room past "now": a double click there drives the live
	 * edge (left) or drops every selection (right). */
	if rawTime > s.rangeEnd {
		if event.Button == ButtonLeft {
			effects.GoLive = true
		} else if event.Button == ButtonRight {
			return merge(effects, s.clearSelections())
		}
		return effects
	}

	time := s.timeAtPosition(event.X, event.Width)

	if event.Button == ButtonLeft {
		/* Start a clip here and let it run to the live edge. A clip that
		 * already runs to that edge is reused. */
		if s.rangeEnd-time < MinSelectionUsec {
			return effects
		}

		if s.selectionFollowsLive && len(s.selections) > 0 {
			s.selections[len(s.selections)-1] = Selection{StartUsec: time, EndUsec: s.rangeEnd}
		} else {
			s.selections = append(s.selections, Selection{StartUsec: time, EndUsec: s.rangeEnd})
		}
		s.selectionFollowsLive = true
		effects.Changed = true
		effects.SelectionsChanged = true
	} else if event.Button == ButtonRight {
		effects = merge(effects, s.setSelectionEndAt(event.X, event.Width))
	}

	return effects
}

// Wheel zooms the axis around the cursor, the way zooming a waveform works.
func (m *Model) Wheel(delta, x, width int) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	return m.state.wheel(delta, x, width)
}

func (s *state) wheel(delta, x, width int) Effects {
	effects := NewEffects()

	if delta == 0 || s.rangeEnd <= s.rangeStart {
		return effects
	}

	full := s.fullAxisSpan() + 2*s.axisLead()
	groove := grooveWidth(width)
	if full <= 0 || groove <= 0 {
		return effects
	}

	clampedX := clampInt(x, grooveMargin, grooveMargin+groove)
	ratio := float64(clampedX-grooveMargin) / float64(groove)

	span := s.axisSpan()
	pivot := s.axisStart() + int64(ratio*float64(span))
	factor := 1.35
	if delta > 0 {
		factor = 0.75
	}
	lower := minInt64(MinZoomSpan, full)
	next := clampInt64(int64(float64(span)*factor), lower, full)

	if next >= full {
		s.zoomSpan = 0
		s.zoomAxisEnd = s.liveAxisEnd()
	} else {
		s.zoomSpan = next
		s.zoomAxisEnd = clampInt64(pivot+int64((1.0-ratio)*float64(next)), s.rangeStart, s.liveAxisEnd())
	}

	effects.Changed = true
	return effects
}

// Leave clears the hovered clip when the pointer leaves the widget.
func (m *Model) Leave() Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	effects := NewEffects()
	if m.state.hover >= 0 {
		m.state.hover = -1
		effects.Changed = true
	}
	effects.Cursor = CursorArrow
	return effects
}

/* ------------------------------------------------------------------ helpers */

// FormatTime renders a duration as mm:ss, or h:mm:ss past an hour.
func FormatTime(usec int64) string {
	total := maxInt64(0, usec) / 1000000
	hours := total / 3600
	minutes := (total / 60) % 60
	seconds := total % 60

	if hours > 0 {
		return fmt.Sprintf("%d:%02d:%02d", hours, minutes, seconds)
	}
	return fmt.Sprintf("%02d:%02d", minutes, seconds)
}

// FormatOffset renders an offset from the live edge: "-mm:ss" for older
// moments, "00:00" for now and "+mm:ss" for the reserved part past it.
func FormatOffset(usec int64) string {
	if usec < 0 {
		return "+" + FormatTime(-usec)
	}
	if usec == 0 {
		return FormatTime(0)
	}
	return "-" + FormatTime(usec)
}

func clampInt64(value, low, high int64) int64 {
	if value < low {
		return low
	}
	if value > high {
		return high
	}
	return value
}

func clampInt(value, low, high int) int {
	if value < low {
		return low
	}
	if value > high {
		return high
	}
	return value
}

func minInt64(a, b int64) int64 {
	if a < b {
		return a
	}
	return b
}

func maxInt64(a, b int64) int64 {
	if a > b {
		return a
	}
	return b
}

func absInt(value int) int {
	if value < 0 {
		return -value
	}
	return value
}

func absInt64(value int64) int64 {
	if value < 0 {
		return -value
	}
	return value
}

/* --------------------------------------------------------- paint-side view */

// Paint constants the widget mirrors, so what it draws and what the model hit
// tests cannot drift apart.
const (
	GrooveMargin  = grooveMargin
	GrooveInset   = grooveInset
	MarkerHeight  = markerHeight
	MarkHalfWidth = markHalfWidth
	HitPadding    = hitPadding
	RulerSpacing  = rulerSpacing
)

// PositionAtTime maps a cache timestamp to the widget x the model itself uses
// for hit testing.
func (m *Model) PositionAtTime(usec int64, width int) int {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.state.positionAtTime(usec, width)
}

// TimeAtPosition maps a widget x to the cache timestamp a click there seeks to.
func (m *Model) TimeAtPosition(x, width int) int64 {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.state.timeAtPosition(x, width)
}

// AxisEnd is the right edge of the visible axis, used by the ruler.
func (m *Model) AxisEnd() int64 {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.state.axisEndValue()
}
