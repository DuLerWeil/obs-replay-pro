package panel

/* The timeline widget is the gogpu/ui port of ReplayTimeline in
 * src/replay-timeline.cpp. It paints the replay cache scale and forwards every
 * pointer gesture to timelinemodel, which owns all of the interaction state:
 * this file only decides how the model's snapshot looks and how Qt-style event
 * integers are recovered from the gogpu input events. */

import (
	"math"
	"time"

	"github.com/gogpu/ui/event"
	"github.com/gogpu/ui/geometry"
	"github.com/gogpu/ui/widget"

	"github.com/DuLerWeil/obs-replay-pro/core/internal/timelinemodel"
)

const (
	/* timelineMinHeight leaves room for the ruler labels above the axis and for
	 * the marker readouts below it. */
	timelineMinHeight = 56
	/* timelinePreferredWidth is reported when the parent leaves the width loose. */
	timelinePreferredWidth = 320

	/* timelineAxisFraction places the ruler axis inside the widget. The groove,
	 * the marker triangles and the readouts stack downward from that line, so
	 * the paint code and the model's hit boxes share one y for every size. */
	timelineAxisFraction = 0.45
	/* timelineAxisRoomBelow is the height the axis keeps free underneath itself. */
	timelineAxisRoomBelow = timelinemodel.MarkerHeight + 3 + timelineLabelGap + timelineReadoutReserve + timelineEdgeMargin

	timelineEdgeMargin      = 2
	timelineLabelGap        = 2
	timelineGrooveHeight    = 6
	timelineTickHeight      = 10
	timelineSelectionHeight = 16
	timelineReadoutGap      = 4
	timelineReadoutReserve  = 14
	timelineCardRadius      = 6

	/* timelineDoubleClickMs and timelineDragDistance are the Qt application
	 * defaults the model was written against. */
	timelineDoubleClickMs = 400
	timelineDragDistance  = 10

	/* The scale font: bold, 8 pt, like scaleFont() in the Qt widget. */
	timelineLabelFontSize = 11
)

/* timelineEpoch anchors the model's millisecond clock. It is read, never
 * written, so timestamps stay monotonic and comparable across widget rebuilds
 * of the same model. */
var timelineEpoch = time.Now()

/* ------------------------------------------------------------------ colours */

/* timelineColor is a straight (non-premultiplied) colour. */
type timelineColor struct {
	r, g, b byte
}

func (c timelineColor) solid() widget.Color {
	return widget.RGBA8(c.r, c.g, c.b, 0xff)
}

func (c timelineColor) alpha(alpha byte) widget.Color {
	return widget.RGBA8(c.r, c.g, c.b, alpha)
}

/* timelinePalette is the colour set of one window appearance. */
type timelinePalette struct {
	card     timelineColor
	track    timelineColor
	accent   timelineColor
	tick     timelineColor
	label    timelineColor
	playhead timelineColor
	outline  timelineColor
	bands    [8]timelineColor
}

/* timelinePaletteFor returns the colour set for the given appearance. The bands
 * cycle over the clips and are picked to stay readable on the groove. */
func timelinePaletteFor(dark bool) timelinePalette {
	bands := [8]timelineColor{
		{r: 242, g: 121, b: 61}, {r: 79, g: 163, b: 255},
		{r: 82, g: 210, b: 115}, {r: 217, g: 107, b: 255},
		{r: 255, g: 210, b: 79}, {r: 255, g: 107, b: 107},
		{r: 79, g: 214, b: 214}, {r: 255, g: 158, b: 203},
	}

	if dark {
		return timelinePalette{
			card:     timelineColor{r: 26, g: 28, b: 33},
			track:    timelineColor{r: 46, g: 48, b: 54},
			accent:   timelineColor{r: 242, g: 121, b: 61},
			tick:     timelineColor{r: 91, g: 98, b: 115},
			label:    timelineColor{r: 255, g: 255, b: 255},
			playhead: timelineColor{r: 255, g: 255, b: 255},
			outline:  timelineColor{r: 255, g: 255, b: 255},
			bands:    bands,
		}
	}

	return timelinePalette{
		card:     timelineColor{r: 247, g: 248, b: 250},
		track:    timelineColor{r: 221, g: 225, b: 232},
		accent:   timelineColor{r: 226, g: 104, b: 45},
		tick:     timelineColor{r: 148, g: 154, b: 167},
		label:    timelineColor{r: 38, g: 42, b: 50},
		playhead: timelineColor{r: 30, g: 33, b: 40},
		outline:  timelineColor{r: 38, g: 42, b: 50},
		bands:    bands,
	}
}

