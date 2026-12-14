package panel

import (
	"fmt"
	"os"
	"path/filepath"
	"sync"
	"sync/atomic"
	"time"

	"github.com/gogpu/gogpu"
	"github.com/gogpu/ui/app"
	"github.com/gogpu/ui/desktop"
	"github.com/gogpu/ui/geometry"
	"github.com/gogpu/ui/plugin"
	"github.com/gogpu/ui/theme"
	"github.com/gogpu/ui/widget"

	"github.com/DuLerWeil/obs-replay-pro/core/internal/dockmodel"
)

var (
	lifecycleMu   sync.Mutex
	activeRuntime *panelRuntime
	startCall     Call
)

// Start remembers the native bridge so the first Toggle can create the window
// on demand. Building the host lazily keeps the window out of OBS startup,
// where gogpu would otherwise show and focus it for a frame.
func Start(call Call) bool {
	if call == nil {
		return false
	}

	lifecycleMu.Lock()
	defer lifecycleMu.Unlock()
	startCall = call
	return true
}

func newRuntimeLocked(call Call, desired bool) *panelRuntime {
	rt := &panelRuntime{
		host: NewHost(call),
		done: make(chan struct{}),
	}
	rt.intervalMs.Store(dockmodel.IdleIntervalMs)
	rt.desired.Store(desired)
	activeRuntime = rt
	go rt.run()
	return rt
}

// Toggle shows or hides the dock window, creating the window the first time.
func Toggle() {
	lifecycleMu.Lock()
	rt := activeRuntime
	created := false
	if rt == nil && startCall != nil {
		rt = newRuntimeLocked(startCall, true)
		created = true
	}
	lifecycleMu.Unlock()
	if rt == nil || created {
		return
	}

	rt.desired.Store(!rt.desired.Load())
	rt.requestRedraw()
}

// Shutdown closes the dock window and waits for the window thread to exit.
func Shutdown() {
	lifecycleMu.Lock()
	rt := activeRuntime
	activeRuntime = nil
	startCall = nil
	lifecycleMu.Unlock()
	if rt == nil {
		return
	}

	rt.shutdownRequested.Store(true)
	rt.desired.Store(false)
	rt.requestRedraw()
	<-rt.done
	rt.shutdownHostOnce()
}

type panelRuntime struct {
	host *Host
	done chan struct{}

	desired           atomic.Bool
	shutdownRequested atomic.Bool
	tickPending       atomic.Bool
	intervalMs        atomic.Int64
	appPtr            atomic.Pointer[gogpu.App]
	hwnd              atomic.Uintptr

	session *Session
	surface *replaySurface

	timerMu sync.Mutex
	timer   *time.Timer

	hostOnce         sync.Once
	windowConfigured bool
	visible          bool
}

func (rt *panelRuntime) requestRedraw() {
	a := rt.appPtr.Load()
	if a == nil {
		return
	}
	// A timer or close hook racing with the window teardown must not take the
	// host process down with a nil dereference inside gogpu.
	defer func() { _ = recover() }()
	a.RequestRedraw()
}

func (rt *panelRuntime) setInterval(ms int) {
	if ms <= 0 {
		return
	}
	rt.intervalMs.Store(int64(ms))
}

func (rt *panelRuntime) scheduleTick(ms int) {
	if ms < 1 {
		ms = dockmodel.IdleIntervalMs
	}

	rt.timerMu.Lock()
	if rt.timer != nil {
		rt.timer.Stop()
	}
	rt.timer = time.AfterFunc(time.Duration(ms)*time.Millisecond, func() {
		rt.tickPending.Store(true)
		rt.wakeWindow()
	})
	rt.timerMu.Unlock()
}

func (rt *panelRuntime) stopTimer() {
	rt.timerMu.Lock()
	if rt.timer != nil {
		rt.timer.Stop()
		rt.timer = nil
	}
	rt.timerMu.Unlock()
}

func (rt *panelRuntime) shutdownHostOnce() {
	rt.hostOnce.Do(func() {
		rt.host.Shutdown()
	})
}

func (rt *panelRuntime) run() {
	defer rt.finish()

	title := textOr(rt.host, "ReplayPro.DockTitle", "OBS Replay Pro")
	gogpuApp := gogpu.NewApp(gogpu.DefaultConfig().
		WithTitle(title).
		WithSize(defaultWidth, defaultHeight).
		WithResizable(true))

	session := newSession(rt.host)
	rt.session = session

	surface := newReplaySurface(rt, session)
	rt.surface = surface
	rt.appPtr.Store(gogpuApp)

	if rt.shutdownRequested.Load() {
		return
	}

	loadLabelFonts()

	uiApp := app.New(
		app.WithWindowProvider(gogpuApp),
		app.WithPlatformProvider(gogpuApp),
		app.WithEventSource(gogpuApp.EventSource()),
		app.WithTheme(theme.DefaultDark()),
	)
	uiApp.Window().SetRoot(surface)

	gogpuApp.OnUpdate(func(float64) {
		rt.update(gogpuApp)
	})

	_ = desktop.Run(gogpuApp, uiApp)
}

