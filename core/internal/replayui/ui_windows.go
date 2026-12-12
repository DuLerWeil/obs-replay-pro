//go:build windows && cgo

// Package replayui hosts the Fyne window inside the OBS plugin process.
package replayui

import (
	"fmt"
	"image"
	"image/color"
	"image/draw"
	"os"
	"path/filepath"
	"runtime"
	"runtime/debug"
	"sync"
	"sync/atomic"
	"time"

	"fyne.io/fyne/v2"
	"fyne.io/fyne/v2/app"
	"fyne.io/fyne/v2/canvas"
	"fyne.io/fyne/v2/container"
	"fyne.io/fyne/v2/layout"
	"fyne.io/fyne/v2/theme"
	"fyne.io/fyne/v2/widget"

	_ "unsafe"
)

// Fyne stores the goroutine that runs its package initialisation as the only
// one allowed to own the event loop. A c-shared library never runs main
// (runtime/proc.go skips main_main when isarchive or islibrary is set), so that
// goroutine is gone before any plugin code runs and Fyne would refuse to create
// a window. Relabelling the locked UI goroutine is the only way to host the
// event loop inside the OBS process.
//
//go:linkname asyncSetMainGoroutine fyne.io/fyne/v2/internal/async.SetMainGoroutine
func asyncSetMainGoroutine()

var (
	startOnce  sync.Once
	stateMu    sync.Mutex
	currentApp fyne.App
	runStarted bool
	done       = make(chan struct{})
	doneOnce   sync.Once

	traceOnce sync.Once
	traceFile *os.File

	refreshCount atomic.Int64

	crashOnce sync.Once
)

// captureCrash mirrors unhandled panics and fatal runtime errors into a file.
// The plug-in runs inside a windowed OBS process that gives it no usable
// standard error stream, so an aborting goroutine would otherwise leave no
// evidence behind.
func captureCrash() {
	crashOnce.Do(func() {
		path := filepath.Join(os.TempDir(), "obs-replay-fyne-crash.log")
		f, err := os.OpenFile(path, os.O_CREATE|os.O_WRONLY|os.O_APPEND, 0o644)
		if err != nil {
			return
		}
		debug.SetTraceback("all")
		_ = debug.SetCrashOutput(f, debug.CrashOptions{})
	})
}

// trace appends one unbuffered line per UI start-up step. A hung Windows
// OpenGL window cannot report through the OBS log, so the sequence is written
// next to the temporary files instead.
func trace(format string, args ...any) {
	traceOnce.Do(func() {
		path := filepath.Join(os.TempDir(), "obs-replay-fyne-trace.log")
		if f, err := os.OpenFile(path, os.O_CREATE|os.O_WRONLY|os.O_APPEND, 0o644); err == nil {
			traceFile = f
		}
	})
	if traceFile == nil {
		return
	}
	fmt.Fprintf(traceFile, "%s %s\n", time.Now().Format("15:04:05.000"), fmt.Sprintf(format, args...))
}

