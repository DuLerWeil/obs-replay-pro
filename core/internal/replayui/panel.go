package replayui

import (
	"image"
	"image/color"
	"math"

	"fyne.io/fyne/v2"
	"fyne.io/fyne/v2/canvas"
	"fyne.io/fyne/v2/container"
	"fyne.io/fyne/v2/widget"
)

var (
	panelBackground = color.NRGBA{R: 0x27, G: 0x2A, B: 0x33, A: 0xFF}
	cardFill        = color.NRGBA{R: 0x2F, G: 0x32, B: 0x3A, A: 0xFF}
	cardLine        = color.NRGBA{R: 0x38, G: 0x3B, B: 0x43, A: 0xFF}
	chipFill        = color.NRGBA{R: 0x14, G: 0x1C, B: 0x2C, A: 0xFF}
	chipLine        = color.NRGBA{R: 0x5E, G: 0x67, B: 0x76, A: 0xFF}
	chipDivider     = color.NRGBA{R: 0x4A, G: 0x52, B: 0x62, A: 0xFF}
	textHeading     = color.NRGBA{R: 0xC9, G: 0xCC, B: 0xD2, A: 0xFF}
	textPrimary     = color.NRGBA{R: 0xD8, G: 0xDD, B: 0xE6, A: 0xFF}
	textMuted       = color.NRGBA{R: 0x89, G: 0x8A, B: 0x8F, A: 0xFF}
	textFaint       = color.NRGBA{R: 0x5A, G: 0x5D, B: 0x65, A: 0xFF}
	textEmpty       = color.NRGBA{R: 0x8E, G: 0x93, B: 0x9C, A: 0xFF}
	hintColor       = color.NRGBA{R: 0x6B, G: 0x70, B: 0x78, A: 0xFF}
	accentColor     = color.NRGBA{R: 0xF2, G: 0x79, B: 0x3D, A: 0xFF}
	liveMarker      = color.NRGBA{R: 0xF2, G: 0xED, B: 0xE4, A: 0xFF}
	powerColor      = color.NRGBA{R: 0x32, G: 0xD7, B: 0x4B, A: 0xFF}
	buttonFill      = color.NRGBA{R: 0x37, G: 0x3A, B: 0x42, A: 0xFF}
	buttonLine      = color.NRGBA{R: 0x49, G: 0x4C, B: 0x52, A: 0xFF}
	playFill        = color.NRGBA{R: 0x42, G: 0x44, B: 0x4C, A: 0xFF}
	playLine        = color.NRGBA{R: 0x4E, G: 0x50, B: 0x58, A: 0xFF}
	floatFill       = color.NRGBA{R: 0x0A, G: 0x0B, B: 0x0D, A: 0xFF}
	floatLine       = color.NRGBA{R: 0x3C, G: 0x3D, B: 0x3E, A: 0xFF}
	emptyFill       = color.NRGBA{R: 0x39, G: 0x3C, B: 0x43, A: 0xFF}
	emptyLine       = color.NRGBA{R: 0x43, G: 0x45, B: 0x4D, A: 0xFF}
	previewTop      = color.NRGBA{R: 0x1E, G: 0x20, B: 0x24, A: 0xFF}
	previewBottom   = color.NRGBA{R: 0x0B, G: 0x0C, B: 0x0F, A: 0xFF}
)

// newPanelContent builds the static replay panel: a preview surface on the
// left, the selection card on the right and the timeline strip below.
func newPanelContent() fyne.CanvasObject {
	backdrop := canvas.NewRectangle(panelBackground)
	body := container.New(
		panelLayout{margin: 18, gap: 14},
		newPreviewPanel(),
		newSidebarPanel(),
		newTimelinePanel(),
	)
	return container.NewStack(backdrop, body)
}

func panelText(value string, size float32, col color.Color, bold bool) *canvas.Text {
	text := canvas.NewText(value, col)
	text.TextSize = size
	if bold {
		text.TextStyle = fyne.TextStyle{Bold: true}
	}
	return text
}

func panelSurface(fill, line color.NRGBA, radius float32) *canvas.Rectangle {
	rect := canvas.NewRectangle(fill)
	rect.CornerRadius = radius
	rect.StrokeColor = line
	rect.StrokeWidth = 1
	return rect
}

// ---------------------------------------------------------------------------
// page layout

type panelLayout struct {
	margin float32
	gap    float32
}

