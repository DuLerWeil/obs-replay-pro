package panel

import (
	"image"
	"math"
	"sync"

	"github.com/gogpu/ui/geometry"
	"github.com/gogpu/ui/widget"

	"github.com/DuLerWeil/obs-replay-pro/core/internal/dockmodel"
	"github.com/DuLerWeil/obs-replay-pro/core/internal/timelinemodel"
)

const (
	ctrlNone = iota
	ctrlPower
	ctrlCollapse
	ctrlClear
	ctrlPrev
	ctrlPlay
	ctrlNext
	ctrlExportSeparate
	ctrlExportMerge
	ctrlExportAll
)

const (
	iconPrev = iota
	iconPlay
	iconPause
	iconNext
)

const (
	rowHeight  = float32(22)
	rowStep    = float32(24)
	rowSpacing = float32(1)
)

type surfaceLayout struct {
	preview      geometry.Rect
	selections   geometry.Rect
	timelineCard geometry.Rect
	timeline     geometry.Rect
	power        geometry.Rect
	collapse     geometry.Rect
	clear        geometry.Rect
	list         geometry.Rect
	status       geometry.Rect

	transportPrev geometry.Rect
	transportPlay geometry.Rect
	transportNext geometry.Rect

	exportSeparate geometry.Rect
	exportMerge    geometry.Rect
	exportAll      geometry.Rect
}

type replaySurface struct {
	*widget.WidgetBase

	rt      *panelRuntime
	session *Session
	texts   panelTexts

	timeline *timelineWidget

	mu sync.Mutex

	width, height float32
	layout        surfaceLayout
	layoutValid   bool
	shown         bool

	frame        *image.RGBA
	frameGen     uint64
	frameRetired []byte
	status       string
	rows         []dockmodel.Row
	highlighted  int
	scroll       float32
	snapshot     dockmodel.Snapshot
	collapsed    bool

	previewScaled   *image.RGBA
	previewGen      uint64
	previewW        int
	previewH        int
	previewTaps     []previewTap
	previewTapsSrcW int
	previewTapsDstW int

	hoverControl   int
	pressedControl int
	hoverRow       int
	pressedRow     int
	hoverDelete    bool
	pressedDelete  bool
	scrollbarDrag  bool
	scrollDragOff  float32
}

func newReplaySurface(rt *panelRuntime, session *Session) *replaySurface {
	s := &replaySurface{
		WidgetBase: widget.NewWidgetBase(),
		rt:         rt,
		session:    session,
		texts:      readPanelTexts(session.host),
		hoverRow:   -1,
		pressedRow: -1,
	}
	s.SetSelf(s)

	s.collapsed = session.collapsed
	s.snapshot = session.dock.Snapshot()
	s.rows = session.dock.Rows()
	s.highlighted = session.timeline.Snapshot().Highlighted
	s.timeline = newTimelineWidget(session.timeline, true, s.handleTimelineEffects)
	return s
}

func (s *replaySurface) invalidate() {
	s.SetNeedsRedraw(true)
	if s.rt != nil {
		s.rt.requestRedraw()
	}
}

func (s *replaySurface) resetInteraction() {
	s.mu.Lock()
	s.hoverControl = ctrlNone
	s.pressedControl = ctrlNone
	s.hoverRow = -1
	s.pressedRow = -1
	s.hoverDelete = false
	s.pressedDelete = false
	s.scrollbarDrag = false
	s.mu.Unlock()
}

func (s *replaySurface) setVisible(shown bool) {
	s.mu.Lock()
	s.shown = shown
	s.mu.Unlock()
	if !shown {
		s.resetInteraction()
	}
	s.invalidate()
}

/* --------------------------------------------------------------- view impl */

func (s *replaySurface) visible() bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.shown
}

func (s *replaySurface) setInterval(milliseconds int) {
	if s.rt != nil {
		s.rt.setInterval(milliseconds)
	}
}

// acquireFrameBuffer hands the decoder a buffer to write the next frame into.
// The previous frame's pixels are recycled so playback does not allocate a
// full-size image every frame.
func (s *replaySurface) acquireFrameBuffer(size int) []byte {
	if size <= 0 {
		return nil
	}
	s.mu.Lock()
	buf := s.frameRetired
	s.frameRetired = nil
	s.mu.Unlock()
	if cap(buf) >= size {
		return buf[:size]
	}
	return make([]byte, size)
}