// Start launches the Fyne event loop on a dedicated, OS-thread-locked UI thread.
// The Go core is loaded as an in-process C shared library by the Windows plugin.
func Start() error {
	captureCrash()

	var startErr error
	startOnce.Do(func() {
		stateMu.Lock()
		runStarted = true
		stateMu.Unlock()

		ready := make(chan struct{})
		var readyOnce sync.Once
		signalReady := func() { readyOnce.Do(func() { close(ready) }) }

		go func() {
			defer func() {
				if r := recover(); r != nil {
					trace("ui: panic %v", r)
					signalReady()
					doneOnce.Do(func() { close(done) })
				}
			}()

			trace("ui: goroutine start")
			runtime.LockOSThread()
			defer runtime.UnlockOSThread()
			asyncSetMainGoroutine()
			trace("ui: thread locked and claimed as fyne main goroutine")

			a := app.NewWithID("com.obsreplaypro.plugin")
			trace("ui: app created")
			a.Settings().SetTheme(cjkTheme{Theme: theme.DefaultTheme()})
			trace("ui: theme set")

			window := a.NewWindow("OBS Replay Pro")
			trace("ui: window created")
			window.Resize(fyne.NewSize(1120, 760))
			refs := &uiRefs{}
			window.SetContent(buildContent(refs))
			trace("ui: content set")
			window.SetCloseIntercept(a.Quit)

			stateMu.Lock()
			currentApp = a
			stateMu.Unlock()

			go refreshLoop(refs)
			signalReady()
			trace("ui: ready signaled")
			armWatchdog()

			trace("ui: showing window")
			window.Show()
			trace("ui: window shown")
			trace("ui: entering event loop")
			a.Run()
			trace("ui: event loop returned")

			stateMu.Lock()
			currentApp = nil
			stateMu.Unlock()
			signalReady()
			doneOnce.Do(func() { close(done) })
		}()

		select {
		case <-ready:
			trace("start: ui ready")
		case <-done:
			trace("start: event loop exited before ready")
			startErr = fmt.Errorf("replay UI: the event loop exited before the window became ready")
		case <-time.After(20 * time.Second):
			trace("start: timed out waiting for the window")
			startErr = fmt.Errorf("replay UI: the Fyne window did not become ready")
		}
	})

	if startErr != nil {
		return startErr
	}

	select {
	case <-done:
		return fmt.Errorf("replay UI: the event loop exited")
	default:
		return nil
	}
}

// Stop requests orderly shutdown of the Fyne event loop.
func Stop() {
	stateMu.Lock()
	current := currentApp
	started := runStarted
	stateMu.Unlock()

	if current != nil {
		current.Quit()
	}
	if started {
		select {
		case <-done:
		case <-time.After(5 * time.Second):
			trace("stop: event loop did not return in time")
		}
	}
}

// Done is closed after the Fyne event loop has returned.
func Done() <-chan struct{} { return done }

// armWatchdog dumps every goroutine once if the event loop stops making
// progress, so a stall inside the embedded driver can be diagnosed from a
// single run.
func armWatchdog() {
	go func() {
		select {
		case <-done:
			return
		case <-time.After(10 * time.Second):
		}

		buf := make([]byte, 4<<20)
		n := runtime.Stack(buf, true)
		trace("watchdog: %d refreshes applied, goroutine dump follows\n%s", refreshCount.Load(), buf[:n])
	}()
}

func refreshLoop(refs *uiRefs) {
	ticker := time.NewTicker(250 * time.Millisecond)
	defer ticker.Stop()
	var once sync.Once
	for {
		select {
		case <-done:
			return
		case <-ticker.C:
			once.Do(func() { trace("refresh: first tick") })
			fyne.Do(func() { refresh(refs) })
		}
	}
}

type uiRefs struct {
	buffer   *widget.Label
	media    *widget.Label
	cache    *widget.Label
	playback *widget.Label
	export   *widget.Label
	timeline *timeLine
}

func buildContent(refs *uiRefs) fyne.CanvasObject {
	refs.buffer = widget.NewLabel("")
	refs.media = widget.NewLabel("")
	refs.cache = widget.NewLabel("")
	refs.playback = widget.NewLabel("")
	refs.export = widget.NewLabel("")
	for _, label := range []*widget.Label{refs.buffer, refs.media, refs.cache, refs.playback, refs.export} {
		label.Wrapping = fyne.TextWrapWord
	}
	refs.timeline = newTimeLine()

	title := widget.NewLabelWithStyle("OBS Replay Pro", fyne.TextAlignLeading, fyne.TextStyle{Bold: true})
	header := container.NewBorder(nil, nil, nil,
		container.NewHBox(widget.NewLabel("Fyne 进程内宿主"), widget.NewLabel("● 已加载")), title)

	transport := container.NewHBox(
		widget.NewButton("启动 / 停止缓存", func() { QueueAction(ActionToggleBuffer) }),
		widget.NewButton("保存回放", func() { QueueAction(ActionSaveReplay) }),
		widget.NewButton("导出全部", func() { QueueAction(ActionExportAll) }),
	)
	seek := container.NewHBox(
		widget.NewButton("后退 5 秒", func() { QueueAction(ActionSeekBackward) }),
		widget.NewButton("前进 5 秒", func() { QueueAction(ActionSeekForward) }),
		widget.NewButton("回到实时", func() { QueueAction(ActionGoLive) }),
	)

	backdrop := canvas.NewRectangle(color.NRGBA{R: 16, G: 18, B: 22, A: 255})
	backdrop.SetMinSize(fyne.NewSize(520, 300))
	preview := container.NewStack(backdrop, container.NewCenter(widget.NewLabel("实时预览：等待 OBS 帧共享接入")))

	side := container.NewVBox(
		widget.NewLabelWithStyle("回放缓存", fyne.TextAlignLeading, fyne.TextStyle{Bold: true}),
		refs.cache,
		refs.playback,
		widget.NewSeparator(),
		widget.NewLabelWithStyle("音轨", fyne.TextAlignLeading, fyne.TextStyle{Bold: true}),
		refs.media,
	)
	split := container.NewHSplit(preview, container.NewVBox(layout.NewSpacer(), side))
	split.SetOffset(0.72)

	timelineBox := container.NewBorder(
		container.NewHBox(widget.NewLabel("时间轴"), layout.NewSpacer(), widget.NewLabel("点击或拖动：按 5 秒步进定位")),
		nil, nil, nil, refs.timeline)

	center := container.NewVBox(split, timelineBox)
	return container.NewPadded(container.NewBorder(
		container.NewVBox(header, transport, seek),
		refs.export,
		nil, nil,
		center,
	))
}

