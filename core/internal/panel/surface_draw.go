package panel

import (
	"fmt"

	"github.com/gogpu/ui/geometry"
	"github.com/gogpu/ui/widget"

	"github.com/DuLerWeil/obs-replay-pro/core/internal/dockmodel"
)

func (s *replaySurface) Draw(ctx widget.Context, canvas widget.Canvas) {
	s.mu.Lock()
	defer s.mu.Unlock()

	if !s.layoutValid || s.width <= 0 || s.height <= 0 {
		if s.width <= 0 {
			s.width = defaultWidth
		}
		if s.height <= 0 {
			s.height = defaultHeight
		}
		s.computeLayoutLocked()
		s.layoutValid = true
	}

	layout := s.layout
	canvas.DrawRect(geometry.NewRect(0, 0, s.width, s.height), rgba(30, 31, 34, 255))
	s.drawPreviewLocked(canvas, layout)
	if !s.collapsed {
		s.drawSelectionsLocked(canvas, layout)
	}
	s.drawTimelineCardLocked(canvas, layout)
}

func (s *replaySurface) drawPreviewLocked(canvas widget.Canvas, layout surfaceLayout) {
	preview := layout.preview
	if preview.Width() <= 0 || preview.Height() <= 0 {
		return
	}

	const radius = float32(4)
	canvas.PushClipRoundRect(preview, radius)
	bands := 24
	for i := 0; i < bands; i++ {
		t := float32(i) / float32(bands-1)
		color := rgba(
			lerpByte(28, 14, t),
			lerpByte(29, 15, t),
			lerpByte(33, 17, t),
			255,
		)
		y := preview.Min.Y + preview.Height()*float32(i)/float32(bands)
		y2 := preview.Min.Y + preview.Height()*float32(i+1)/float32(bands)
		canvas.DrawRect(geometry.NewRect(preview.Min.X, y, preview.Width(), y2-y+0.5), color)
	}
	canvas.PopClip()

	if s.frame != nil {
		scaled := s.previewImageLocked(s.frame, s.frameGen, int(preview.Width()), int(preview.Height()))
		if scaled != nil {
			bounds := scaled.Bounds()
			sw := float32(bounds.Dx())
			sh := float32(bounds.Dy())
			x := preview.Min.X + (preview.Width()-sw)/2
			y := preview.Min.Y + (preview.Height()-sh)/2
			canvas.PushClipRoundRect(preview, radius)
			canvas.DrawImage(scaled, geometry.Pt(x, y))
			canvas.PopClip()
		}
	} else {
		lh := labelLineHeight(12)
		paintLabel(canvas, s.texts.placeholder,
			geometry.NewRect(preview.Min.X, preview.Min.Y+(preview.Height()-lh)/2, preview.Width(), lh),
			12, false, rgba(255, 255, 255, 88), widget.TextAlignCenter)
	}

	canvas.StrokeRoundRect(preview, rgba(255, 255, 255, 22), radius, 1)

	// Power light button.
	powerCenter := geometry.Pt(layout.power.Min.X+layout.power.Width()/2, layout.power.Min.Y+layout.power.Height()/2)
	active := s.snapshot.BufferActive
	fill := rgba(255, 69, 58, 255)
	ring := rgba(255, 255, 255, 70)
	if active {
		fill = rgba(50, 215, 75, 255)
		ring = fill
	} else if s.hoverControl == ctrlPower {
		ring = rgba(255, 255, 255, 180)
	}
	canvas.DrawCircle(powerCenter, 7, fill)
	canvas.StrokeCircle(powerCenter, 8, ring, 2)

	// Collapse button.
	collapse := layout.collapse
	bg := rgba(0, 0, 0, 115)
	border := rgba(255, 255, 255, 46)
	if s.hoverControl == ctrlCollapse {
		if s.pressedControl == ctrlCollapse {
			bg = rgba(242, 121, 61, 115)
			border = rgba(242, 121, 61, 175)
		} else {
			bg = rgba(0, 0, 0, 165)
			border = rgba(255, 255, 255, 105)
		}
	}
	canvas.DrawRoundRect(collapse, bg, 4)
	canvas.StrokeRoundRect(collapse, border, 4, 1)

	iconColor := rgba(233, 233, 236, 220)
	cx := collapse.Min.X + collapse.Width()/2
	cy := collapse.Min.Y + collapse.Height()/2
	dir := float32(1)
	if s.collapsed {
		dir = -1
	}
	tipX := cx + dir*3.5
	tailX := cx - dir*2.5
	canvas.DrawLine(geometry.Pt(tailX, cy-4), geometry.Pt(tipX, cy), iconColor, 1.5)
	canvas.DrawLine(geometry.Pt(tipX, cy), geometry.Pt(tailX, cy+4), iconColor, 1.5)
}