func (p timelinePalette) band(index int) timelineColor {
	count := len(p.bands)
	return p.bands[((index%count)+count)%count]
}

/* ---------------------------------------------------------------- geometry */

/* timelineAxisLine is the y of the ruler axis: the groove is centred on it, the
 * markers hang from its bottom edge and the readouts from the widget's bottom. */
func timelineAxisLine(height float32) float32 {
	y := float32(math.Round(float64(height) * timelineAxisFraction))
	if limit := height - timelineAxisRoomBelow; y > limit {
		y = limit
	}
	if y < timelineGrooveHeight/2+1 {
		y = timelineGrooveHeight/2 + 1
	}
	return y
}

/* timelineAxisView mirrors the model's axis arithmetic, which is not exported:
 * the widget needs the visible span to choose the ruler step. The model derives
 * the same numbers from the same snapshot, so both agree by construction. */
type timelineAxisView struct {
	start int64
	end   int64
	span  int64
	lead  int64
}

func timelineViewOf(snapshot timelinemodel.Snapshot) timelineAxisView {
	full := max(snapshot.MaxDuration, snapshot.RangeEnd-snapshot.RangeStart)
	lead := full / 6
	span := full + 2*lead
	if snapshot.ZoomSpan > 0 && snapshot.ZoomSpan < span {
		span = snapshot.ZoomSpan
	}

	return timelineAxisView{start: snapshot.AxisEnd - span, end: snapshot.AxisEnd, span: span, lead: lead}
}

/* -------------------------------------------------------------------- text */

/* timelineRun is one measured label. There are no native layout resources to
 * release: the canvas owns the font cache. */
type timelineRun struct {
	canvas widget.Canvas
	text   string
	width  float32
	height float32
	color  widget.Color
}

func (w *timelineWidget) newRun(canvas widget.Canvas, text string, color widget.Color) timelineRun {
	if canvas == nil || text == "" {
		return timelineRun{}
	}

	return timelineRun{
		canvas: canvas,
		text:   text,
		width:  measureLabel(canvas, text, timelineLabelFontSize, true),
		height: labelLineHeight(timelineLabelFontSize),
		color:  color,
	}
}

func (r timelineRun) valid() bool {
	return r.canvas != nil && r.text != ""
}

/* left is the clamped left edge that centres the run on centerX, the same way
 * the Qt widget kept its labels inside the widget. */
func (r timelineRun) left(centerX, limit float32) float32 {
	if !r.valid() {
		return centerX
	}

	x := centerX - r.width/2
	maximum := limit - r.width - timelineEdgeMargin
	if maximum <= timelineEdgeMargin {
		return timelineEdgeMargin
	}
	if x > maximum {
		x = maximum
	}
	if x < timelineEdgeMargin {
		x = timelineEdgeMargin
	}

	return x
}

/* draw places the run by its bottom edge, which is how the Qt widget aligned
 * the ruler labels and the marker readouts. */
func (r timelineRun) draw(left, bottom float32) {
	if !r.valid() {
		return
	}

	rect := geometry.NewRect(left, bottom-r.height, r.width+4, r.height)
	paintLabel(r.canvas, r.text, rect, timelineLabelFontSize, true, r.color, widget.TextAlignLeft)
}

/* ------------------------------------------------------------------ widget */

// timelineWidget draws the cache timeline and forwards pointer input to the
// model. It owns no state of its own beyond what the model reports.
type timelineWidget struct {
	model   *timelinemodel.Model
	notify  func(timelinemodel.Effects)
	palette timelinePalette

	width  int
	height int

	/* captured is true between a left-button press inside the timeline and
	 * its release, so drags keep following the pointer outside the widget. */
	captured bool
}

// newTimelineWidget wraps model for painting. notify is called with every
// effect the model reports so the panel can react (repaint, rebuild the
// selection list, follow a marker click). dark selects the colour set.
func newTimelineWidget(model *timelinemodel.Model, dark bool, notify func(timelinemodel.Effects)) *timelineWidget {
	return &timelineWidget{
		model:   model,
		notify:  notify,
		palette: timelinePaletteFor(dark),
	}
}

