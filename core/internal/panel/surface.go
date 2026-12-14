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

	frame       *image.RGBA
	frameGen    uint64
	status      string
	rows        []dockmodel.Row
	highlighted int
	scroll      float32
	snapshot    dockmodel.Snapshot
	collapsed   bool

	previewScaled *image.RGBA
	previewGen    uint64
	previewW      int
	previewH      int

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

func (s *replaySurface) setFrame(frame *image.RGBA) {
	s.mu.Lock()
	s.frame = frame
	s.frameGen++
	s.previewScaled = nil
	s.previewGen = 0
	s.mu.Unlock()
	s.invalidate()
}

func (s *replaySurface) clearFrame() {
	s.mu.Lock()
	changed := s.frame != nil || s.previewScaled != nil
	s.frame = nil
	s.frameGen++
	s.previewScaled = nil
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
	s.rows = rows
	s.highlighted = highlighted
	s.mu.Unlock()
	s.invalidate()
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

func (s *replaySurface) refreshFromTimeline(effects timelinemodel.Effects) {
	if effects.SelectionsChanged {
		s.rowsChanged()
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

	dst := image.NewRGBA(image.Rect(0, 0, dstW, dstH))
	for y := 0; y < dstH; y++ {
		sy := (float32(y)+0.5)*float32(srcH)/float32(dstH) - 0.5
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
		for x := 0; x < dstW; x++ {
			sx := (float32(x)+0.5)*float32(srcW)/float32(dstW) - 0.5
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

			c00 := frame.RGBAAt(bounds.Min.X+x0, bounds.Min.Y+y0)
			c10 := frame.RGBAAt(bounds.Min.X+x1, bounds.Min.Y+y0)
			c01 := frame.RGBAAt(bounds.Min.X+x0, bounds.Min.Y+y1)
			c11 := frame.RGBAAt(bounds.Min.X+x1, bounds.Min.Y+y1)

			offset := dst.PixOffset(x, y)
			dst.Pix[offset] = bilerpByte(c00.R, c10.R, c01.R, c11.R, fx, fy)
			dst.Pix[offset+1] = bilerpByte(c00.G, c10.G, c01.G, c11.G, fx, fy)
			dst.Pix[offset+2] = bilerpByte(c00.B, c10.B, c01.B, c11.B, fx, fy)
			dst.Pix[offset+3] = bilerpByte(c00.A, c10.A, c01.A, c11.A, fx, fy)
		}
	}

	s.previewScaled = dst
	s.previewGen = gen
	s.previewW = targetW
	s.previewH = targetH
	return dst
}

func bilerpByte(c00, c10, c01, c11 byte, fx, fy float32) byte {
	top := float32(c00)*(1-fx) + float32(c10)*fx
	bottom := float32(c01)*(1-fx) + float32(c11)*fx
	value := top*(1-fy) + bottom*fy
	if value < 0 {
		value = 0
	}
	if value > 255 {
		value = 255
	}
	return byte(value + 0.5)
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
