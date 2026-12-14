package panel

import (
	"github.com/gogpu/ui/event"
	"github.com/gogpu/ui/geometry"
	"github.com/gogpu/ui/widget"
)

func (s *replaySurface) Event(ctx widget.Context, e event.Event) bool {
	switch ev := e.(type) {
	case *event.MouseEvent:
		return s.handleMouseEvent(ctx, ev)
	case *event.WheelEvent:
		return s.handleWheelEvent(ctx, ev)
	}
	return false
}

func (s *replaySurface) handleMouseEvent(ctx widget.Context, e *event.MouseEvent) bool {
	if e == nil {
		return false
	}
	switch e.MouseType {
	case event.MouseLeave:
		return s.handleMouseLeave(ctx, e)
	case event.MouseMove, event.MouseDrag:
		return s.handleMouseMove(ctx, e)
	case event.MousePress:
		return s.handleMousePress(ctx, e)
	case event.MouseRelease:
		return s.handleMouseRelease(ctx, e)
	case event.MouseDoubleClick:
		return s.handleMouseDoubleClick(ctx, e)
	}
	return false
}

func (s *replaySurface) handleMouseLeave(ctx widget.Context, e *event.MouseEvent) bool {
	s.mu.Lock()
	layout := s.layout
	s.hoverControl = ctrlNone
	s.pressedControl = ctrlNone
	s.hoverRow = -1
	s.pressedRow = -1
	s.hoverDelete = false
	s.pressedDelete = false
	s.scrollbarDrag = false
	s.mu.Unlock()

	if s.timeline != nil {
		local := geometry.Pt(e.Position.X-layout.timeline.Min.X, e.Position.Y-layout.timeline.Min.Y)
		_ = s.timeline.handleMouse(ctx, e, local)
	}
	s.invalidate()
	return true
}

func (s *replaySurface) handleMouseMove(ctx widget.Context, e *event.MouseEvent) bool {
	pos := e.Position

	s.mu.Lock()
	layout := s.layout
	if s.scrollbarDrag {
		maxScroll, thumb, visible := s.scrollMetricsLocked()
		if visible && maxScroll > 0 {
			list := layout.list
			travel := list.Height() - thumb.Height()
			if travel > 0 {
				thumbY := pos.Y - s.scrollDragOff
				if thumbY < list.Min.Y {
					thumbY = list.Min.Y
				}
				maxThumbY := list.Min.Y + travel
				if thumbY > maxThumbY {
					thumbY = maxThumbY
				}
				s.scroll = ((thumbY - list.Min.Y) / travel) * maxScroll
				s.clampScrollLocked()
			}
		}
		s.mu.Unlock()
		s.invalidate()
		if ctx != nil {
			ctx.SetCursor(widget.CursorPointer)
		}
		return true
	}

	inTimeline := s.timeline != nil && (s.timeline.captured || pointInRect(pos, layout.timeline))
	if inTimeline {
		local := geometry.Pt(pos.X-layout.timeline.Min.X, pos.Y-layout.timeline.Min.Y)
		s.mu.Unlock()
		s.timeline.handleMouse(ctx, e, local)
		return true
	}

	hoverControl := s.controlAtLocked(pos)
	hoverRow, hoverDelete := s.rowHitLocked(pos)
	overList := !s.collapsed && pointInRect(pos, layout.list)

	changed := false
	if s.hoverControl != hoverControl {
		s.hoverControl = hoverControl
		changed = true
	}
	if s.hoverRow != hoverRow || s.hoverDelete != hoverDelete {
		s.hoverRow = hoverRow
		s.hoverDelete = hoverDelete
		changed = true
	}
	s.mu.Unlock()

	if changed {
		s.invalidate()
	}
	if ctx != nil {
		if hoverControl != ctrlNone || hoverRow >= 0 || overList {
			ctx.SetCursor(widget.CursorPointer)
		} else {
			ctx.SetCursor(widget.CursorDefault)
		}
	}
	return true
}

