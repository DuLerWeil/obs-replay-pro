package panel

import (
	"runtime"
	"unsafe"
)

// Op codes of the plugin dispatch entry point. Keep them in sync with
// enum replay_host_op in src/replay-host.h.
const (
	opText         int32 = 1
	opSettings     int32 = 2
	opSetCollapsed int32 = 3
	opToggleBuffer int32 = 4
	opBuffer       int32 = 5
	opSetMaxTime   int32 = 6
	opSync         int32 = 7
	opRequestFrame int32 = 8
	opCopyFrame    int32 = 9
	opNextFrame    int32 = 10
	opPlayerStart  int32 = 11
	opPlayerStop   int32 = 12
	opExport       int32 = 13
	opExportStatus int32 = 14
	opKeyframe     int32 = 15
	opShutdown     int32 = 16
)

// hostUnavailable is what replay_host_call returns when the plugin side cannot
// serve the request.
const hostUnavailable int32 = -1

// Export modes, mirroring REPLAY_HOST_EXPORT_* in src/replay-host.h.
const (
	exportSeparate int32 = 0
	exportMerge    int32 = 1
	exportAll      int32 = 2
)

// Keyframe directions, mirroring the direction field of
// struct replay_host_keyframe_in.
const (
	keyframePrevious int32 = -1
	keyframeNearest  int32 = 0
	keyframeNext     int32 = 1
)

// Call is the plugin's dispatch entry point. It runs on the calling thread and
// returns REPLAY_HOST_UNAVAILABLE when the request cannot be served.
type Call func(op int32, in, out unsafe.Pointer) int32

// Host wraps the plugin side. Every method is safe to call from the panel
// goroutine; none of them keeps a pointer past the call.
type Host struct {
	call Call
}

// NewHost returns a host that dispatches through call.
func NewHost(call Call) *Host {
	return &Host{call: call}
}

// Available reports whether the panel can talk to the plugin.
func (h *Host) Available() bool {
	return h != nil && h.call != nil
}

func (h *Host) invoke(op int32, in, out unsafe.Pointer) bool {
	if !h.Available() {
		return false
	}
	return h.call(op, in, out) != hostUnavailable
}

/* -------------------------------------------------------------- structures */

// The layouts below mirror src/replay-host.h field for field. Pointers and
// pointer-sized addresses are carried as uintptr: cgo refuses to pass a Go
// pointer to a struct that itself holds Go pointers, and the plugin only reads
// them for the duration of the call.

type textIn struct {
	Key uintptr
}

type textOut struct {
	Text uintptr
}

type settingsOut struct {
	MaxTimeUsec int64
	ExportState int32
	ExportError int32
	Collapsed   int32
	Reserved    int32
	OutputDir   [1024]byte
}

type collapsedIn struct {
	Collapsed int32
	Reserved  int32
}

type bufferOut struct {
	Active      int32
	Reserved    int32
	StartUsec   int64
	EndUsec     int64
	MaxTimeUsec int64
}

// usecIn is the layout of struct replay_host_max_time_in, shared by
// REPLAY_HOST_OP_SET_MAX_TIME and REPLAY_HOST_OP_PLAYER_START.
type usecIn struct {
	Usec int64
}

type frameIn struct {
	Dst        uintptr
	Capacity   int64
	RequestID  uint64
	TargetUsec int64
}

type frameOut struct {
	Size    int64
	DtsUsec int64
	Status  int32
	Width   int32
	Height  int32
	Reserved int32
}

type frameRequest struct {
	RequestID uint64
	Usec      int64
}

type acceptedOut struct {
	Accepted int32
	Reserved int32
}

type exportIn struct {
	Ranges uintptr
	Count  int32
	Mode   int32
}

type exportOut struct {
	State int32
	Error int32
}

// Range is one export interval in the cache's microsecond clock. It mirrors the
// int64 pair the plugin reads for REPLAY_HOST_OP_EXPORT.
type Range struct {
	StartUsec int64
	EndUsec   int64
}

type keyframeIn struct {
	Usec      int64
	Direction int32
	Reserved  int32
}

type keyframeOut struct {
	DtsUsec int64
	Ordinal int32
	Reserved int32
}

/* ---------------------------------------------------------------- requests */

// Settings is what the panel paints with and persists.
type Settings struct {
	MaxTimeUsec int64
	ExportState int32
	ExportError int32
	Collapsed   bool
	OutputDir   string
}

// Text resolves a module string on the plugin side.
func (h *Host) Text(key string) string {
	encoded := append([]byte(key), 0)

	in := textIn{Key: uintptr(unsafe.Pointer(&encoded[0]))}
	var out textOut
	ok := h.invoke(opText, unsafe.Pointer(&in), unsafe.Pointer(&out))
	runtime.KeepAlive(encoded)

	if !ok || out.Text == 0 {
		return key
	}
	return goString(out.Text)
}

// Settings reads the cache duration, the export state and the export folder
// from the profile.
func (h *Host) Settings() (Settings, bool) {
	var out settingsOut
	if !h.invoke(opSettings, nil, unsafe.Pointer(&out)) {
		return Settings{}, false
	}

	settings := Settings{
		MaxTimeUsec: out.MaxTimeUsec,
		ExportState: out.ExportState,
		ExportError: out.ExportError,
		Collapsed:   out.Collapsed != 0,
		OutputDir:   goString(uintptr(unsafe.Pointer(&out.OutputDir[0]))),
	}
	runtime.KeepAlive(&out)

	return settings, true
}

// SetCollapsed persists whether the selections card is folded away.
func (h *Host) SetCollapsed(collapsed bool) bool {
	in := collapsedIn{Collapsed: boolToInt32(collapsed)}
	return h.invoke(opSetCollapsed, unsafe.Pointer(&in), nil)
}