// finish tears down the window side of the runtime. The native replay output is
// only released when the plugin asked for shutdown: a window close (or an
// unexpected gogpu exit) must leave the running buffer alone, and the runtime
// must go away so a later Toggle can start a fresh one instead of talking to a
// destroyed gogpu application.
func (rt *panelRuntime) finish() {
	rt.appPtr.Store(nil)
	rt.stopTimer()
	rt.uninstallCloseHook()
	if rt.session != nil {
		rt.session.detach()
	}
	if rt.surface != nil {
		rt.surface.setVisible(false)
	}
	if rt.shutdownRequested.Load() {
		rt.shutdownHostOnce()
	}

	lifecycleMu.Lock()
	if activeRuntime == rt {
		activeRuntime = nil
	}
	lifecycleMu.Unlock()
	close(rt.done)
}

func (rt *panelRuntime) update(gogpuApp *gogpu.App) {
	win := gogpuApp.PrimaryWindow()
	first := false
	if win != nil && !rt.windowConfigured {
		rt.windowConfigured = true
		first = true
		win.SetOnClose(func() bool {
			rt.desired.Store(false)
			rt.requestRedraw()
			return false
		})
		rt.installCloseHook()
		if !rt.desired.Load() {
			win.Hide()
			rt.visible = false
		}
	}

	if rt.shutdownRequested.Load() {
		rt.stopTimer()
		if rt.session != nil {
			rt.session.detach()
		}
		if rt.surface != nil {
			rt.surface.setVisible(false)
		}
		rt.shutdownHostOnce()
		if win != nil {
			win.Hide()
		}
		gogpuApp.Quit()
		return
	}

	want := rt.desired.Load()
	if want && !rt.visible {
		// On the very first update the gogpu app has already presented the
		// window, so showing it again is unnecessary and would steal focus twice.
		if !first && win != nil {
			win.Show()
		}
		rt.visible = true
		rt.session.attach(rt.surface)
		rt.surface.setVisible(true)
		rt.surface.rowsChanged()
		rt.scheduleTick(int(rt.intervalMs.Load()))
	} else if !want && rt.visible {
		rt.visible = false
		rt.stopTimer()
		rt.session.detach()
		rt.surface.setVisible(false)
		if win != nil {
			win.Hide()
		}
	}

	if want && rt.tickPending.Swap(false) {
		rt.session.tick()
		rt.scheduleTick(int(rt.intervalMs.Load()))
	}
}

/* ------------------------------------------------------------------- texts */

type panelTexts struct {
	placeholder    string
	selections     string
	selection      string
	clear          string
	noSelections   string
	exportSeparate string
	exportMerge    string
	exportAll      string
	prevKeyframe   string
	play           string
	pause          string
	nextKeyframe   string
}

func readPanelTexts(host *Host) panelTexts {
	return panelTexts{
		placeholder:    textOr(host, "ReplayPro.PreviewPlaceholder", "Preview"),
		selections:     textOr(host, "ReplayPro.Selections", "Selections"),
		selection:      textOr(host, "ReplayPro.Selection", "%1 → %2 · %3"),
		clear:          textOr(host, "ReplayPro.Clear", "Clear"),
		noSelections:   textOr(host, "ReplayPro.NoSelections", "No selections"),
		exportSeparate: textOr(host, "ReplayPro.ExportSeparate", "Export Separate"),
		exportMerge:    textOr(host, "ReplayPro.ExportMerge", "Export Merge"),
		exportAll:      textOr(host, "ReplayPro.ExportAll", "Export All"),
		prevKeyframe:   textOr(host, "ReplayPro.PrevKeyframe", "Previous keyframe"),
		play:           textOr(host, "ReplayPro.Play", "Play"),
		pause:          textOr(host, "ReplayPro.Pause", "Pause"),
		nextKeyframe:   textOr(host, "ReplayPro.NextKeyframe", "Next keyframe"),
	}
}

func textOr(host *Host, key, fallback string) string {
	if host == nil {
		return fallback
	}
	value := host.Text(key)
	if value == "" || value == key {
		return fallback
	}
	return value
}

/* ------------------------------------------------------------------- fonts */

var (
	labelFontFamilyRegular string
	labelFontFamilyBold    string
)