func (s *replaySurface) handleMousePress(ctx widget.Context, e *event.MouseEvent) bool {
	if e.Button != event.ButtonLeft {
		return false
	}
	pos := e.Position

	s.mu.Lock()
	layout := s.layout
	if s.timeline != nil && pointInRect(pos, layout.timeline) {
		local := geometry.Pt(pos.X-layout.timeline.Min.X, pos.Y-layout.timeline.Min.Y)
		s.mu.Unlock()
		s.timeline.handleMouse(ctx, e, local)
		return true
	}

	ctrl := s.controlAtLocked(pos)
	row, del := s.rowHitLocked(pos)

	s.pressedControl = ctrl
	s.pressedRow = -1
	s.pressedDelete = false
	s.hoverControl = ctrl
	s.hoverRow = -1
	s.hoverDelete = false
	if ctrl == ctrlNone && row >= 0 {
		s.pressedRow = row
		s.pressedDelete = del
		s.hoverRow = row
		s.hoverDelete = del
	}

	if ctrl == ctrlNone && row < 0 && !s.collapsed && len(s.rows) > 0 && pointInRect(pos, layout.list) {
		maxScroll, thumb, visible := s.scrollMetricsLocked()
		if visible && maxScroll > 0 {
			if pos.X >= thumb.Min.X && pos.X <= thumb.Min.X+thumb.Width() {
				if pointInRect(pos, thumb) {
					s.scrollbarDrag = true
					s.scrollDragOff = pos.Y - thumb.Min.Y
				} else {
					list := layout.list
					travel := list.Height() - thumb.Height()
					if travel > 0 {
						thumbY := pos.Y - thumb.Height()/2
						if thumbY < list.Min.Y {
							thumbY = list.Min.Y
						}
						if thumbY > list.Min.Y+travel {
							thumbY = list.Min.Y + travel
						}
						s.scroll = ((thumbY - list.Min.Y) / travel) * maxScroll
						s.clampScrollLocked()
						s.scrollbarDrag = true
						s.scrollDragOff = thumb.Height() / 2
					}
				}
			}
		}
	}
	interactive := s.hoverControl != ctrlNone || s.hoverRow >= 0 || s.scrollbarDrag
	s.mu.Unlock()

	s.invalidate()
	if ctx != nil && interactive {
		ctx.SetCursor(widget.CursorPointer)
	}
	return true
}

func (s *replaySurface) handleMouseRelease(ctx widget.Context, e *event.MouseEvent) bool {
	pos := e.Position

	s.mu.Lock()
	layout := s.layout
	timelineActive := s.timeline != nil && (s.timeline.captured || pointInRect(pos, layout.timeline))
	pressedControl := s.pressedControl
	pressedRow := s.pressedRow
	pressedDelete := s.pressedDelete
	s.pressedControl = ctrlNone
	s.pressedRow = -1
	s.pressedDelete = false
	s.scrollbarDrag = false

	hoverControl := s.controlAtLocked(pos)
	hoverRow, hoverDelete := s.rowHitLocked(pos)
	s.hoverControl = hoverControl
	s.hoverRow = hoverRow
	s.hoverDelete = hoverDelete
	s.mu.Unlock()

	if timelineActive && s.timeline != nil {
		local := geometry.Pt(pos.X-layout.timeline.Min.X, pos.Y-layout.timeline.Min.Y)
		s.timeline.handleMouse(ctx, e, local)
		return true
	}

	if pressedControl != ctrlNone {
		if pressedControl == hoverControl {
			s.performControl(pressedControl, ctx)
		}
	} else if pressedRow >= 0 && pressedRow == hoverRow && pressedDelete == hoverDelete {
		if pressedDelete {
			s.session.removeSelection(pressedRow)
		} else {
			s.selectRow(pressedRow)
		}
	}

	s.invalidate()
	if ctx != nil {
		if hoverControl != ctrlNone || hoverRow >= 0 {
			ctx.SetCursor(widget.CursorPointer)
		} else {
			ctx.SetCursor(widget.CursorDefault)
		}
	}
	return true
}

func (s *replaySurface) handleMouseDoubleClick(ctx widget.Context, e *event.MouseEvent) bool {
	pos := e.Position
	s.mu.Lock()
	layout := s.layout
	inTimeline := s.timeline != nil && pointInRect(pos, layout.timeline)
	s.mu.Unlock()
	if inTimeline {
		local := geometry.Pt(pos.X-layout.timeline.Min.X, pos.Y-layout.timeline.Min.Y)
		s.timeline.handleMouse(ctx, e, local)
		return true
	}
	return false
}

func (s *replaySurface) handleWheelEvent(ctx widget.Context, e *event.WheelEvent) bool {
	if e == nil {
		return false
	}
	pos := e.Position

	s.mu.Lock()
	layout := s.layout
	inTimeline := s.timeline != nil && pointInRect(pos, layout.timeline)
	inList := !s.collapsed && pointInRect(pos, layout.list)
	s.mu.Unlock()

	if inTimeline {
		local := geometry.Pt(pos.X-layout.timeline.Min.X, pos.Y-layout.timeline.Min.Y)
		s.timeline.handleWheel(ctx, e, local)
		return true
	}

	if inList {
		delta := e.Delta.Y
		if delta > 3 {
			delta = 3
		}
		if delta < -3 {
			delta = -3
		}
		if delta == 0 {
			return true
		}
		s.mu.Lock()
		_, _, visible := s.scrollMetricsLocked()
		if visible {
			s.scroll += delta * rowStep
			s.clampScrollLocked()
			s.mu.Unlock()
			s.invalidate()
			return true
		}
		s.mu.Unlock()
		return true
	}
	return false
}