func (l panelLayout) MinSize([]fyne.CanvasObject) fyne.Size {
	return fyne.NewSize(900, 600)
}

func (l panelLayout) Layout(objects []fyne.CanvasObject, size fyne.Size) {
	if len(objects) < 3 {
		return
	}
	innerW := size.Width - 2*l.margin
	innerH := size.Height - 2*l.margin

	bodyH := innerH - clampf(innerH*0.258, 150, innerH*0.34) - l.gap
	sideW := clampf(innerW*0.3625, 260, innerW*0.44)
	previewW := innerW - sideW - l.gap
	if bodyH < 80 {
		bodyH = 80
	}

	objects[0].Move(fyne.NewPos(l.margin, l.margin))
	objects[0].Resize(fyne.NewSize(previewW, bodyH))
	objects[1].Move(fyne.NewPos(l.margin+previewW+l.gap, l.margin))
	objects[1].Resize(fyne.NewSize(sideW, bodyH))
	objects[2].Move(fyne.NewPos(l.margin, l.margin+bodyH+l.gap))
	objects[2].Resize(fyne.NewSize(innerW, innerH-bodyH-l.gap))
}

// ---------------------------------------------------------------------------
// icon button

type iconButton struct {
	widget.BaseWidget
	icon     fyne.Resource
	iconSize float32
	radius   float32
	fill     color.NRGBA
	line     color.NRGBA
}

func newIconButton(icon fyne.Resource, radius, iconSize float32) *iconButton {
	button := &iconButton{
		icon:     icon,
		iconSize: iconSize,
		radius:   radius,
		fill:     buttonFill,
		line:     buttonLine,
	}
	button.ExtendBaseWidget(button)
	return button
}

func (b *iconButton) MinSize() fyne.Size {
	return fyne.NewSize(b.iconSize+16, b.iconSize+16)
}

func (b *iconButton) CreateRenderer() fyne.WidgetRenderer {
	surface := panelSurface(b.fill, b.line, b.radius)
	icon := canvas.NewImageFromResource(b.icon)
	icon.FillMode = canvas.ImageFillContain
	return &iconButtonRenderer{
		button:  b,
		surface: surface,
		icon:    icon,
		objects: []fyne.CanvasObject{surface, icon},
	}
}

type iconButtonRenderer struct {
	button  *iconButton
	surface *canvas.Rectangle
	icon    *canvas.Image
	objects []fyne.CanvasObject
}

func (r *iconButtonRenderer) Layout(size fyne.Size) {
	r.surface.Resize(size)
	iconSize := fyne.NewSize(r.button.iconSize, r.button.iconSize)
	r.icon.Resize(iconSize)
	r.icon.Move(fyne.NewPos((size.Width-iconSize.Width)/2, (size.Height-iconSize.Height)/2))
}

func (r *iconButtonRenderer) MinSize() fyne.Size { return r.button.MinSize() }

func (r *iconButtonRenderer) Refresh() {
	r.surface.FillColor = r.button.fill
	r.surface.StrokeColor = r.button.line
	r.surface.Refresh()
	r.icon.Resource = r.button.icon
	r.icon.Refresh()
}

func (r *iconButtonRenderer) Objects() []fyne.CanvasObject { return r.objects }

func (r *iconButtonRenderer) Destroy() {}

// ---------------------------------------------------------------------------
// preview

type previewPanel struct {
	widget.BaseWidget
}

func newPreviewPanel() *previewPanel {
	panel := &previewPanel{}
	panel.ExtendBaseWidget(panel)
	return panel
}

func (p *previewPanel) MinSize() fyne.Size { return fyne.NewSize(420, 260) }

func (p *previewPanel) CreateRenderer() fyne.WidgetRenderer {
	hint := panelText("回放画面将在这里显示", 14, hintColor, false)
	hint.Alignment = fyne.TextAlignCenter
	chevron := newIconButton(iconChevronRight, 10, 16)
	chevron.fill = floatFill
	chevron.line = floatLine

	background := canvas.NewRaster(renderPreviewSurface)
	light := canvas.NewRaster(renderPowerLight)

	return &previewRenderer{
		panel:      p,
		background: background,
		light:      light,
		hint:       hint,
		chevron:    chevron,
		objects:    []fyne.CanvasObject{background, light, hint, chevron},
	}
}

type previewRenderer struct {
	panel      *previewPanel
	background *canvas.Raster
	light      *canvas.Raster
	hint       *canvas.Text
	chevron    *iconButton
	objects    []fyne.CanvasObject
}