func (s *replaySurface) setFrame(frame *image.RGBA) {
	s.mu.Lock()
	if s.frame != nil && len(s.frame.Pix) > 0 {
		s.frameRetired = s.frame.Pix[:cap(s.frame.Pix)]
	}
	s.frame = frame
	s.frameGen++
	s.previewGen = 0
	s.mu.Unlock()
	s.invalidate()
}

func (s *replaySurface) clearFrame() {
	s.mu.Lock()
	changed := s.frame != nil
	if s.frame != nil && len(s.frame.Pix) > 0 {
		s.frameRetired = s.frame.Pix[:cap(s.frame.Pix)]
	}
	s.frame = nil
	s.frameGen++
	s.previewGen = 0
	s.mu.Unlock()
	if changed {
		s.invalidate()
	}
}

func (s *replaySurface) setStatus(text string) {
	s.mu.Lock()
	if s.status == text {
		s.mu.Unlock()
		return
	}
	s.status = text
	relayout := s.layoutValid
	if relayout {
		s.computeLayoutLocked()
	}
	s.mu.Unlock()
	if relayout {
		s.MarkNeedsLayout()
	}
	s.invalidate()
}

func (s *replaySurface) setRange(startUsec, endUsec int64) {
	if s.session == nil {
		return
	}
	effects := s.session.timeline.SetRange(startUsec, endUsec, timelineNowMs())
	s.refreshFromTimeline(effects)
}

func (s *replaySurface) setPlayhead(usec int64) {
	if s.session == nil {
		return
	}
	effects := s.session.timeline.SetPlayhead(usec)
	s.refreshFromTimeline(effects)
}

func (s *replaySurface) setMaxDuration(usec int64) {
	if s.session == nil {
		return
	}
	effects := s.session.timeline.SetMaxDuration(usec)
	s.refreshFromTimeline(effects)
}

func (s *replaySurface) resetZoom() {
	if s.session == nil {
		return
	}
	effects := s.session.timeline.ResetZoom()
	s.refreshFromTimeline(effects)
}

func (s *replaySurface) rowsChanged() {
	if s.session == nil {
		return
	}
	rows := s.session.dock.Rows()
	highlighted := s.session.timeline.Snapshot().Highlighted

	s.mu.Lock()
	changed := s.highlighted != highlighted || !rowsEqual(s.rows, rows)
	s.rows = rows
	s.highlighted = highlighted
	s.mu.Unlock()
	if changed {
		s.invalidate()
	}
}

func rowsEqual(a, b []dockmodel.Row) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func (s *replaySurface) syncControls(snapshot dockmodel.Snapshot) {
	collapsed := false
	if s.session != nil {
		collapsed = s.session.collapsed
	}

	s.mu.Lock()
	changed := s.snapshot != snapshot
	s.snapshot = snapshot
	collapsedChanged := s.collapsed != collapsed
	if collapsedChanged {
		s.collapsed = collapsed
		if s.layoutValid {
			s.computeLayoutLocked()
		}
	}
	s.mu.Unlock()

	if collapsedChanged {
		s.MarkNeedsLayout()
	}
	if changed || collapsedChanged {
		s.invalidate()
	}
}

/* -------------------------------------------------------- timeline effects */

func timelineEffectsChanged(effects timelinemodel.Effects) bool {
	return effects.Changed || effects.PlayheadChanged || effects.SelectionsChanged ||
		effects.GoLive || effects.MarkerClicked || effects.Cursor != timelinemodel.CursorUnchanged
}

func (s *replaySurface) refreshFromTimeline(effects timelinemodel.Effects) {
	if effects.SelectionsChanged {
		s.rowsChanged()
	}
	if !timelineEffectsChanged(effects) {
		return
	}
	s.updateHighlighted()
	s.invalidate()
}

func (s *replaySurface) updateHighlighted() {
	if s.session == nil {
		return
	}
	h := s.session.timeline.Snapshot().Highlighted
	s.mu.Lock()
	s.highlighted = h
	s.mu.Unlock()
}

