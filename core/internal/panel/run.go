package panel

import (
	"image"
	"runtime"
	"sync"
	"time"

	"github.com/golang-gui/goui/core/geometry"
	"github.com/golang-gui/goui/gui"
	"github.com/golang-gui/goui/theme/modern"

	"github.com/DuLerWeil/obs-replay-pro/core/internal/dockmodel"
	"github.com/DuLerWeil/obs-replay-pro/core/internal/timelinemodel"
)

// appID identifies the panel to the windowing system. It is independent of the
// OBS module name because this window is not a dock.
const appID = "com.dulerweil.obsreplaypro.panel"

// Preview frame states, mirroring enum replay_frame_status in
// src/replay-interface.h.
const (
	framePending int32 = 0
	frameReady   int32 = 1
)

// invalidOrdinal is what the keyframe lookup returns when nothing matches.
const invalidOrdinal int32 = -1

// exportOK is REPLAY_EXPORT_ERR_NONE.
const exportOK int32 = 0

const (
	// syncTicks is how often the panel re-reads the native replay settings; at
	// the idle interval that is roughly every two seconds.
	syncTicks = 40
	// defaultWidth and defaultHeight open the panel at the size of the dock it
	// replaces.
	defaultWidth  = 460
	defaultHeight = 720
)

// view is the window side of the panel. Every method runs on the GUI thread,
// which is also where the session is driven from.
type view interface {
	// visible reports whether the window is on screen, so the idle preview does
	// not decode hidden frames.
	visible() bool
	setInterval(milliseconds int)
	setFrame(frame *image.RGBA)
	clearFrame()
	setStatus(text string)
	setRange(startUsec, endUsec int64)
	setPlayhead(usec int64)
	setMaxDuration(usec int64)
	resetZoom()
	rowsChanged()
	syncControls(snapshot dockmodel.Snapshot)
}

// Session owns everything the panel keeps while it runs: the timeline, the dock
// state and the conversation with the plugin. The window is only a rendering of
// it, so closing and reopening the panel keeps the selections.
type Session struct {
	host     *Host
	timeline *timelinemodel.Model
	dock     *dockmodel.Model

	view view

	previewRequestID uint64
	syncCounter      int
	collapsed        bool
}

func newSession(host *Host) *Session {
	timeline := timelinemodel.New()

	session := &Session{
		host:     host,
		timeline: timeline,
		dock:     dockmodel.New(timeline),
	}

	if settings, ok := host.Settings(); ok {
		session.collapsed = settings.Collapsed
		session.apply(session.dock.SetMaxTime(settings.MaxTimeUsec))
	}

	return session
}

/* ------------------------------------------------------------------ window */

// attach registers the window the session drives. It must be called on the GUI
// thread before the window is shown.
func (s *Session) attach(v view) {
	s.view = v
	s.syncControls()
}

// detach forgets the window, which stops every paint-side update until the
// panel is reopened.
func (s *Session) detach() {
	s.view = nil
}

/* -------------------------------------------------------------------- tick */

// tick is one interval of the panel timer: poll the buffer and the export, then
// run the branch the dock state asks for.
func (s *Session) tick() {
	s.refreshBuffer()
	s.pollExportStatus()

	snapshot := s.dock.Snapshot()
	switch {
	case snapshot.Playing:
		s.advancePlayback()
	case snapshot.PreviewPending:
		s.updatePreviewFrame()
	default:
		s.apply(s.dock.TickPreview(nowMs(), s.isVisible()))
	}

	s.syncControls()

	s.syncCounter++
	if s.syncCounter < syncTicks {
		return
	}

	s.syncCounter = 0
	s.host.Sync()
	if settings, ok := s.host.Settings(); ok {
		s.apply(s.dock.SetMaxTime(settings.MaxTimeUsec))
	}
}

func (s *Session) isVisible() bool {
	return s.view != nil && s.view.visible()
}

// refreshBuffer folds one poll of the output into the dock, which drives the
// buffer lifecycle: switching on follows the live edge, switching off drops the
// preview, the range and the playhead.
func (s *Session) refreshBuffer() {
	buffer, ok := s.host.Buffer()
	if !ok || !buffer.Active {
		s.apply(s.dock.SyncBuffer(false, 0, 0, 0))
		return
	}

	s.apply(s.dock.SyncBuffer(true, buffer.StartUsec, buffer.EndUsec, buffer.MaxTimeUsec))
}