// ToggleBuffer starts the replay buffer when it is idle and stops it when it
// runs.
func (h *Host) ToggleBuffer() bool {
	return h.invoke(opToggleBuffer, nil, nil)
}

// Buffer describes the buffered window the panel follows.
type Buffer struct {
	Active      bool
	StartUsec   int64
	EndUsec     int64
	MaxTimeUsec int64
}

// Buffer polls the replay buffer output.
func (h *Host) Buffer() (Buffer, bool) {
	var out bufferOut
	if !h.invoke(opBuffer, nil, unsafe.Pointer(&out)) {
		return Buffer{}, false
	}

	return Buffer{
		Active:      out.Active != 0,
		StartUsec:   out.StartUsec,
		EndUsec:     out.EndUsec,
		MaxTimeUsec: out.MaxTimeUsec,
	}, true
}

// SetMaxTime applies the cache duration of the native replay settings.
func (h *Host) SetMaxTime(usec int64) bool {
	in := usecIn{Usec: usec}
	return h.invoke(opSetMaxTime, unsafe.Pointer(&in), nil)
}

// Sync re-reads the cache duration and the export folder from the profile.
// Both are reported by the next Settings and Buffer call.
func (h *Host) Sync() bool {
	return h.invoke(opSync, nil, nil)
}

// RequestFrame asks the output to decode the frame at usec. The answer is read
// through CopyFrame.
func (h *Host) RequestFrame(requestID uint64, usec int64) bool {
	in := frameRequest{RequestID: requestID, Usec: usec}
	var out acceptedOut
	if !h.invoke(opRequestFrame, unsafe.Pointer(&in), unsafe.Pointer(&out)) {
		return false
	}
	return out.Accepted != 0
}

// Frame is what one decode call produced.
type Frame struct {
	Size    int64
	DtsUsec int64
	Status  int32
	Width   int32
	Height  int32
}

// CopyFrame collects the frame the last RequestFrame decoded. A nil pixels
// buffer only reads the header.
func (h *Host) CopyFrame(pixels []byte, requestID uint64) (Frame, bool) {
	return h.frame(opCopyFrame, pixels, requestID, 0)
}

// NextFrame peeks the next playback frame at targetUsec. A nil pixels buffer
// only reads the header, which is how the panel learns whether the frame is
// due before copying it.
func (h *Host) NextFrame(pixels []byte, targetUsec int64) (Frame, bool) {
	return h.frame(opNextFrame, pixels, 0, targetUsec)
}

func (h *Host) frame(op int32, pixels []byte, requestID uint64, targetUsec int64) (Frame, bool) {
	in := frameIn{
		Capacity:   int64(cap(pixels)),
		RequestID:  requestID,
		TargetUsec: targetUsec,
	}
	if len(pixels) > 0 {
		in.Dst = uintptr(unsafe.Pointer(&pixels[0]))
		in.Capacity = int64(len(pixels))
	}

	var out frameOut
	ok := h.invoke(op, unsafe.Pointer(&in), unsafe.Pointer(&out))
	runtime.KeepAlive(pixels)

	frame := Frame{
		Size:    out.Size,
		DtsUsec: out.DtsUsec,
		Status:  out.Status,
		Width:   out.Width,
		Height:  out.Height,
	}

	return frame, ok
}

// PlayerStart opens a playback session at usec.
func (h *Host) PlayerStart(usec int64) bool {
	in := usecIn{Usec: usec}
	var out acceptedOut
	if !h.invoke(opPlayerStart, unsafe.Pointer(&in), unsafe.Pointer(&out)) {
		return false
	}
	return out.Accepted != 0
}

// PlayerStop ends the playback session.
func (h *Host) PlayerStop() bool {
	return h.invoke(opPlayerStop, nil, nil)
}

// Export writes the given ranges. Every range is a cache-clock start/end pair.
func (h *Host) Export(ranges []Range, mode int32) (state, exportError int32, ok bool) {
	in := exportIn{Count: int32(len(ranges)), Mode: mode}
	if len(ranges) > 0 {
		in.Ranges = uintptr(unsafe.Pointer(&ranges[0]))
	}

	var out exportOut
	ok = h.invoke(opExport, unsafe.Pointer(&in), unsafe.Pointer(&out))
	runtime.KeepAlive(ranges)

	return out.State, out.Error, ok
}

// ExportStatus polls the running export.
func (h *Host) ExportStatus() (state, exportError int32, ok bool) {
	var out exportOut
	ok = h.invoke(opExportStatus, nil, unsafe.Pointer(&out))
	return out.State, out.Error, ok
}

// Keyframe finds the keyframe around usec. A negative ordinal means the output
// had no keyframe in that direction.
func (h *Host) Keyframe(usec int64, direction int32) (dtsUsec int64, ordinal int32, ok bool) {
	in := keyframeIn{Usec: usec, Direction: direction}
	var out keyframeOut
	ok = h.invoke(opKeyframe, unsafe.Pointer(&in), unsafe.Pointer(&out))
	return out.DtsUsec, out.Ordinal, ok
}

// Shutdown asks the plugin to stop the buffer and the panel. The panel calls it
// once when the window goes away for good.
func (h *Host) Shutdown() bool {
	return h.invoke(opShutdown, nil, nil)
}

/* ------------------------------------------------------------------ helpers */

func boolToInt32(value bool) int32 {
	if value {
		return 1
	}
	return 0
}

// goString reads a NUL terminated string the plugin owns.
func goString(address uintptr) string {
	if address == 0 {
		return ""
	}

	length := 0
	for *(*byte)(unsafe.Pointer(address + uintptr(length))) != 0 {
		length++
	}

	return string(unsafe.Slice((*byte)(unsafe.Pointer(address)), length))
}