func (s *replaySurface) handleTimelineEffects(effects timelinemodel.Effects) {
	if s.session == nil {
		return
	}
	if effects.PlayheadChanged {
		s.session.scrubTo(s.session.timeline.Snapshot().Playhead)
	}
	if effects.GoLive {
		s.session.goLive()
	}
	if effects.SelectionsChanged {
		s.rowsChanged()
		s.session.syncControls()
	}
	if effects.MarkerClicked {
		s.handleMarkerClicked()
	}
	if !timelineEffectsChanged(effects) {
		return
	}
	s.updateHighlighted()
	s.invalidate()
}

func (s *replaySurface) handleMarkerClicked() {
	if s.session == nil {
		return
	}
	usec := s.session.dock.Snapshot().Playhead
	dts, ordinal, ok := s.session.host.Keyframe(usec, keyframeNearest)
	if !ok || ordinal == invalidOrdinal {
		return
	}
	effects := s.session.timeline.MoveSelectionEndpoint(dts)
	s.refreshFromTimeline(effects)
	s.rowsChanged()
	s.session.syncControls()
}

/* ------------------------------------------------------------------ layout */

func (s *replaySurface) Layout(ctx widget.Context, constraints geometry.Constraints) geometry.Size {
	width := constraints.MaxWidth
	if width <= 0 || width >= geometry.Infinity {
		width = defaultWidth
	}
	height := constraints.MaxHeight
	if height <= 0 || height >= geometry.Infinity {
		height = defaultHeight
	}
	if constraints.MinWidth > width {
		width = constraints.MinWidth
	}
	if constraints.MinHeight > height {
		height = constraints.MinHeight
	}
	if width < 320 {
		width = 320
	}
	if height < 240 {
		height = 240
	}

	s.mu.Lock()
	s.width = width
	s.height = height
	s.computeLayoutLocked()
	s.layoutValid = true
	tl := s.layout.timeline
	s.mu.Unlock()

	if s.timeline != nil {
		s.timeline.setBounds(int(tl.Width()), int(tl.Height()))
	}
	s.SetBounds(geometry.NewRect(0, 0, width, height))
	return geometry.Sz(width, height)
}