func (s *Session) pollExportStatus() {
	state, exportError, ok := s.host.ExportStatus()
	if !ok {
		return
	}

	s.apply(s.dock.ApplyExportStatus(state, exportError))
}

/* ----------------------------------------------------------------- preview */

// updatePreviewFrame collects the still the last request decoded. A frame that
// is still in flight keeps the request pending.
func (s *Session) updatePreviewFrame() {
	frame, ok := s.host.CopyFrame(nil, s.previewRequestID)
	if !ok {
		if frame.Status != framePending {
			s.dock.SetPreviewPending(false)
		}
		return
	}

	if frame.Width <= 0 || frame.Height <= 0 || frame.Size <= 0 {
		s.dock.SetPreviewPending(false)
		return
	}

	pixels := make([]byte, int(frame.Width)*int(frame.Height)*4)
	frame, ok = s.host.CopyFrame(pixels, s.previewRequestID)
	if !ok {
		return
	}

	s.dock.SetPreviewPending(false)
	s.pushFrame(pixels, frame)
}

func (s *Session) pushFrame(pixels []byte, frame Frame) {
	if s.view == nil {
		return
	}

	stride := int(frame.Width) * 4
	size := stride * int(frame.Height)
	if len(pixels) < size {
		return
	}

	s.view.setFrame(&image.RGBA{
		Pix:    pixels[:size],
		Stride: stride,
		Rect:   image.Rect(0, 0, int(frame.Width), int(frame.Height)),
	})
}

// advancePlayback decodes the frame the dock reports as due. The dock owns the
// playback clock and decides when the session ends.
func (s *Session) advancePlayback() {
	target := s.dock.PlaybackTarget(nowNs())

	frame, ok := s.host.NextFrame(nil, target)
	if !ok {
		s.apply(s.dock.PlaybackFrame(nowMs(), frame.Status, frame.DtsUsec, target, 0, 0, 0))
		return
	}

	effects := s.dock.PlaybackFrame(nowMs(), frame.Status, frame.DtsUsec, target, int64(frame.Width),
		int64(frame.Height), frame.Size)
	s.apply(effects)

	// The frame is decoded but not due yet; keep it queued.
	if !effects.FrameDue {
		return
	}

	pixels := make([]byte, int(frame.Width)*int(frame.Height)*4)
	decoded, ok := s.host.NextFrame(pixels, target)
	if !ok {
		return
	}

	s.pushFrame(pixels, decoded)
	s.apply(s.dock.PlaybackAdvanced(decoded.DtsUsec))
}

// requestPreview issues the decode the dock asked for and reports whether the
// plugin accepted it, so the dock knows a frame is still in flight.
func (s *Session) requestPreview(usec int64, requestID uint64) {
	s.previewRequestID = requestID
	s.dock.SetPreviewPending(s.host.RequestFrame(requestID, usec))
}

/* ----------------------------------------------------------------- effects */

// apply turns one call's effects into plugin calls and paint-side updates, in
// the order the dock relies on: the player first, then the mirror, then the
// decode requests it scheduled.
func (s *Session) apply(effects dockmodel.Effects) {
	if effects.StopPlayer {
		s.host.PlayerStop()
	}

	if effects.PlayRequest {
		s.startPlayback(effects.PlayStartUsec)
	}

	if s.view != nil {
		if effects.RangeChanged {
			s.view.setRange(effects.RangeStart, effects.RangeEnd)
		}
		if effects.PlayheadChanged {
			s.view.setPlayhead(effects.Playhead)
		}
		if effects.MaxDurationChanged {
			s.view.setMaxDuration(effects.MaxDuration)
		}
		if effects.ResetZoom {
			s.view.resetZoom()
		}
		if effects.ClearPreview {
			s.view.clearFrame()
		}
	}

	if effects.PreviewRequest {
		s.requestPreview(effects.PreviewUsec, effects.PreviewRequestID)
	}

	if s.view != nil {
		if effects.StatusCleared {
			s.view.setStatus("")
		}
		if effects.StatusChanged {
			s.view.setStatus(s.exportStatusText())
		}
		if effects.IntervalMs > 0 {
			s.view.setInterval(effects.IntervalMs)
		}
	}

	if effects.Changed {
		s.syncControls()
	}
}