func refresh(refs *uiRefs) {
	defer func() {
		if r := recover(); r != nil {
			trace("refresh: panic %v", r)
		}
	}()

	trace("refresh: poll")
	state := currentDockState()
	video, audio := mediaState()
	trace("refresh: polled")

	refs.buffer.SetText(bufferStatusText(state))
	refs.cache.SetText(cacheStatusText(state))
	refs.playback.SetText(playbackStatusText(state))
	refs.media.SetText(mediaStatusText(video, audio))
	refs.export.SetText(exportStatusText(state))
	refs.timeline.SetState(state)
	refreshCount.Add(1)
	trace("refresh: applied")
}

func bufferStatusText(state DockSnapshot) string {
	if !state.BufferActive {
		return "回放缓存：未启动"
	}
	return fmt.Sprintf("回放缓存：运行中 · %.1f / %.1f 秒",
		float64(state.BufferEnd-state.BufferStart)/1e6, float64(state.MaxDuration)/1e6)
}

func cacheStatusText(state DockSnapshot) string {
	if !state.BufferActive {
		return "等待缓存启动"
	}
	return fmt.Sprintf("已选片段：%d · 缓存 %.1f 秒", state.SelectionCount,
		float64(state.BufferEnd-state.BufferStart)/1e6)
}

func playbackStatusText(state DockSnapshot) string {
	if state.Playing {
		return "回放：播放中"
	}
	return "回放：暂停"
}

func mediaStatusText(video, audio bool) string {
	var text string
	if video {
		text = "视频：已收到 OBS 原始回调"
	} else {
		text = "视频：等待 OBS 原始回调"
	}
	if audio {
		return text + "\n音频：已收到 OBS 原始回调"
	}
	return text + "\n音频：等待 OBS 原始回调"
}

func exportStatusText(state DockSnapshot) string {
	switch state.ExportState {
	case 1:
		return "导出：进行中"
	case 2:
		return "导出：完成"
	case 3:
		return fmt.Sprintf("导出：失败（错误码 %d）", state.ExportError)
	default:
		return "导出：空闲"
	}
}

// timeLine renders the replay buffer window and playhead with a raster canvas.
type timeLine struct {
	widget.BaseWidget
	state      DockSnapshot
	lastSeekAt float64
}

func newTimeLine() *timeLine {
	line := &timeLine{}
	line.ExtendBaseWidget(line)
	return line
}

func (t *timeLine) SetState(state DockSnapshot) {
	if t.state == state {
		return
	}
	t.state = state
	t.Refresh()
}

func (t *timeLine) MinSize() fyne.Size { return fyne.NewSize(640, 110) }

func (t *timeLine) CreateRenderer() fyne.WidgetRenderer {
	raster := canvas.NewRaster(t.render)
	return &timeLineRenderer{raster: raster, objects: []fyne.CanvasObject{raster}}
}