func (r *previewRenderer) Layout(size fyne.Size) {
	r.background.Resize(size)

	r.light.Resize(fyne.NewSize(22, 22))
	r.light.Move(fyne.NewPos(17, 14))

	button := fyne.NewSize(38, 38)
	r.chevron.Resize(button)
	r.chevron.Move(fyne.NewPos(size.Width-14-button.Width, 14))

	hintSize := r.hint.MinSize()
	r.hint.Resize(hintSize)
	r.hint.Move(fyne.NewPos((size.Width-hintSize.Width)/2, (size.Height-hintSize.Height)/2))
}

func (r *previewRenderer) MinSize() fyne.Size { return r.panel.MinSize() }

func (r *previewRenderer) Refresh() {
	r.background.Refresh()
	r.light.Refresh()
	r.hint.Refresh()
}

func (r *previewRenderer) Objects() []fyne.CanvasObject { return r.objects }

func (r *previewRenderer) Destroy() {}

// ---------------------------------------------------------------------------
// sidebar

type sidebarPanel struct {
	widget.BaseWidget
}

func newSidebarPanel() *sidebarPanel {
	panel := &sidebarPanel{}
	panel.ExtendBaseWidget(panel)
	return panel
}

func (p *sidebarPanel) MinSize() fyne.Size { return fyne.NewSize(300, 260) }

func (p *sidebarPanel) CreateRenderer() fyne.WidgetRenderer {
	card := panelSurface(cardFill, cardLine, 10)
	chip := panelSurface(chipFill, chipLine, 10)
	divider := canvas.NewRectangle(chipDivider)

	scale := panelText("8x8", 13, textPrimary, false)
	ratio := panelText("倍率 0", 13, textPrimary, false)
	header := panelText("选区 0", 14, textHeading, true)
	clear := panelText("清空选区", 13, textFaint, false)
	emptyText := panelText("暂无选区", 14, textEmpty, false)

	emptyBox := panelSurface(emptyFill, emptyLine, 6)

	saveSelection := newIconButton(iconSaveSelection, 10, 16)
	saveMerge := newIconButton(iconSaveMerge, 10, 16)
	saveAll := newIconButton(iconSaveAll, 10, 16)

	return &sidebarRenderer{
		panel:         p,
		card:          card,
		chip:          chip,
		divider:       divider,
		scale:         scale,
		ratio:         ratio,
		header:        header,
		clear:         clear,
		emptyBox:      emptyBox,
		emptyText:     emptyText,
		saveSelection: saveSelection,
		saveMerge:     saveMerge,
		saveAll:       saveAll,
		objects: []fyne.CanvasObject{
			card, chip, divider, scale, ratio, header, clear,
			emptyBox, emptyText, saveSelection, saveMerge, saveAll,
		},
	}
}

type sidebarRenderer struct {
	panel         *sidebarPanel
	card          *canvas.Rectangle
	chip          *canvas.Rectangle
	divider       *canvas.Rectangle
	scale         *canvas.Text
	ratio         *canvas.Text
	header        *canvas.Text
	clear         *canvas.Text
	emptyBox      *canvas.Rectangle
	emptyText     *canvas.Text
	saveSelection *iconButton
	saveMerge     *iconButton
	saveAll       *iconButton
	objects       []fyne.CanvasObject
}

const sidebarPadding = float32(19)

