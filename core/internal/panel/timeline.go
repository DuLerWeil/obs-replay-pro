package panel

/* The timeline widget is the GOUI port of ReplayTimeline in
 * src/replay-timeline.cpp. It paints the replay cache scale and forwards every
 * pointer gesture to timelinemodel, which owns all of the interaction state:
 * this file only decides how the model's snapshot looks and how Qt-style event
 * integers are recovered from the GOUI input events. */

import (
	"math"
	"time"

	"github.com/golang-gui/goui/core/geometry"
	"github.com/golang-gui/goui/gui"
	"github.com/golang-gui/goui/layout"
	"github.com/golang-gui/goui/platform/events"
	"github.com/golang-gui/goui/platform/graphics"
	"github.com/golang-gui/goui/platform/typography"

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
	timelineLabelPointSize = 8
	timelineLabelBoxWidth  = 512
	timelineLabelBoxHeight = 64
)

/* timelineEpoch anchors the model's millisecond clock. It is read, never
 * written, so timestamps stay monotonic and comparable across widget rebuilds
 * of the same model. */
var timelineEpoch = time.Now()

/* ------------------------------------------------------------------ colours */

/* timelineColor is a straight (non-premultiplied) colour; the alpha is applied
 * when the colour becomes a brush. */
type timelineColor struct {
	r, g, b byte
}

func (c timelineColor) solid() graphics.Color {
	return graphics.RGBA(c.r, c.g, c.b, 0xff)
}