/* ----------------------------------------------------------------- actions */

func (s *replaySurface) performControl(ctrl int, ctx widget.Context) {
	if s.session == nil {
		return
	}
	switch ctrl {
	case ctrlPower:
		s.session.toggleBuffer()
	case ctrlCollapse:
		s.mu.Lock()
		next := !s.collapsed
		s.collapsed = next
		s.scroll = 0
		if s.layoutValid {
			s.computeLayoutLocked()
		}
		s.mu.Unlock()
		s.session.setCollapsed(next)
		s.MarkNeedsLayout()
		s.invalidate()
	case ctrlClear:
		s.session.clearSelections()
	case ctrlPrev:
		s.session.seekToKeyframe(false)
	case ctrlPlay:
		s.session.togglePlayback()
	case ctrlNext:
		s.session.seekToKeyframe(true)
	case ctrlExportSeparate:
		s.session.exportSelections(exportSeparate)
	case ctrlExportMerge:
		s.session.exportSelections(exportMerge)
	case ctrlExportAll:
		s.session.exportAll()
	}
	_ = ctx
}

func (s *replaySurface) selectRow(index int) {
	if s.session == nil {
		return
	}
	effects := s.session.timeline.SetHighlighted(index)
	s.refreshFromTimeline(effects)
	s.session.syncControls()
}

/* --------------------------------------------------------------- hit tests */

func (s *replaySurface) controlAtLocked(pos geometry.Point) int {
	l := s.layout
	if pointInRect(pos, l.power) {
		return ctrlPower
	}
	if pointInRect(pos, l.collapse) {
		return ctrlCollapse
	}
	if pointInRect(pos, l.transportPrev) && s.snapshot.CanSeekKeyframe {
		return ctrlPrev
	}
	if pointInRect(pos, l.transportPlay) && s.snapshot.CanPlay {
		return ctrlPlay
	}
	if pointInRect(pos, l.transportNext) && s.snapshot.CanSeekKeyframe {
		return ctrlNext
	}
	if s.collapsed {
		return ctrlNone
	}
	if pointInRect(pos, l.clear) && s.snapshot.CanClear {
		return ctrlClear
	}
	if pointInRect(pos, l.exportSeparate) && s.snapshot.CanExportSeparate {
		return ctrlExportSeparate
	}
	if pointInRect(pos, l.exportMerge) && s.snapshot.CanExportMerge {
		return ctrlExportMerge
	}
	if pointInRect(pos, l.exportAll) && s.snapshot.CanExportAll {
		return ctrlExportAll
	}
	return ctrlNone
}

func (s *replaySurface) rowHitLocked(pos geometry.Point) (int, bool) {
	if s.collapsed || len(s.rows) == 0 {
		return -1, false
	}
	list := s.layout.list
	if list.Width() <= 0 || list.Height() <= 0 || !pointInRect(pos, list) {
		return -1, false
	}

	rowW := list.Width()
	if s.scrollbarVisibleLocked() {
		rowW -= 8
	}
	if rowW < 1 {
		return -1, false
	}

	rel := pos.Y - list.Min.Y - rowSpacing + s.scroll
	if rel < 0 {
		return -1, false
	}
	idx := int(rel / rowStep)
	if idx < 0 || idx >= len(s.rows) {
		return -1, false
	}

	rowTop := list.Min.Y + rowSpacing + float32(idx)*rowStep - s.scroll
	if pos.Y < rowTop || pos.Y > rowTop+rowHeight {
		return -1, false
	}
	rowRight := list.Min.X + rowW
	if pos.X < list.Min.X || pos.X > rowRight {
		return -1, false
	}
	return idx, pos.X >= rowRight-20
}

func (s *replaySurface) scrollMetricsLocked() (maxScroll float32, thumb geometry.Rect, visible bool) {
	list := s.layout.list
	if list.Width() <= 0 || list.Height() <= 0 {
		return 0, geometry.Rect{}, false
	}
	contentH := s.listContentHeightLocked()
	if contentH <= list.Height() {
		return 0, geometry.Rect{}, false
	}

	maxScroll = contentH - list.Height()
	thumbH := list.Height() * list.Height() / contentH
	if thumbH < 20 {
		thumbH = 20
	}
	if thumbH > list.Height() {
		thumbH = list.Height()
	}

	st := s.scroll
	if st < 0 {
		st = 0
	}
	if st > maxScroll {
		st = maxScroll
	}
	thumbY := list.Min.Y
	if maxScroll > 0 {
		thumbY += (list.Height() - thumbH) * (st / maxScroll)
	}
	trackX := s.layout.selections.Max.X - 10 - 6
	thumb = geometry.NewRect(trackX, thumbY, 6, thumbH)
	return maxScroll, thumb, true
}