// setBounds reports the widget size in logical pixels.
func (w *timelineWidget) setBounds(width, height int) {
	w.width = width
	w.height = height
}

// SetDark switches the colour set after the window appearance changed.
func (w *timelineWidget) SetDark(dark bool) {
	w.palette = timelinePaletteFor(dark)
}

/* --------------------------------------------------------------- painting */

// paint draws the card, the clips, the ruler, the groove, the buffered window,
// both markers and their readouts from a single model snapshot. The canvas is
// already translated to the widget's top-left corner.
func (w *timelineWidget) paint(canvas widget.Canvas) {
	width := w.width
	height := w.height
	if width < 1 || height < 1 {
		return
	}

	snapshot := w.model.Snapshot()
	axis := timelineAxisLine(float32(height))
	view := timelineViewOf(snapshot)
	hasRange := snapshot.RangeEnd > snapshot.RangeStart

	canvas.DrawRoundRect(geometry.NewRect(0, 0, float32(width), float32(height)), w.palette.card.solid(), timelineCardRadius)

	/* Clips are translucent bands behind the groove, so the axis stays on top. */
	if hasRange {
		w.drawSelections(canvas, snapshot, width, axis)
	}

	/* Ticks first: the groove then covers their middle, leaving only the ends
	 * visible. */
	if view.span > 0 {
		w.drawRuler(canvas, snapshot, view, width, axis)
	}

	groove := geometry.NewRect(
		timelinemodel.GrooveMargin,
		axis-timelineGrooveHeight/2,
		float32(max(1, width-timelinemodel.GrooveInset)),
		timelineGrooveHeight,
	)
	canvas.DrawRoundRect(groove, w.palette.track.solid(), timelineGrooveHeight/2)

	if !hasRange {
		return
	}

	/* The buffered stretch is painted in the accent colour, like the mixer's
	 * level fill. */
	bufferedLeft := w.model.PositionAtTime(snapshot.RangeStart, width)
	bufferedRight := w.model.PositionAtTime(snapshot.RangeEnd, width)
	if bufferedRight > bufferedLeft {
		canvas.DrawRoundRect(
			geometry.NewRect(float32(bufferedLeft), groove.Min.Y, float32(bufferedRight-bufferedLeft), groove.Height()),
			w.palette.accent.solid(),
			timelineGrooveHeight/2,
		)
	}

	/* Both markers are upright triangles under the axis: the buffered start in
	 * the accent colour and the playback point in the foreground colour. */
	markTop := axis + 3
	markBottom := markTop + timelinemodel.MarkerHeight
	playheadX := w.model.PositionAtTime(snapshot.Playhead, width)

	w.drawMarker(canvas, float32(bufferedLeft), markTop, markBottom, w.palette.accent.solid())
	w.drawMarker(canvas, float32(playheadX), markTop, markBottom, w.palette.playhead.alpha(235))

	w.drawReadouts(canvas, snapshot, width, height, bufferedLeft, playheadX)
}

func (w *timelineWidget) drawSelections(canvas widget.Canvas, snapshot timelinemodel.Snapshot, width int, axis float32) {
	for index, selection := range snapshot.Selections {
		left := w.model.PositionAtTime(selection.StartUsec, width)
		right := w.model.PositionAtTime(selection.EndUsec, width)

		alpha := byte(100)
		switch {
		case index == snapshot.Highlighted:
			alpha = 210
		case index == snapshot.Hover:
			alpha = 140
		}

		band := geometry.NewRect(
			float32(left+1),
			axis-timelineSelectionHeight/2,
			float32(max(1, right-left-2)),
			timelineSelectionHeight,
		)
		canvas.DrawRect(band, w.palette.band(index).alpha(alpha))

		if index == snapshot.Highlighted {
			outline := geometry.NewRect(band.Min.X+0.5, band.Min.Y+0.5, max(1, band.Width()-1), max(1, band.Height()-1))
			canvas.StrokeRect(outline, w.palette.outline.alpha(220), 1)
		}
	}
}

