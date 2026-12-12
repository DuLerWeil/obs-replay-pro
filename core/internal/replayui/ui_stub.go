//go:build !windows || !cgo

package replayui

import "errors"

var stubDone = make(chan struct{})

// Start reports that the Fyne host is unavailable in this build configuration.
func Start() error {
	return errors.New("replay UI: the Fyne host requires windows with cgo enabled")
}

// Stop is a no-op when no Fyne host was started.
func Stop() {}

// Done is never closed because this build never runs an event loop.
func Done() <-chan struct{} { return stubDone }