// startPlayback reports the player's answer back so the dock can start or drop
// the session.
func (s *Session) startPlayback(startUsec int64) {
	accepted := s.host.PlayerStart(startUsec)
	s.apply(s.dock.PlaybackStarted(accepted, nowNs()))
}

func (s *Session) syncControls() {
	if s.view == nil {
		return
	}
	s.view.syncControls(s.dock.Snapshot())
}

func (s *Session) exportStatusText() string {
	snapshot := s.dock.Snapshot()

	switch snapshot.ExportState {
	case dockmodel.ExportRunning:
		return s.host.Text("ReplayPro.Exporting")
	case dockmodel.ExportDone:
		return s.host.Text("ReplayPro.ExportDone")
	case dockmodel.ExportFailed:
		return s.exportErrorText(snapshot.ExportError)
	default:
		return ""
	}
}

func (s *Session) exportErrorText(exportError int32) string {
	switch exportError {
	case 1:
		return s.host.Text("ReplayPro.ExportInvalid")
	case 2:
		return s.host.Text("ReplayPro.ExportBusy")
	case 3:
		return s.host.Text("ReplayPro.ExportInactive")
	default:
		return s.host.Text("ReplayPro.ExportFailed")
	}
}

/* ----------------------------------------------------------------- actions */

// toggleBuffer starts the replay buffer when it is idle and stops it when it
// runs.
func (s *Session) toggleBuffer() {
	s.host.ToggleBuffer()
	s.refreshBuffer()
}

// togglePlayback pauses a running session or starts one from the playhead.
func (s *Session) togglePlayback() {
	s.apply(s.dock.TogglePlayback(nowMs()))
}

func (s *Session) stopPlayback() {
	s.apply(s.dock.StopPlayback())
}

func (s *Session) seekTo(usec int64) {
	s.apply(s.dock.SeekTo(usec, nowMs()))
}

func (s *Session) scrubTo(usec int64) {
	s.apply(s.dock.Scrub(usec, nowMs()))
}

func (s *Session) goLive() {
	s.apply(s.dock.GoLive(nowMs()))
}

// seekToKeyframe snaps the playhead to the neighbouring keyframe. Playback is
// paused first so the jump is not overwritten by the next due frame.
func (s *Session) seekToKeyframe(forward bool) {
	snapshot := s.dock.Snapshot()
	if !snapshot.CanSeekKeyframe {
		return
	}

	direction := keyframePrevious
	if forward {
		direction = keyframeNext
	}

	dtsUsec, ordinal, ok := s.host.Keyframe(snapshot.Playhead, direction)
	if !ok || ordinal == invalidOrdinal {
		return
	}

	s.stopPlayback()
	s.seekTo(clamp(dtsUsec, snapshot.BufferStart, snapshot.BufferEnd))
}

// exportSelections writes the selected ranges as separate files or as one
// merged file.
func (s *Session) exportSelections(mode int32) {
	s.exportRanges(s.dock.ExportRanges(false), mode)
}

// exportAll writes the whole buffered window; it is a single-range export.
func (s *Session) exportAll() {
	s.exportRanges(s.dock.ExportRanges(true), exportSeparate)
}

func (s *Session) exportRanges(ranges []dockmodel.Range, mode int32) {
	if len(ranges) == 0 {
		return
	}

	hostRanges := make([]Range, len(ranges))
	for i, item := range ranges {
		hostRanges[i] = Range{StartUsec: item.StartUsec, EndUsec: item.EndUsec}
	}

	state, exportError, ok := s.host.Export(hostRanges, mode)
	if !ok {
		return
	}

	if state != exportOK {
		if s.view != nil {
			s.view.setStatus(s.exportErrorText(exportError))
		}
		s.syncControls()
		return
	}

	s.apply(s.dock.ApplyExportStatus(dockmodel.ExportRunning, exportOK))
}

// setCollapsed folds the selections card away and remembers the choice in the
// profile.
func (s *Session) setCollapsed(collapsed bool) {
	if s.collapsed == collapsed {
		return
	}

	s.collapsed = collapsed
	s.host.SetCollapsed(collapsed)
}