func (s *replaySurface) computeLayoutLocked() {
	const (
		marginX       = float32(14)
		marginY       = float32(12)
		gap           = float32(10)
		timelineCardH = float32(112)
		selectionsW   = float32(240)
		selPadX       = float32(10)
		selPadTop     = float32(9)
		selPadBottom  = float32(10)
		headerH       = float32(20)
		buttonsH      = float32(28)
		buttonsGap    = float32(6)
	)

	width, height := s.width, s.height
	if width < 1 {
		width = defaultWidth
	}
	if height < 1 {
		height = defaultHeight
	}

	contentW := width - marginX*2
	contentH := height - marginY*2
	if contentW < 1 {
		contentW = 1
	}
	if contentH < 1 {
		contentH = 1
	}

	cardH := timelineCardH
	if cardH > contentH {
		cardH = contentH
	}
	bodyH := contentH - cardH - gap
	if bodyH < 0 {
		bodyH = 0
	}

	previewW := contentW
	var selRect geometry.Rect
	if !s.collapsed {
		previewW = contentW - selectionsW - gap
		if previewW < 120 {
			previewW = 120
		}
		selRect = geometry.NewRect(marginX+previewW+gap, marginY, selectionsW, bodyH)
	}
	previewRect := geometry.NewRect(marginX, marginY, previewW, bodyH)
	cardRect := geometry.NewRect(marginX, marginY+bodyH+gap, contentW, cardH)

	innerCardW := contentW - 20
	if innerCardW < 1 {
		innerCardW = 1
	}
	tlH := float32(56)
	if tlH > cardH-8-8-6 {
		tlH = cardH - 8 - 8 - 6
	}
	if tlH < 1 {
		tlH = 1
	}
	tlRect := geometry.NewRect(cardRect.Min.X+10, cardRect.Min.Y+8, innerCardW, tlH)

	rowY := tlRect.Max.Y + 6
	rowH := float32(34)
	if rowY+rowH > cardRect.Max.Y-4 {
		rowH = cardRect.Max.Y - 4 - rowY
		if rowH < 24 {
			rowH = 24
		}
	}
	smallSize := float32(28)
	playSize := float32(34)
	totalRowW := smallSize + buttonsGap + playSize + buttonsGap + smallSize
	startX := cardRect.Min.X + (cardRect.Width()-totalRowW)/2
	prevRect := geometry.NewRect(startX, rowY+(rowH-smallSize)/2, smallSize, smallSize)
	playRect := geometry.NewRect(startX+smallSize+buttonsGap, rowY+(rowH-playSize)/2, playSize, playSize)
	nextRect := geometry.NewRect(playRect.Max.X+buttonsGap, rowY+(rowH-smallSize)/2, smallSize, smallSize)

	layout := surfaceLayout{
		preview:       previewRect,
		selections:    selRect,
		timelineCard:  cardRect,
		timeline:      tlRect,
		power:         geometry.NewRect(previewRect.Min.X+10, previewRect.Min.Y+10, 18, 18),
		collapse:      geometry.NewRect(previewRect.Max.X-10-26, previewRect.Min.Y+10, 26, 26),
		transportPrev: prevRect,
		transportPlay: playRect,
		transportNext: nextRect,
	}

	if !s.collapsed && selRect.Width() > 0 && selRect.Height() > 0 {
		innerX := selRect.Min.X + selPadX
		innerW := selRect.Width() - selPadX*2
		if innerW < 1 {
			innerW = 1
		}
		top := selRect.Min.Y + selPadTop
		bottom := selRect.Max.Y - selPadBottom
		if bottom < top {
			bottom = top
		}

		btnW := (innerW - buttonsGap*2) / 3
		btnsY := bottom - buttonsH
		layout.exportSeparate = geometry.NewRect(innerX, btnsY, btnW, buttonsH)
		layout.exportMerge = geometry.NewRect(innerX+btnW+buttonsGap, btnsY, btnW, buttonsH)
		layout.exportAll = geometry.NewRect(innerX+(btnW+buttonsGap)*2, btnsY, btnW, buttonsH)

		clearW := approxTextWidth(s.texts.clear, 12, true) + 10
		if clearW < 30 {
			clearW = 30
		}
		layout.clear = geometry.NewRect(innerX+innerW-clearW, top, clearW, headerH)

		statusLines := wrapLinesApprox(s.status, innerW, 11)
		statusH := float32(len(statusLines)) * labelLineHeight(11)
		statusTop := btnsY - 8 - statusH
		if statusH > 0 {
			layout.status = geometry.NewRect(innerX, statusTop, innerW, statusH)
		}

		listTop := top + headerH + 8
		listBottom := btnsY - 8
		if statusH > 0 {
			listBottom = statusTop - 6
		}
		if listBottom < listTop {
			listBottom = listTop
		}
		layout.list = geometry.NewRect(innerX, listTop, innerW, listBottom-listTop)
	}

	s.layout = layout
}

func (s *replaySurface) listContentHeightLocked() float32 {
	return float32(len(s.rows))*rowStep + 2
}

func (s *replaySurface) scrollbarVisibleLocked() bool {
	list := s.layout.list
	return list.Height() > 0 && s.listContentHeightLocked() > list.Height()
}

func (s *replaySurface) clampScrollLocked() {
	list := s.layout.list
	contentH := s.listContentHeightLocked()
	maxScroll := contentH - list.Height()
	if maxScroll < 0 {
		maxScroll = 0
	}
	if s.scroll < 0 {
		s.scroll = 0
	}
	if s.scroll > maxScroll {
		s.scroll = maxScroll
	}
}

/* ------------------------------------------------------------ preview cache */

type previewTap struct {
	x0  int
	x1  int
	wx1 uint32
}