func (r *sidebarRenderer) Layout(size fyne.Size) {
	r.card.Resize(size)

	chipW := r.scale.MinSize().Width + r.ratio.MinSize().Width + 2*12 + 1
	if chipW < 118 {
		chipW = 118
	}
	chipH := float32(35)
	chipX := size.Width/2 - chipW/2 - size.Width*0.104
	chipY := float32(-7)
	r.chip.Resize(fyne.NewSize(chipW, chipH))
	r.chip.Move(fyne.NewPos(chipX, chipY))

	r.divider.Resize(fyne.NewSize(1, 14))
	scaleSize := r.scale.MinSize()
	ratioSize := r.ratio.MinSize()
	r.scale.Resize(scaleSize)
	r.ratio.Resize(ratioSize)
	contentW := scaleSize.Width + 12 + 1 + 12 + ratioSize.Width
	contentX := chipX + (chipW-contentW)/2
	r.scale.Move(fyne.NewPos(contentX, chipY+(chipH-scaleSize.Height)/2))
	r.divider.Move(fyne.NewPos(contentX+scaleSize.Width+12, chipY+(chipH-14)/2))
	r.ratio.Move(fyne.NewPos(contentX+scaleSize.Width+13+12, chipY+(chipH-ratioSize.Height)/2))

	headerSize := r.header.MinSize()
	r.header.Resize(headerSize)
	r.header.Move(fyne.NewPos(sidebarPadding, 29))

	clearSize := r.clear.MinSize()
	r.clear.Resize(clearSize)
	r.clear.Move(fyne.NewPos(size.Width-sidebarPadding-clearSize.Width, 31))

	emptyY := float32(76)
	r.emptyBox.Resize(fyne.NewSize(size.Width-2*sidebarPadding, 41))
	r.emptyBox.Move(fyne.NewPos(sidebarPadding, emptyY))

	emptySize := r.emptyText.MinSize()
	r.emptyText.Resize(emptySize)
	r.emptyText.Move(fyne.NewPos(sidebarPadding+12, emptyY+10))

	buttonSize := fyne.NewSize(42, 42)
	gap := float32(10)
	groupW := 3*buttonSize.Width + 2*gap
	buttonX := (size.Width - groupW) / 2
	buttonY := size.Height - 17 - buttonSize.Height
	for _, button := range []*iconButton{r.saveSelection, r.saveMerge, r.saveAll} {
		button.Resize(buttonSize)
		button.Move(fyne.NewPos(buttonX, buttonY))
		buttonX += buttonSize.Width + gap
	}
}

func (r *sidebarRenderer) MinSize() fyne.Size { return r.panel.MinSize() }

func (r *sidebarRenderer) Refresh() {
	r.card.Refresh()
	r.chip.Refresh()
	r.divider.Refresh()
	r.scale.Refresh()
	r.ratio.Refresh()
	r.header.Refresh()
	r.clear.Refresh()
	r.emptyBox.Refresh()
	r.emptyText.Refresh()
}

func (r *sidebarRenderer) Objects() []fyne.CanvasObject { return r.objects }

func (r *sidebarRenderer) Destroy() {}

// ---------------------------------------------------------------------------
// timeline

type timelinePanel struct {
	widget.BaseWidget
	ruler    []*canvas.Text
	start    *canvas.Text
	end      *canvas.Text
	previous *iconButton
	play     *iconButton
	next     *iconButton
}

func newTimelinePanel() *timelinePanel {
	panel := &timelinePanel{
		ruler: []*canvas.Text{
			panelText("-10:00", 13, textMuted, false),
			panelText("-09:00", 13, textMuted, false),
			panelText("-08:00", 13, textMuted, false),
			panelText("-07:00", 13, textMuted, false),
			panelText("-06:00", 13, textMuted, false),
			panelText("-05:00", 13, textMuted, false),
			panelText("-04:00", 13, textMuted, false),
		},
		start:    panelText("-10:37", 14, accentColor, false),
		end:      panelText("00:00", 14, textMuted, false),
		previous: newIconButton(iconMediaPrevious, 10, 16),
		play:     newIconButton(iconMediaPlay, 12, 20),
		next:     newIconButton(iconMediaNext, 10, 16),
	}
	panel.play.fill = playFill
	panel.play.line = playLine
	panel.ExtendBaseWidget(panel)
	return panel
}

func (p *timelinePanel) MinSize() fyne.Size { return fyne.NewSize(600, 150) }

func (p *timelinePanel) CreateRenderer() fyne.WidgetRenderer {
	card := panelSurface(cardFill, cardLine, 10)
	track := canvas.NewRaster(renderTimelineTrack)
	objects := []fyne.CanvasObject{card, track}
	for _, label := range p.ruler {
		objects = append(objects, label)
	}
	objects = append(objects, p.start, p.end, p.previous, p.play, p.next)
	return &timelineRenderer{panel: p, card: card, track: track, objects: objects}
}

type timelineRenderer struct {
	panel   *timelinePanel
	card    *canvas.Rectangle
	track   *canvas.Raster
	objects []fyne.CanvasObject
}