func (w *timelineWidget) drawRuler(canvas widget.Canvas, snapshot timelinemodel.Snapshot, view timelineAxisView, width int, axis float32) {
	grooveWidth := width - timelinemodel.GrooveInset
	if view.span <= 0 || grooveWidth <= 0 {
		return
	}

	/* Ticks are anchored on the live edge and step backwards, because the useful
	 * reading is "how long ago was this moment", not an absolute time. */
	pixelsPerSecond := float64(grooveWidth) / (float64(view.span) / 1e6)
	step := timelinemodel.TickSteps[len(timelinemodel.TickSteps)-1]
	for _, candidate := range timelinemodel.TickSteps {
		if float64(candidate)*pixelsPerSecond >= timelinemodel.RulerSpacing {
			step = candidate
			break
		}
	}

	stepUsec := int64(step) * 1_000_000
	if stepUsec <= 0 {
		return
	}

	/* The axis reserves part of its width past "now", so start on the step grid
	 * there and let the reserved part carry its own +mm:ss labels. */
	firstOffset := (view.lead / stepUsec) * stepUsec
	labelBottom := axis - timelineTickHeight/2 - timelineLabelGap
	limit := float32(width)
	tickColor := w.palette.tick.solid()
	labelColor := w.palette.label.alpha(110)

	for offset := -firstOffset; ; offset += stepUsec {
		tickTime := snapshot.RangeEnd - offset
		if tickTime < view.start {
			break
		}
		if tickTime > view.end {
			continue
		}

		x := w.model.PositionAtTime(tickTime, width)
		if x < timelinemodel.GrooveMargin || x > timelinemodel.GrooveMargin+grooveWidth {
			continue
		}

		canvas.DrawRect(geometry.NewRect(float32(x), axis-timelineTickHeight/2, 1, timelineTickHeight), tickColor)

		label := w.newRun(canvas, timelinemodel.FormatOffset(offset), labelColor)
		label.draw(label.left(float32(x), limit), labelBottom)
	}
}

/* drawMarker fills the upright triangle under the axis with horizontal
 * scanlines; the canvas has no filled-path primitive. */
func (w *timelineWidget) drawMarker(canvas widget.Canvas, x, top, bottom float32, color widget.Color) {
	height := bottom - top
	if height <= 0 {
		return
	}

	half := float32(timelinemodel.MarkHalfWidth)
	rows := int(math.Round(float64(height)))
	for i := 1; i <= rows; i++ {
		t := float32(i) / float32(rows)
		y := top + float32(i)
		span := half * t
		if span < 0.5 {
			continue
		}
		canvas.DrawLine(geometry.Pt(x-span, y), geometry.Pt(x+span, y), color, 1)
	}
}

/* drawReadouts prints how long ago each marker sits, right under it. */
func (w *timelineWidget) drawReadouts(canvas widget.Canvas, snapshot timelinemodel.Snapshot, width, height int, bufferedX, playheadX int) {
	bottom := float32(height) - timelineEdgeMargin
	color := w.palette.label.alpha(110)

	position := w.newRun(canvas, timelinemodel.FormatOffset(snapshot.RangeEnd-snapshot.Playhead), color)
	buffered := w.newRun(canvas, timelinemodel.FormatOffset(snapshot.RangeEnd-snapshot.RangeStart), color)

	positionLeft := position.left(float32(playheadX), float32(width))
	bufferedLeft := buffered.left(float32(bufferedX), float32(width))

	/* Keep the two readouts apart when the markers are close together. */
	if position.valid() && buffered.valid() &&
		bufferedLeft < positionLeft+position.width && positionLeft < bufferedLeft+buffered.width {
		bufferedLeft = positionLeft - timelineReadoutGap - buffered.width
		if bufferedLeft < timelineEdgeMargin {
			bufferedLeft = timelineEdgeMargin
		}
	}

	buffered.draw(bufferedLeft, bottom)
	position.draw(positionLeft, bottom)
}

/* ------------------------------------------------------------------- input */

/* pointerEvent builds the model event from widget-local coordinates. */
func (w *timelineWidget) pointerEvent(x, y float32, button, buttons, modifiers int) timelinemodel.Event {
	return timelinemodel.Event{
		X:             int(math.Round(float64(x))),
		Y:             int(math.Round(float64(y))),
		Width:         w.width,
		AxisY:         int(math.Round(float64(timelineAxisLine(float32(w.height))))),
		Button:        button,
		Buttons:       buttons,
		Modifiers:     modifiers,
		NowMs:         timelineNowMs(),
		DoubleClickMs: timelineDoubleClickMs,
		DragDistance:  timelineDragDistance,
	}
}