func (s *Session) removeSelection(index int) {
	s.timeline.RemoveSelection(index)
	if s.view != nil {
		s.view.rowsChanged()
	}
	s.syncControls()
}

func (s *Session) clearSelections() {
	s.timeline.ClearSelections()
	if s.view != nil {
		s.view.rowsChanged()
	}
	s.syncControls()
}

/* ------------------------------------------------------------------- clocks */

func nowMs() int64 {
	return time.Now().UnixNano() / int64(time.Millisecond)
}

func nowNs() int64 {
	return time.Now().UnixNano()
}

func clamp(value, low, high int64) int64 {
	if value < low {
		return low
	}
	if value > high {
		return high
	}
	return value
}

/* --------------------------------------------------------------- lifecycle */

var (
	mu sync.Mutex

	// sharedApp is the running application, nil until the loop starts and again
	// once it returns.
	sharedApp gui.Application
	// sharedSession is the panel state shared by every window the panel opens.
	sharedSession *Session
	// sharedWindow is the open window, nil while the panel is closed.
	sharedWindow *panelWindow
	// activated reports that the application is ready for windows.
	activated bool
	// showRequested remembers a toggle that arrived before the window existed.
	showRequested bool
)

// Start launches the panel loop on its own OS thread. call is the plugin
// dispatch entry point; Start returns false when the loop cannot be started.
func Start(call Call) bool {
	mu.Lock()
	if sharedSession != nil {
		mu.Unlock()
		return true
	}

	sharedSession = newSession(NewHost(call))
	mu.Unlock()

	go runApp(sharedSession)
	return true
}

// runApp owns the GUI thread for the lifetime of the panel. GOUI requires the
// application to run on a thread it can keep; Windows hosts allow this from a
// dedicated goroutine, which is what a plugin can provide.
func runApp(session *Session) {
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()

	app, err := gui.NewApplication(appID)
	if err != nil {
		return
	}

	app.SetQuitOnLastWindowClosed(false)
	app.SetStyleSheet(modern.FromSettings(app.Settings()))

	mu.Lock()
	sharedApp = app
	mu.Unlock()

	// Windows may not be created before Activate has run its native setup.
	app.ConnectActivate(func() {
		mu.Lock()
		activated = true
		show := showRequested
		mu.Unlock()

		if show {
			openWindow()
		}
	})

	app.Run()

	mu.Lock()
	sharedApp = nil
	mu.Unlock()
}

// Toggle opens the panel, or closes it when it is already open. It may be called
// from any thread the plugin runs its menu callback on.
func Toggle() {
	mu.Lock()
	app := sharedApp
	if app == nil {
		showRequested = true
		mu.Unlock()
		return
	}
	mu.Unlock()

	app.Post(func() {
		mu.Lock()
		window := sharedWindow
		ready := activated
		mu.Unlock()

		if window == nil {
			if ready {
				openWindow()
			} else {
				mu.Lock()
				showRequested = true
				mu.Unlock()
			}
			return
		}

		window.close()
	})
}

// Shutdown closes the panel and stops the GUI thread. The plugin calls it while
// unloading, before the plugin's own state goes away.
func Shutdown() {
	mu.Lock()
	app := sharedApp
	if app == nil {
		mu.Unlock()
		return
	}
	mu.Unlock()

	app.Post(func() {
		mu.Lock()
		window := sharedWindow
		mu.Unlock()

		if window != nil {
			window.close()
		}
		app.Quit()
	})
}

// openWindow creates and shows the panel window. It runs on the GUI thread.
func openWindow() {
	mu.Lock()
	app := sharedApp
	session := sharedSession
	if app == nil || session == nil || sharedWindow != nil {
		mu.Unlock()
		return
	}
	mu.Unlock()

	window, err := newPanelWindow(app, session)
	if err != nil {
		return
	}

	mu.Lock()
	sharedWindow = window
	showRequested = false
	mu.Unlock()

	window.show()
}

// dropWindow forgets a window that has been destroyed. It runs on the GUI
// thread.
func dropWindow(window *panelWindow) {
	mu.Lock()
	if sharedWindow == window {
		sharedWindow = nil
	}
	mu.Unlock()
}

// windowSize is the opening size of the panel.
func windowSize() geometry.Size {
	return geometry.Size{Width: defaultWidth, Height: defaultHeight}
}