func (c timelineColor) alpha(alpha byte) graphics.Color {
	return graphics.RGBA(c.r, c.g, c.b, alpha)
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

/* timelineRun is one laid-out label. Runs are created inside Paint and released
 * before it returns: the typography context owns their native resources. */
type timelineRun struct {
	layout typography.TextLayout
	width  float32
	height float32
}

func (w *timelineWidget) newRun(text string, color graphics.Color) timelineRun {
	if w.typo == nil || text == "" {
		return timelineRun{}
	}

	layout, err := w.typo.NewTextLayout(text, typography.TextFormat{
		Font: typography.FontInfo{
			Size:   timelineLabelPointSize,
			Weight: typography.FontWeightBold,
		},
		WrapMode:  typography.WrapNone,
		TextColor: color,
	}, timelineLabelBoxWidth, timelineLabelBoxHeight)
	if err != nil || layout == nil {
		return timelineRun{}
	}

	width, height := layout.MeasureSize()
	return timelineRun{layout: layout, width: width, height: height}
}

func (r timelineRun) valid() bool {
	return r.layout != nil
}

func (r timelineRun) release() {
	if r.layout != nil {
		r.layout.Destroy()
	}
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
func (r timelineRun) draw(p gui.Painter, left, bottom float32) {
	if !r.valid() {
		return
	}
	p.DrawTextLayout(geometry.Point{X: left, Y: bottom - r.height}, r.layout)
}

/* ------------------------------------------------------------------ widget */

// timelineWidget draws the cache timeline and forwards pointer input to the
// model. It owns no state of its own beyond what the model reports.
type timelineWidget struct {
	gui.WidgetBase
	model   *timelinemodel.Model
	typo    typography.Context
	notify  func(timelinemodel.Effects)
	palette timelinePalette
}

// newTimelineWidget wraps model for painting. notify is called with every
// effect the model reports so the panel can react (repaint, rebuild the
// selection list, follow a marker click). dark selects the colour set.
func newTimelineWidget(model *timelinemodel.Model, typo typography.Context, dark bool, notify func(timelinemodel.Effects)) *timelineWidget {
	w := &timelineWidget{
		model:   model,
		typo:    typo,
		notify:  notify,
		palette: timelinePaletteFor(dark),
	}

	w.SetMinSize(geometry.Size{Height: timelineMinHeight})
	w.SetCursor(gui.CursorPointing)

	/* A click controller only reports one button, so the right button needs its
	 * own: it pans the zoomed axis and closes the clip on a double click. */
	left := gui.NewClickEventController()
	left.ConnectPressed(w.pressed)
	left.ConnectReleased(w.released)
	w.AddEventController(left)

	right := gui.NewClickEventController()
	right.SetButton(events.PointerButtonRight)
	right.ConnectPressed(w.pressed)
	right.ConnectReleased(w.released)
	w.AddEventController(right)

	motion := gui.NewMotionEventController()
	motion.ConnectMotion(w.moved)
	motion.ConnectHover(w.hoverChanged)
	w.AddEventController(motion)

	wheel := gui.NewWheelEventController()
	wheel.ConnectScroll(w.scrolled)
	w.AddEventController(wheel)

	return w
}

// Refresh repaints after the model changed from outside this widget.
func (w *timelineWidget) Refresh() {
	w.RequestPaint()
}

// SetDark switches the colour set after the window appearance changed.
func (w *timelineWidget) SetDark(dark bool) {
	w.palette = timelinePaletteFor(dark)
	w.RequestPaint()
}

/* --------------------------------------------------------------- measuring */

// Measure keeps the widget one ruler high and as wide as the parent allows.
func (w *timelineWidget) Measure(c layout.Constraint) layout.Measurement {
	if !w.Visible() {
		return layout.Measurement{}
	}

	width := c.Max.Width
	if width >= layout.Inf {
		width = timelinePreferredWidth
	}

	height := c.Max.Height
	if height >= layout.Inf || height > timelineMinHeight {
		height = timelineMinHeight
	}

	return layout.Measured(c.Clamp(geometry.Size{Width: width, Height: height}))
}

/* --------------------------------------------------------------- painting */

// Paint draws the card, the clips, the ruler, the groove, the buffered window,
// both markers and their readouts from a single model snapshot.
func (w *timelineWidget) Paint(p gui.Painter) {
	rect := w.Rect()
	if rect.Width < 1 || rect.Height < 1 {
		return
	}

	snapshot := w.model.Snapshot()
	width := int(math.Round(float64(rect.Width)))
	axis := timelineAxisLine(rect.Height)
	view := timelineViewOf(snapshot)
	hasRange := snapshot.RangeEnd > snapshot.RangeStart

	p.FillRoundRect(geometry.Rect(0, 0, rect.Width, rect.Height), timelineCardRadius, w.palette.card.solid())

	/* Clips are translucent bands behind the groove, so the axis stays on top. */
	if hasRange {
		w.drawSelections(p, snapshot, width, axis)
	}

	/* Ticks first: the groove then covers their middle, leaving only the ends
	 * visible. */
	if view.span > 0 {
		w.drawRuler(p, snapshot, view, width, axis)
	}

	groove := geometry.Rect(
		timelinemodel.GrooveMargin,
		axis-timelineGrooveHeight/2,
		float32(max(1, width-timelinemodel.GrooveInset)),
		timelineGrooveHeight,
	)
	p.FillRoundRect(groove, timelineGrooveHeight/2, w.palette.track.solid())

	if !hasRange {
		return
	}

	/* The buffered stretch is painted in the accent colour, like the mixer's
	 * level fill. */
	bufferedLeft := w.model.PositionAtTime(snapshot.RangeStart, width)
	bufferedRight := w.model.PositionAtTime(snapshot.RangeEnd, width)
	if bufferedRight > bufferedLeft {
		p.FillRoundRect(
			geometry.Rect(float32(bufferedLeft), groove.Y, float32(bufferedRight-bufferedLeft), groove.Height),
			timelineGrooveHeight/2,
			w.palette.accent.solid(),
		)
	}

	/* Both markers are upright triangles under the axis: the buffered start in
	 * the accent colour and the playback point in the foreground colour. */
	markTop := axis + 3
	markBottom := markTop + timelinemodel.MarkerHeight
	playheadX := w.model.PositionAtTime(snapshot.Playhead, width)

	w.drawMarker(p, float32(bufferedLeft), markTop, markBottom, w.palette.accent.solid())
	w.drawMarker(p, float32(playheadX), markTop, markBottom, w.palette.playhead.alpha(235))

	w.drawReadouts(p, snapshot, rect, bufferedLeft, playheadX)
}

func (w *timelineWidget) drawSelections(p gui.Painter, snapshot timelinemodel.Snapshot, width int, axis float32) {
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

		band := geometry.Rect(
			float32(left+1),
			axis-timelineSelectionHeight/2,
			float32(max(1, right-left-2)),
			timelineSelectionHeight,
		)
		p.FillRect(band, w.palette.band(index).alpha(alpha))

		if index == snapshot.Highlighted {
			p.DrawRect(band.Inset(0.5), 1, w.palette.outline.alpha(220))
		}
	}
}

func (w *timelineWidget) drawRuler(p gui.Painter, snapshot timelinemodel.Snapshot, view timelineAxisView, width int, axis float32) {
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
	tickBrush := w.palette.tick.solid()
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

		p.FillRect(geometry.Rect(float32(x), axis-timelineTickHeight/2, 1, timelineTickHeight), tickBrush)

		label := w.newRun(timelinemodel.FormatOffset(offset), labelColor)
		label.draw(p, label.left(float32(x), limit), labelBottom)
		label.release()
	}
}