func loadLabelFonts() {
	if labelFontFamilyRegular != "" || labelFontFamilyBold != "" {
		return
	}

	ctx := plugin.NewDefaultPluginContext()
	if ctx == nil || ctx.Assets == nil {
		return
	}

	if loadFontFiles(ctx, "ReplayCJK", fontPaths("Deng.ttf", "simhei.ttf", "msyh.ttc", "simsun.ttc")) {
		labelFontFamilyRegular = "ReplayCJK"
	}
	if loadFontFiles(ctx, "ReplayCJKBold", fontPaths("Dengb.ttf", "simhei.ttf")) {
		labelFontFamilyBold = "ReplayCJKBold"
	}
}

func loadFontFiles(ctx *plugin.PluginContext, family string, candidates []string) bool {
	for _, candidate := range candidates {
		data, err := os.ReadFile(candidate)
		if err != nil || len(data) == 0 {
			continue
		}
		if err := ctx.Assets.LoadFont(family, data); err != nil {
			continue
		}
		return true
	}
	return false
}

func fontPaths(names ...string) []string {
	var paths []string
	windir := os.Getenv("WINDIR")
	for _, name := range names {
		if windir != "" {
			paths = append(paths, filepath.Join(windir, "Fonts", name))
		}
		paths = append(paths, filepath.Join(`C:\Windows\Fonts`, name))
	}
	return paths
}

func labelFamily(bold bool) (family string, boldWeight bool) {
	if bold {
		if labelFontFamilyBold != "" {
			return labelFontFamilyBold, false
		}
		if labelFontFamilyRegular != "" {
			return labelFontFamilyRegular, true
		}
		return "", true
	}
	if labelFontFamilyRegular != "" {
		return labelFontFamilyRegular, false
	}
	return "", false
}

func labelStyle(fontSize float32, bold bool, family string) widget.TextStyle {
	_, weightBold := labelFamily(bold)
	return widget.TextStyle{
		FontFamily: family,
		FontSize:   fontSize,
		Bold:       weightBold,
	}
}

func measureLabel(canvas widget.Canvas, text string, fontSize float32, bold bool) float32 {
	if drawer, ok := canvas.(widget.StyledTextDrawer); ok {
		if family, _ := labelFamily(bold); family != "" {
			return drawer.MeasureStyledText(text, labelStyle(fontSize, bold, family))
		}
	}
	return canvas.MeasureText(text, fontSize, bold)
}

func labelLineHeight(fontSize float32) float32 {
	return float32(int(fontSize*1.3 + 0.5))
}

func paintLabel(canvas widget.Canvas, text string, rect geometry.Rect, fontSize float32, bold bool, color widget.Color, align widget.TextAlign) {
	if drawer, ok := canvas.(widget.StyledTextDrawer); ok {
		if family, _ := labelFamily(bold); family != "" {
			style := labelStyle(fontSize, bold, family)
			style.Color = color
			style.Align = align
			drawer.DrawStyledText(text, rect, style)
			return
		}
	}
	canvas.DrawText(text, rect, fontSize, color, bold, align)
}

/* --------------------------------------------------------------- formatting */

func formatDuration(usec int64) string {
	if usec < 0 {
		usec = 0
	}
	totalMs := usec / 1000
	ms := totalMs % 1000
	totalSec := totalMs / 1000
	sec := totalSec % 60
	totalMin := totalSec / 60
	min := totalMin % 60
	hour := totalMin / 60
	if hour > 0 {
		return fmt.Sprintf("%02d:%02d:%02d.%03d", hour, min, sec, ms)
	}
	return fmt.Sprintf("%02d:%02d.%03d", min, sec, ms)
}

func approxTextWidth(text string, fontSize float32, bold bool) float32 {
	factor := float32(1)
	if bold {
		factor = 1.05
	}
	var width float32
	for _, r := range text {
		if r >= 0x2E80 {
			width += fontSize
		} else {
			width += fontSize * 0.55
		}
	}
	return width * factor
}

func wrapLinesApprox(text string, maxWidth float32, fontSize float32) []string {
	if text == "" || maxWidth <= 0 {
		return nil
	}

	var lines []string
	for _, paragraph := range splitLines(text) {
		if paragraph == "" {
			lines = append(lines, "")
			continue
		}
		var current []rune
		var currentWidth float32
		for _, r := range paragraph {
			rw := approxRuneWidth(r, fontSize)
			if len(current) > 0 && currentWidth+rw > maxWidth {
				lines = append(lines, string(current))
				current = current[:0]
				currentWidth = 0
			}
			current = append(current, r)
			currentWidth += rw
		}
		if len(current) > 0 {
			lines = append(lines, string(current))
		}
	}
	return lines
}

func splitLines(text string) []string {
	var lines []string
	start := 0
	for i := 0; i < len(text); i++ {
		if text[i] == '\n' {
			lines = append(lines, text[start:i])
			start = i + 1
		}
	}
	lines = append(lines, text[start:])
	return lines
}

func approxRuneWidth(r rune, fontSize float32) float32 {
	if r >= 0x2E80 {
		return fontSize
	}
	return fontSize * 0.55
}