func (r *timelineRenderer) Layout(size fyne.Size) {
	r.card.Resize(size)
	r.track.Resize(size)

	width, height := size.Width, size.Height
	for i, label := range r.panel.ruler {
		center := width * float32(0.1093+0.1283*float64(i))
		labelSize := label.MinSize()
		label.Resize(labelSize)
		label.Move(fyne.NewPos(center-labelSize.Width/2, height*0.132))
	}

	startSize := r.panel.start.MinSize()
	r.panel.start.Resize(startSize)
	r.panel.start.Move(fyne.NewPos(width*0.021+6, height*0.412))

	endSize := r.panel.end.MinSize()
	r.panel.end.Resize(endSize)
	r.panel.end.Move(fyne.NewPos(width*0.979-endSize.Width, height*0.405))

	centerY := height - 13 - 25
	previous := fyne.NewSize(40, 42)
	play := fyne.NewSize(52, 50)
	next := fyne.NewSize(40, 42)
	groupW := previous.Width + 10 + play.Width + 10 + next.Width
	x := (width - groupW) / 2

	r.panel.previous.Resize(previous)
	r.panel.previous.Move(fyne.NewPos(x, centerY-previous.Height/2))
	x += previous.Width + 10
	r.panel.play.Resize(play)
	r.panel.play.Move(fyne.NewPos(x, centerY-play.Height/2))
	x += play.Width + 10
	r.panel.next.Resize(next)
	r.panel.next.Move(fyne.NewPos(x, centerY-next.Height/2))
}

func (r *timelineRenderer) MinSize() fyne.Size { return r.panel.MinSize() }

func (r *timelineRenderer) Refresh() {
	r.card.Refresh()
	r.track.Refresh()
}

func (r *timelineRenderer) Objects() []fyne.CanvasObject { return r.objects }

func (r *timelineRenderer) Destroy() {}

// ---------------------------------------------------------------------------
// raster painting

func renderPreviewSurface(width, height int) image.Image {
	img := image.NewNRGBA(image.Rect(0, 0, width, height))
	if width <= 0 || height <= 0 {
		return img
	}
	w, h := float32(width), float32(height)
	for y := 0; y < height; y++ {
		line := mixColor(previewTop, previewBottom, float32(y)/h)
		for x := 0; x < width; x++ {
			distance := roundedDistance(float32(x)+0.5, float32(y)+0.5, w, h, 10)
			if cover := clamp01(0.5 - distance); cover > 0 {
				blendPixel(img, x, y, line, cover)
			}
			if border := clamp01(1 - absf(distance+0.5)*2); border > 0 {
				blendPixel(img, x, y, cardLine, border)
			}
		}
	}
	return img
}

func renderPowerLight(width, height int) image.Image {
	img := image.NewNRGBA(image.Rect(0, 0, width, height))
	if width <= 0 || height <= 0 {
		return img
	}
	cx, cy := float32(width)/2, float32(height)/2
	radius := float32(minInt(width, height))/2 - 0.5
	for y := 0; y < height; y++ {
		for x := 0; x < width; x++ {
			distance := float32(math.Hypot(float64(float32(x)+0.5-cx), float64(float32(y)+0.5-cy)))
			if cover := clamp01(radius - distance); cover > 0 {
				blendPixel(img, x, y, powerColor, cover)
			}
			if glow := clamp01((radius+2.5-distance)/2.5) * 0.35; glow > 0 && distance > radius-1 {
				blendPixel(img, x, y, powerColor, glow)
			}
		}
	}
	return img
}

func renderTimelineTrack(width, height int) image.Image {
	img := image.NewNRGBA(image.Rect(0, 0, width, height))
	if width <= 0 || height <= 0 {
		return img
	}
	w, h := float32(width), float32(height)
	barLeft := w * 0.021
	barRight := w * 0.979
	barTop := h * 0.27
	barHeight := float32(8)
	drawRoundedRect(img, barLeft, barTop, barRight-barLeft, barHeight, barHeight/2, accentColor)

	apexY := barTop + barHeight + 1
	drawTriangle(img, barLeft+2, apexY, 26, 12, accentColor)
	drawTriangle(img, barRight-2, apexY, 26, 12, liveMarker)
	return img
}

func drawRoundedRect(img *image.NRGBA, x, y, w, h, radius float32, col color.NRGBA) {
	bounds := img.Bounds()
	for py := int(math.Floor(float64(y))) - 1; py <= int(math.Ceil(float64(y+h)))+1; py++ {
		if py < bounds.Min.Y || py >= bounds.Max.Y {
			continue
		}
		for px := int(math.Floor(float64(x))) - 1; px <= int(math.Ceil(float64(x+w)))+1; px++ {
			if px < bounds.Min.X || px >= bounds.Max.X {
				continue
			}
			distance := roundedDistance(float32(px)+0.5-x, float32(py)+0.5-y, w, h, radius)
			if cover := clamp01(0.5 - distance); cover > 0 {
				blendPixel(img, px, py, col, cover)
			}
		}
	}
}