func (w *timelineWidget) drawMarker(p gui.Painter, x, top, bottom float32, brush graphics.Brush) {
	path := graphics.MoveTo(x, top).
		LineTo(x-timelinemodel.MarkHalfWidth, bottom).
		LineTo(x+timelinemodel.MarkHalfWidth, bottom).
		Close()
	p.FillPath(path, brush)
}

/* drawReadouts prints how long ago each marker sits, right under it. */
func (w *timelineWidget) drawReadouts(p gui.Painter, snapshot timelinemodel.Snapshot, rect geometry.Rectangle, bufferedX, playheadX int) {
	bottom := rect.Height - timelineEdgeMargin
	color := w.palette.label.alpha(110)

	position := w.newRun(timelinemodel.FormatOffset(snapshot.RangeEnd-snapshot.Playhead), color)
	defer position.release()
	buffered := w.newRun(timelinemodel.FormatOffset(snapshot.RangeEnd-snapshot.RangeStart), color)
	defer buffered.release()

	positionLeft := position.left(float32(playheadX), rect.Width)
	bufferedLeft := buffered.left(float32(bufferedX), rect.Width)

	/* Keep the two readouts apart when the markers are close together. */
	if position.valid() && buffered.valid() &&
		bufferedLeft < positionLeft+position.width && positionLeft < bufferedLeft+buffered.width {
		bufferedLeft = positionLeft - timelineReadoutGap - buffered.width
		if bufferedLeft < timelineEdgeMargin {
			bufferedLeft = timelineEdgeMargin
		}
	}

	buffered.draw(p, bufferedLeft, bottom)
	position.draw(p, positionLeft, bottom)
}

/* ------------------------------------------------------------------- input */

func (w *timelineWidget) pressed(_ gui.EventContext, info gui.ClickInfo) {
	button := timelineButton(info.Button)
	if button == 0 {
		return
	}

	event := w.pointerEvent(info.Position, button, timelineButtons(info.Buttons), timelineModifiers(info.Modifiers))
	if button == timelinemodel.ButtonLeft && info.Count > 0 && info.Count%2 == 0 {
		/* The controller counts consecutive presses and Qt delivered every second
		 * one as its own double-click event. The right button is left to the
		 * model, which detects its double press itself. */
		w.apply(w.model.MouseDoubleClick(event))
		return
	}

	w.apply(w.model.MousePress(event))
}