func (s *replaySurface) drawSelectionsLocked(canvas widget.Canvas, layout surfaceLayout) {
	card := layout.selections
	if card.Width() <= 0 || card.Height() <= 0 {
		return
	}

	canvas.DrawRoundRect(card, rgba(255, 255, 255, 9), 4)
	canvas.StrokeRoundRect(card, rgba(255, 255, 255, 18), 4, 1)

	headerH := float32(20)
	innerX := card.Min.X + 10
	innerW := card.Width() - 20
	top := card.Min.Y + 9

	title := s.texts.selections
	if s.snapshot.SelectionCount > 0 {
		title = fmt.Sprintf("%s (%d)", title, s.snapshot.SelectionCount)
	}
	titleRect := geometry.NewRect(innerX, top, layout.clear.Min.X-innerX-6, headerH)
	paintLabel(canvas, title, titleRect, 12, true, rgba(255, 255, 255, 120), widget.TextAlignLeft)

	clearColor := rgba(255, 255, 255, 115)
	if !s.snapshot.CanClear {
		clearColor = rgba(255, 255, 255, 45)
	} else if s.hoverControl == ctrlClear {
		clearColor = rgba(255, 156, 102, 255)
	}
	paintLabel(canvas, s.texts.clear, layout.clear, 12, true, clearColor, widget.TextAlignCenter)

	list := layout.list
	if list.Width() > 0 && list.Height() > 0 {
		if len(s.rows) == 0 {
			lh := labelLineHeight(11)
			paintLabel(canvas, s.texts.noSelections,
				geometry.NewRect(list.Min.X, list.Min.Y+(list.Height()-lh)/2, list.Width(), lh),
				11, false, rgba(255, 255, 255, 105), widget.TextAlignCenter)
		} else {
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

			showScrollbar := s.scrollbarVisibleLocked()
			rowW := list.Width()
			if showScrollbar {
				rowW -= 8
			}
			if rowW < 1 {
				rowW = 1
			}

			canvas.PushClip(list)
			for i := range s.rows {
				rowTop := list.Min.Y + rowSpacing + float32(i)*rowStep - s.scroll
				rowRect := geometry.NewRect(list.Min.X, rowTop, rowW, rowHeight)
				if rowRect.Max.Y < list.Min.Y || rowRect.Min.Y > list.Max.Y {
					continue
				}

				selected := i == s.highlighted
				hovered := s.hoverRow == i && !s.scrollbarDrag

				bg := rgba(255, 255, 255, 12)
				border := rgba(255, 255, 255, 16)
				fg := rgba(220, 220, 224, 255)
				if selected {
					bg = rgba(242, 121, 61, 70)
					border = rgba(242, 121, 61, 150)
					fg = rgba(255, 255, 255, 255)
				} else if hovered {
					bg = rgba(255, 255, 255, 20)
				}
				canvas.DrawRoundRect(rowRect, bg, 3)
				canvas.StrokeRoundRect(rowRect, border, 3, 1)

				textRect := geometry.NewRect(rowRect.Min.X+8, rowRect.Min.Y, rowRect.Width()-30, rowRect.Height())
				if textRect.Width() > 4 {
					lh := labelLineHeight(10)
					lineRect := geometry.NewRect(textRect.Min.X, rowRect.Min.Y+(rowRect.Height()-lh)/2, textRect.Width(), lh)
					canvas.PushClip(textRect)
					paintLabel(canvas, s.selectionText(s.rows[i]), lineRect, 10, false, fg, widget.TextAlignLeft)
					canvas.PopClip()
				}

				glyphColor := rgba(255, 255, 255, 110)
				if selected {
					glyphColor = rgba(255, 255, 255, 220)
				}
				if hovered && s.hoverDelete {
					glyphColor = rgba(255, 255, 255, 220)
				}
				deleteRect := geometry.NewRect(rowRect.Max.X-20, rowRect.Min.Y, 20, rowRect.Height())
				lh10 := labelLineHeight(10)
				paintLabel(canvas, "\u2715",
					geometry.NewRect(deleteRect.Min.X, rowRect.Min.Y+(rowRect.Height()-lh10)/2, deleteRect.Width(), lh10),
					10, true, glyphColor, widget.TextAlignCenter)
			}
			canvas.PopClip()

			if showScrollbar {
				if _, thumb, visible := s.scrollMetricsLocked(); visible {
					canvas.DrawRoundRect(thumb, rgba(255, 255, 255, 48), 3)
				}
			}
		}
	}

	if s.status != "" && layout.status.Width() > 0 && layout.status.Height() > 0 {
		statusColor := rgba(255, 255, 255, 105)
		if s.snapshot.ExportState == dockmodel.ExportFailed {
			statusColor = rgba(255, 120, 100, 230)
		}
		lh := labelLineHeight(11)
		lines := wrapLinesApprox(s.status, layout.status.Width(), 11)
		canvas.PushClip(layout.status)
		for i, line := range lines {
			y := layout.status.Min.Y + float32(i)*lh
			paintLabel(canvas, line,
				geometry.NewRect(layout.status.Min.X, y, layout.status.Width(), lh),
				11, false, statusColor, widget.TextAlignLeft)
		}
		canvas.PopClip()
	}

	_ = innerX
	_ = innerW
	_ = top

	drawStdButton(canvas, layout.exportSeparate, s.texts.exportSeparate,
		s.snapshot.CanExportSeparate,
		s.hoverControl == ctrlExportSeparate,
		s.pressedControl == ctrlExportSeparate)
	drawStdButton(canvas, layout.exportMerge, s.texts.exportMerge,
		s.snapshot.CanExportMerge,
		s.hoverControl == ctrlExportMerge,
		s.pressedControl == ctrlExportMerge)
	drawStdButton(canvas, layout.exportAll, s.texts.exportAll,
		s.snapshot.CanExportAll,
		s.hoverControl == ctrlExportAll,
		s.pressedControl == ctrlExportAll)
}