func drawTriangle(img *image.NRGBA, apexX, apexY, baseWidth, triangleHeight float32, col color.NRGBA) {
	bounds := img.Bounds()
	left := apexX - baseWidth/2
	right := apexX + baseWidth/2
	bottom := apexY + triangleHeight
	for py := int(math.Floor(float64(apexY))); py <= int(math.Ceil(float64(bottom))); py++ {
		if py < bounds.Min.Y || py >= bounds.Max.Y {
			continue
		}
		for px := int(math.Floor(float64(left))); px <= int(math.Ceil(float64(right))); px++ {
			if px < bounds.Min.X || px >= bounds.Max.X {
				continue
			}
			hits := 0
			for sy := 0; sy < 4; sy++ {
				for sx := 0; sx < 4; sx++ {
					sampleX := float32(px) + (float32(sx)+0.5)/4
					sampleY := float32(py) + (float32(sy)+0.5)/4
					if pointInTriangle(sampleX, sampleY, apexX, apexY, left, bottom, right, bottom) {
						hits++
					}
				}
			}
			if hits > 0 {
				blendPixel(img, px, py, col, float32(hits)/16)
			}
		}
	}
}

func pointInTriangle(px, py, ax, ay, bx, by, cx, cy float32) bool {
	d1 := triangleSign(px, py, ax, ay, bx, by)
	d2 := triangleSign(px, py, bx, by, cx, cy)
	d3 := triangleSign(px, py, cx, cy, ax, ay)
	hasNegative := d1 < 0 || d2 < 0 || d3 < 0
	hasPositive := d1 > 0 || d2 > 0 || d3 > 0
	return !(hasNegative && hasPositive)
}

func triangleSign(px, py, ax, ay, bx, by float32) float32 {
	return (px-bx)*(ay-by) - (ax-bx)*(py-by)
}

func roundedDistance(px, py, w, h, radius float32) float32 {
	qx := absf(px-w/2) - (w/2 - radius)
	qy := absf(py-h/2) - (h/2 - radius)
	ax := maxf(qx, 0)
	ay := maxf(qy, 0)
	return float32(math.Hypot(float64(ax), float64(ay))) + minf(maxf(qx, qy), 0) - radius
}

func blendPixel(img *image.NRGBA, x, y int, col color.NRGBA, alpha float32) {
	if alpha <= 0 {
		return
	}
	if alpha > 1 {
		alpha = 1
	}
	index := img.PixOffset(x, y)
	srcAlpha := float32(col.A) / 255 * alpha
	dstAlpha := float32(img.Pix[index+3]) / 255
	outAlpha := srcAlpha + dstAlpha*(1-srcAlpha)
	if outAlpha <= 0 {
		return
	}
	channels := [3]uint8{col.R, col.G, col.B}
	for i := 0; i < 3; i++ {
		src := float32(channels[i])
		dst := float32(img.Pix[index+i])
		img.Pix[index+i] = uint8((src*srcAlpha + dst*dstAlpha*(1-srcAlpha)) / outAlpha)
	}
	img.Pix[index+3] = uint8(outAlpha * 255)
}

func mixColor(from, to color.NRGBA, amount float32) color.NRGBA {
	amount = clamp01(amount)
	lerp := func(a, b uint8) uint8 {
		return uint8(float32(a) + (float32(b)-float32(a))*amount)
	}
	return color.NRGBA{
		R: lerp(from.R, to.R),
		G: lerp(from.G, to.G),
		B: lerp(from.B, to.B),
		A: lerp(from.A, to.A),
	}
}

func clamp01(value float32) float32 {
	if value < 0 {
		return 0
	}
	if value > 1 {
		return 1
	}
	return value
}

func clampf(value, low, high float32) float32 {
	if value < low {
		return low
	}
	if value > high {
		return high
	}
	return value
}

func absf(value float32) float32 {
	if value < 0 {
		return -value
	}
	return value
}

func maxf(a, b float32) float32 {
	if a > b {
		return a
	}
	return b
}

func minf(a, b float32) float32 {
	if a < b {
		return a
	}
	return b
}

func minInt(a, b int) int {
	if a < b {
		return a
	}
	return b
}