func (w *timelineWidget) released(_ gui.EventContext, info gui.ClickInfo) {
	button := timelineButton(info.Button)
	if button == 0 {
		return
	}

	w.apply(w.model.MouseRelease(w.pointerEvent(info.Position, button, timelineButtons(info.Buttons), timelineModifiers(info.Modifiers))))
}

func (w *timelineWidget) moved(_ gui.EventContext, info gui.MotionInfo) {
	w.apply(w.model.MouseMove(w.pointerEvent(info.Position, 0, timelineButtons(info.Buttons), timelineModifiers(info.Modifiers))))
}

func (w *timelineWidget) hoverChanged(hovered bool) {
	if hovered {
		return
	}

	w.apply(w.model.Leave())
}

func (w *timelineWidget) scrolled(ctx gui.EventContext, info gui.WheelInfo) {
	if info.DeltaY == 0 {
		return
	}

	if snapshot := w.model.Snapshot(); snapshot.RangeEnd <= snapshot.RangeStart {
		/* Nothing to zoom into: let a surrounding scroll view take the wheel. */
		return
	}

	/* QWheelEvent::angleDelta().y() is positive for a wheel rotated away from
	 * the user and GOUI reports the same motion as a negative DeltaY. The model
	 * only reads the sign. */
	delta := -1
	if info.DeltaY < 0 {
		delta = 1
	}

	w.apply(w.model.Wheel(delta, int(math.Round(float64(info.Position.X))), w.widgetWidth()))
	ctx.StopPropagation()
}

func (w *timelineWidget) pointerEvent(position geometry.Point, button, buttons, modifiers int) timelinemodel.Event {
	return timelinemodel.Event{
		X:             int(math.Round(float64(position.X))),
		Y:             int(math.Round(float64(position.Y))),
		Width:         w.widgetWidth(),
		AxisY:         int(math.Round(float64(timelineAxisLine(w.Rect().Height)))),
		Button:        button,
		Buttons:       buttons,
		Modifiers:     modifiers,
		NowMs:         timelineNowMs(),
		DoubleClickMs: timelineDoubleClickMs,
		DragDistance:  timelineDragDistance,
	}
}

func (w *timelineWidget) widgetWidth() int {
	return int(math.Round(float64(w.Rect().Width)))
}

/* apply repaints, updates the cursor and hands the effects to the panel. */
func (w *timelineWidget) apply(effects timelinemodel.Effects) {
	if effects.Changed {
		w.RequestPaint()
	}

	switch effects.Cursor {
	case timelinemodel.CursorArrow:
		w.SetCursor(gui.CursorDefault)
	case timelinemodel.CursorPointing, timelinemodel.CursorClosedHand:
		/* GOUI has no grabbing-hand shape; the pointing hand keeps the drag
		 * affordance without a shape change. */
		w.SetCursor(gui.CursorPointing)
	}

	if w.notify != nil {
		w.notify(effects)
	}
}

/* --------------------------------------------------------------- mapping */

func timelineNowMs() int64 {
	return time.Since(timelineEpoch).Milliseconds()
}

/* timelineButton maps a GOUI pointer button onto the Qt value the model expects. */
func timelineButton(button events.PointerButton) int {
	switch button {
	case events.PointerButtonLeft:
		return timelinemodel.ButtonLeft
	case events.PointerButtonRight:
		return timelinemodel.ButtonRight
	default:
		return 0
	}
}

func timelineButtons(buttons events.PointerButtons) int {
	mask := 0
	if buttons&events.PointerButtonLeftDown != 0 {
		mask |= timelinemodel.ButtonsLeft
	}
	if buttons&events.PointerButtonRightDown != 0 {
		mask |= timelinemodel.ButtonsRight
	}
	return mask
}

func timelineModifiers(modifiers events.Modifiers) int {
	if modifiers&events.ModifierShift != 0 {
		return timelinemodel.ShiftModifier
	}
	return 0
}