func (s *replaySurface) drawTimelineCardLocked(canvas widget.Canvas, layout surfaceLayout) {
	card := layout.timelineCard
	if card.Width() <= 0 || card.Height() <= 0 {
		return
	}

	canvas.DrawRoundRect(card, rgba(255, 255, 255, 9), 4)
	canvas.StrokeRoundRect(card, rgba(255, 255, 255, 18), 4, 1)

	if s.timeline != nil {
		canvas.PushTransform(layout.timeline.Min)
		s.timeline.paint(canvas)
		canvas.PopTransform()
	}

	drawTransportButton(canvas, layout.transportPrev, iconPrev,
		s.snapshot.CanSeekKeyframe,
		s.hoverControl == ctrlPrev,
		s.pressedControl == ctrlPrev)

	playIcon := iconPlay
	if s.snapshot.Playing {
		playIcon = iconPause
	}
	drawTransportButton(canvas, layout.transportPlay, playIcon,
		s.snapshot.CanPlay,
		s.hoverControl == ctrlPlay,
		s.pressedControl == ctrlPlay)

	drawTransportButton(canvas, layout.transportNext, iconNext,
		s.snapshot.CanSeekKeyframe,
		s.hoverControl == ctrlNext,
		s.pressedControl == ctrlNext)
}

func (s *replaySurface) selectionText(row dockmodel.Row) string {
	template := s.texts.selection
	span := row.SpanUsec
	if span < 0 {
		span = 0
	}
	spanText := ""
	if span >= 60_000_000 {
		spanText = formatDuration(span)
	} else {
		spanText = fmt.Sprintf("%.2fs", float64(span)/1e6)
	}
	out := template
	out = replaceFirst(out, "%1", formatDuration(row.StartUsec))
	out = replaceFirst(out, "%2", formatDuration(row.EndUsec))
	out = replaceFirst(out, "%3", spanText)
	return out
}

