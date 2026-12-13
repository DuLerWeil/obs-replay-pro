//go:build windows && cgo

// Package replayui hosts the Fyne window inside the OBS plugin process.
package replayui

import (
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"runtime/debug"
	"sync"
	"time"

	"fyne.io/fyne/v2"
	"fyne.io/fyne/v2/app"
	"fyne.io/fyne/v2/theme"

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

			window := a.NewWindow("OBS高级回放")
			window.SetPadded(false)
			window.Resize(fyne.NewSize(1040, 690))
			window.SetContent(newPanelContent())
			trace("ui: content set")
			window.SetCloseIntercept(a.Quit)

			stateMu.Lock()
			currentApp = a
			stateMu.Unlock()

			signalReady()
			trace("ui: ready signaled")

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