// previewImageLocked scales the decoded frame into the preview box. It works
// straight on the pixel slices with fixed-point bilinear weights and reuses
// both the destination image and the horizontal sampling taps, because this
// runs for every playback frame.
func (s *replaySurface) previewImageLocked(frame *image.RGBA, gen uint64, targetW, targetH int) *image.RGBA {
	if s.previewScaled != nil && s.previewGen == gen && s.previewW == targetW && s.previewH == targetH {
		return s.previewScaled
	}

	bounds := frame.Bounds()
	srcW, srcH := bounds.Dx(), bounds.Dy()
	if srcW <= 0 || srcH <= 0 || targetW <= 1 || targetH <= 1 {
		return nil
	}

	scale := float32(targetW) / float32(srcW)
	hs := float32(targetH) / float32(srcH)
	if hs < scale {
		scale = hs
	}
	dstW := int(float32(srcW) * scale)
	dstH := int(float32(srcH) * scale)
	if dstW < 1 {
		dstW = 1
	}
	if dstH < 1 {
		dstH = 1
	}

	dst := s.previewScaled
	if dst == nil || dst.Bounds().Dx() != dstW || dst.Bounds().Dy() != dstH {
		dst = image.NewRGBA(image.Rect(0, 0, dstW, dstH))
	}
	taps := s.previewXTapsLocked(srcW, dstW)

	srcPix := frame.Pix
	srcStride := frame.Stride
	base := frame.PixOffset(bounds.Min.X, bounds.Min.Y)
	dstPix := dst.Pix
	dstStride := dst.Stride
	invDstH := float32(srcH) / float32(dstH)

	for y := 0; y < dstH; y++ {
		sy := (float32(y)+0.5)*invDstH - 0.5
		y0 := int(math.Floor(float64(sy)))
		fy := sy - float32(y0)
		y1 := y0 + 1
		if y0 < 0 {
			y0 = 0
		}
		if y0 >= srcH {
			y0 = srcH - 1
		}
		if y1 < 0 {
			y1 = 0
		}
		if y1 >= srcH {
			y1 = srcH - 1
		}
		wy1 := uint32(fy*256 + 0.5)
		if wy1 > 256 {
			wy1 = 256
		}
		wy0 := uint32(256) - wy1

		row0 := base + y0*srcStride
		row1 := base + y1*srcStride
		drow := y * dstStride
		for x := 0; x < dstW; x++ {
			tap := taps[x]
			wx1 := tap.wx1
			wx0 := uint32(256) - wx1
			p00 := row0 + tap.x0*4
			p10 := row0 + tap.x1*4
			p01 := row1 + tap.x0*4
			p11 := row1 + tap.x1*4
			w00 := wx0 * wy0
			w10 := wx1 * wy0
			w01 := wx0 * wy1
			w11 := wx1 * wy1

			d := drow + x*4
			for c := 0; c < 4; c++ {
				v := uint32(srcPix[p00+c])*w00 + uint32(srcPix[p10+c])*w10 +
					uint32(srcPix[p01+c])*w01 + uint32(srcPix[p11+c])*w11
				dstPix[d+c] = byte((v + 32768) >> 16)
			}
		}
	}

	s.previewScaled = dst
	s.previewGen = gen
	s.previewW = targetW
	s.previewH = targetH
	return dst
}

func (s *replaySurface) previewXTapsLocked(srcW, dstW int) []previewTap {
	if len(s.previewTaps) == dstW && s.previewTapsSrcW == srcW && s.previewTapsDstW == dstW {
		return s.previewTaps
	}

	taps := make([]previewTap, dstW)
	invDstW := float32(srcW) / float32(dstW)
	for x := 0; x < dstW; x++ {
		sx := (float32(x)+0.5)*invDstW - 0.5
		x0 := int(math.Floor(float64(sx)))
		fx := sx - float32(x0)
		x1 := x0 + 1
		if x0 < 0 {
			x0 = 0
		}
		if x0 >= srcW {
			x0 = srcW - 1
		}
		if x1 < 0 {
			x1 = 0
		}
		if x1 >= srcW {
			x1 = srcW - 1
		}
		wx1 := uint32(fx*256 + 0.5)
		if wx1 > 256 {
			wx1 = 256
		}
		taps[x] = previewTap{x0: x0, x1: x1, wx1: wx1}
	}

	s.previewTaps = taps
	s.previewTapsSrcW = srcW
	s.previewTapsDstW = dstW
	return taps
}

/* ----------------------------------------------------------------- helpers */

func pointInRect(p geometry.Point, r geometry.Rect) bool {
	if r.Width() <= 0 || r.Height() <= 0 {
		return false
	}
	return p.X >= r.Min.X && p.X <= r.Max.X && p.Y >= r.Min.Y && p.Y <= r.Max.Y
}

func max32(a, b float32) float32 {
	if a > b {
		return a
	}
	return b
}

func rgba(r, g, b, a uint8) widget.Color {
	return widget.RGBA8(r, g, b, a)
}

func abs32(v float32) float32 {
	if v < 0 {
		return -v
	}
	return v
}