func (t *timeLine) Tapped(ev *fyne.PointEvent) { t.seekTo(ev.Position.X) }

func (t *timeLine) Dragged(ev *fyne.DragEvent) { t.seekTo(ev.Position.X) }

func (t *timeLine) DragEnd() {}

func (t *timeLine) seekTo(x float32) {
	state := t.state
	if !state.BufferActive || state.BufferEnd <= state.BufferStart {
		return
	}
	width := t.Size().Width
	if width <= 0 {
		return
	}
	ratio := float64(x / width)
	if ratio < 0 {
		ratio = 0
	}
	if ratio > 1 {
		ratio = 1
	}
	// The OBS controller only exposes relative stepping; throttle repeated drags
	// so a single gesture does not enqueue dozens of five-second jumps.
	if delta := ratio - t.lastSeekAt; delta < 0.02 && delta > -0.02 {
		return
	}
	t.lastSeekAt = ratio

	span := float64(state.BufferEnd - state.BufferStart)
	current := float64(state.Playhead-state.BufferStart) / span
	if ratio > current {
		QueueAction(ActionSeekForward)
	} else if ratio < current {
		QueueAction(ActionSeekBackward)
	}
}

func (t *timeLine) render(width, height int) image.Image {
	img := image.NewRGBA(image.Rect(0, 0, width, height))
	draw.Draw(img, img.Bounds(), &image.Uniform{C: color.NRGBA{R: 20, G: 22, B: 26, A: 255}}, image.Point{}, draw.Src)
	if width < 8 || height < 8 {
		return img
	}

	trackTop := height / 3
	trackBottom := height * 2 / 3
	state := t.state
	trackColor := color.NRGBA{R: 44, G: 48, B: 56, A: 255}
	if state.BufferActive && state.SelectionCount > 0 {
		trackColor = color.NRGBA{R: 32, G: 78, B: 64, A: 255}
	}
	draw.Draw(img, image.Rect(0, trackTop, width, trackBottom), &image.Uniform{C: trackColor}, image.Point{}, draw.Src)

	if !state.BufferActive || state.BufferEnd <= state.BufferStart {
		return img
	}

	span := float64(state.BufferEnd - state.BufferStart)
	x := int(float64(width) * float64(state.Playhead-state.BufferStart) / span)
	if x < 0 {
		x = 0
	}
	if x > width-2 {
		x = width - 2
	}
	draw.Draw(img, image.Rect(x, 0, x+2, height), &image.Uniform{C: color.NRGBA{R: 0, G: 200, B: 150, A: 255}}, image.Point{}, draw.Src)
	return img
}

type timeLineRenderer struct {
	raster  *canvas.Raster
	objects []fyne.CanvasObject
}

func (r *timeLineRenderer) Layout(size fyne.Size) { r.raster.Resize(size) }

func (r *timeLineRenderer) MinSize() fyne.Size { return fyne.NewSize(640, 110) }

func (r *timeLineRenderer) Refresh() { r.raster.Refresh() }

func (r *timeLineRenderer) Objects() []fyne.CanvasObject { return r.objects }

func (r *timeLineRenderer) Destroy() {}

type cjkTheme struct {
	fyne.Theme
}

var (
	cjkFontOnce sync.Once
	cjkFont     fyne.Resource
)

func (cjkTheme) Font(fyne.TextStyle) fyne.Resource {
	if font := loadCJKFont(); font != nil {
		return font
	}
	return theme.DefaultTheme().Font(fyne.TextStyle{})
}

// loadCJKFont prefers a system CJK face, because the bundled Fyne fonts do not
// cover the Chinese labels used by this panel.
func loadCJKFont() fyne.Resource {
	cjkFontOnce.Do(func() {
		windir := os.Getenv("WINDIR")
		if windir == "" {
			windir = `C:\Windows`
		}
		for _, name := range []string{"simhei.ttf", "msyh.ttc", "Deng.ttf"} {
			path := filepath.Join(windir, "Fonts", name)
			data, err := os.ReadFile(path)
			if err != nil || len(data) == 0 {
				continue
			}
			cjkFont = fyne.NewStaticResource(name, data)
			return
		}
	})
	return cjkFont
}