/* handleMouse handles one pointer event in widget-local coordinates. It
 * returns the model effects and whether the model consumed the event. */
func (w *timelineWidget) handleMouse(ctx widget.Context, e *event.MouseEvent, local geometry.Point) timelinemodel.Effects {
	button := timelineButton(e.Button)
	buttons := timelineButtons(e.Buttons)
	modifiers := timelineModifiers(e.Modifiers())

	switch e.MouseType {
	case event.MousePress:
		if button == 0 {
			return timelinemodel.NewEffects()
		}
		if button == timelinemodel.ButtonLeft {
			w.captured = true
		}
		return w.apply(ctx, w.model.MousePress(w.pointerEvent(local.X, local.Y, button, buttons, modifiers)))

	case event.MouseDoubleClick:
		if button == 0 {
			return timelinemodel.NewEffects()
		}
		return w.apply(ctx, w.model.MouseDoubleClick(w.pointerEvent(local.X, local.Y, button, buttons, modifiers)))

	case event.MouseRelease:
		if button == 0 {
			return timelinemodel.NewEffects()
		}
		if button == timelinemodel.ButtonLeft {
			w.captured = false
		}
		return w.apply(ctx, w.model.MouseRelease(w.pointerEvent(local.X, local.Y, button, buttons, modifiers)))

	case event.MouseMove, event.MouseDrag:
		return w.apply(ctx, w.model.MouseMove(w.pointerEvent(local.X, local.Y, 0, buttons, modifiers)))

	case event.MouseLeave:
		w.captured = false
		return w.apply(ctx, w.model.Leave())
	}

	return timelinemodel.NewEffects()
}

/* handleWheel handles a wheel event in widget-local coordinates. */
func (w *timelineWidget) handleWheel(ctx widget.Context, e *event.WheelEvent, local geometry.Point) timelinemodel.Effects {
	if e.Delta.Y == 0 {
		return timelinemodel.NewEffects()
	}

	if snapshot := w.model.Snapshot(); snapshot.RangeEnd <= snapshot.RangeStart {
		/* Nothing to zoom into: let a surrounding scroll view take the wheel. */
		return timelinemodel.NewEffects()
	}

	/* QWheelEvent::angleDelta().y() is positive for a wheel rotated away from
	 * the user and gogpu reports the same motion as a negative Delta.Y. The
	 * model only reads the sign. */
	delta := -1
	if e.Delta.Y < 0 {
		delta = 1
	}

	return w.apply(ctx, w.model.Wheel(delta, int(math.Round(float64(local.X))), w.width))
}

/* apply updates the cursor and hands the effects to the panel. */
func (w *timelineWidget) apply(ctx widget.Context, effects timelinemodel.Effects) timelinemodel.Effects {
	if ctx != nil {
		switch effects.Cursor {
		case timelinemodel.CursorPointing:
			ctx.SetCursor(widget.CursorPointer)
		case timelinemodel.CursorClosedHand:
			ctx.SetCursor(widget.CursorMove)
		}
	}

	if w.notify != nil {
		w.notify(effects)
	}

	return effects
}

/* --------------------------------------------------------------- mapping */

func timelineNowMs() int64 {
	return time.Since(timelineEpoch).Milliseconds()
}

/* timelineButton maps a gogpu mouse button onto the Qt value the model expects. */
func timelineButton(button event.Button) int {
	switch button {
	case event.ButtonLeft:
		return timelinemodel.ButtonLeft
	case event.ButtonRight:
		return timelinemodel.ButtonRight
	default:
		return 0
	}
}

func timelineButtons(buttons event.ButtonState) int {
	mask := 0
	if buttons&event.ButtonStateLeft != 0 {
		mask |= timelinemodel.ButtonsLeft
	}
	if buttons&event.ButtonStateRight != 0 {
		mask |= timelinemodel.ButtonsRight
	}
	return mask
}

func timelineModifiers(modifiers event.Modifiers) int {
	if modifiers.Has(event.ModShift) {
		return timelinemodel.ShiftModifier
	}
	return 0
}