func replaceFirst(text, old, replacement string) string {
	for i := 0; i+len(old) <= len(text); i++ {
		if text[i:i+len(old)] == old {
			return text[:i] + replacement + text[i+len(old):]
		}
	}
	return text
}

func lerpByte(a, b byte, t float32) byte {
	value := float32(a) + (float32(b)-float32(a))*t
	if value < 0 {
		value = 0
	}
	if value > 255 {
		value = 255
	}
	return byte(value + 0.5)
}

func drawStdButton(canvas widget.Canvas, rect geometry.Rect, label string, enabled, hovered, pressed bool) {
	if rect.Width() <= 0 || rect.Height() <= 0 {
		return
	}
	bg := rgba(255, 255, 255, 20)
	border := rgba(255, 255, 255, 26)
	fg := rgba(233, 233, 236, 255)
	if !enabled {
		bg = rgba(255, 255, 255, 8)
		border = rgba(255, 255, 255, 13)
		fg = rgba(255, 255, 255, 71)
	} else if pressed && hovered {
		bg = rgba(255, 255, 255, 13)
	} else if hovered {
		bg = rgba(255, 255, 255, 33)
	}
	canvas.DrawRoundRect(rect, bg, 4)
	canvas.StrokeRoundRect(rect, border, 4, 1)

	lh := labelLineHeight(12)
	paintLabel(canvas, label,
		geometry.NewRect(rect.Min.X+2, rect.Min.Y+(rect.Height()-lh)/2, rect.Width()-4, lh),
		12, false, fg, widget.TextAlignCenter)
}

func drawTransportButton(canvas widget.Canvas, rect geometry.Rect, kind int, enabled, hovered, pressed bool) {
	if rect.Width() <= 0 || rect.Height() <= 0 {
		return
	}
	isPlay := kind == iconPlay || kind == iconPause
	bg := rgba(255, 255, 255, 20)
	border := rgba(255, 255, 255, 26)
	if isPlay {
		bg = rgba(255, 255, 255, 23)
	}
	if !enabled {
		bg = rgba(255, 255, 255, 10)
		border = rgba(255, 255, 255, 13)
	} else if pressed && hovered {
		bg = rgba(242, 121, 61, 89)
		border = rgba(242, 121, 61, 140)
	} else if hovered {
		if isPlay {
			bg = rgba(255, 255, 255, 41)
		} else {
			bg = rgba(255, 255, 255, 38)
		}
	}
	canvas.DrawRoundRect(rect, bg, 4)
	canvas.StrokeRoundRect(rect, border, 4, 1)

	fg := rgba(233, 233, 236, 235)
	if !enabled {
		fg = rgba(255, 255, 255, 71)
	}
	cx := rect.Min.X + rect.Width()/2
	cy := rect.Min.Y + rect.Height()/2

	switch kind {
	case iconPrev:
		canvas.DrawLine(geometry.Pt(cx-5, cy-4), geometry.Pt(cx-5, cy+4), fg, 1.5)
		fillTriangle(canvas, cx-1, cx+4, cy, 4, fg)
	case iconNext:
		canvas.DrawLine(geometry.Pt(cx+5, cy-4), geometry.Pt(cx+5, cy+4), fg, 1.5)
		fillTriangle(canvas, cx+1, cx-4, cy, 4, fg)
	case iconPlay:
		fillTriangle(canvas, cx+4, cx-3.5, cy, 5, fg)
	case iconPause:
		canvas.DrawRect(geometry.NewRect(cx-4.5, cy-4.5, 3, 9), fg)
		canvas.DrawRect(geometry.NewRect(cx+1.5, cy-4.5, 3, 9), fg)
	}
}

func fillTriangle(canvas widget.Canvas, apexX, baseX, cy, halfH float32, color widget.Color) {
	if halfH <= 0 {
		return
	}
	for dy := -halfH; dy <= halfH; dy += 0.5 {
		t := 1 - abs32(dy)/halfH
		endX := baseX + (apexX-baseX)*t
		canvas.DrawLine(geometry.Pt(baseX, cy+dy), geometry.Pt(endX, cy+dy), color, 1.0)
	}
}
