// Package dockmodel owns the replay dock's interaction state: the buffered
// window the panel follows, the playback schedule, the throttled preview
// requests, the rows of the selections list and the export gating. The Qt shell
// only paints the mirror, forwards values and talks to libobs.
package dockmodel

import (
	"sync"

	"github.com/DuLerWeil/obs-replay-pro/core/internal/timelinemodel"
)

const (
	// IdlePreviewMs is how often the still preview refreshes while the buffer runs.
	IdlePreviewMs = int64(500)
	// ScrubPreviewMs throttles decode requests while the playhead is dragged.
	ScrubPreviewMs = int64(120)
	// PlayIntervalMs is the dock timer interval while playback runs, IdleIntervalMs
	// while it does not.
	PlayIntervalMs = 16
	IdleIntervalMs = 50
)

// Export states, mirroring REPLAY_EXPORT_* in src/replay-interface.h.
const (
	ExportIdle    int32 = 0
	ExportRunning int32 = 1
	ExportDone    int32 = 2
	ExportFailed  int32 = 3
)

// Playback decoder states, mirroring REPLAY_PLAYBACK_* in src/replay-interface.h.
const (
	PlaybackPending int32 = 0
	PlaybackReady   int32 = 1
	PlaybackEnd     int32 = 2
	PlaybackFailed  int32 = 3
)

// SelectionSource is the timeline model the dock reads its selections from. The
// dock never writes to it; the widget owns the selection set.
type SelectionSource interface {
	Selections() []timelinemodel.Selection
}

// Effects is what one call changed. The shell turns the flags into libobs
// procedure calls, timer changes, timeline mirrors and paints.
type Effects struct {
	Changed            bool
	RangeChanged       bool
	PlayheadChanged    bool
	MaxDurationChanged bool
	ResetZoom          bool
	ClearPreview       bool
	StopPlayer         bool
	PlayRequest        bool
	FrameDue           bool
	StatusCleared      bool
	StatusChanged      bool
	PreviewRequest     bool

	IntervalMs       int
	RangeStart       int64
	RangeEnd         int64
	Playhead         int64
	MaxDuration      int64
	PlayStartUsec    int64
	PreviewUsec      int64
	PreviewRequestID uint64
}

// NewEffects returns the neutral result of a call that changed nothing.
func NewEffects() Effects {
	return Effects{}
}

// merge folds a nested call's effects into the caller's.
func merge(base, nested Effects) Effects {
	base.Changed = base.Changed || nested.Changed
	base.RangeChanged = base.RangeChanged || nested.RangeChanged
	base.PlayheadChanged = base.PlayheadChanged || nested.PlayheadChanged
	base.MaxDurationChanged = base.MaxDurationChanged || nested.MaxDurationChanged
	base.ResetZoom = base.ResetZoom || nested.ResetZoom
	base.ClearPreview = base.ClearPreview || nested.ClearPreview
	base.StopPlayer = base.StopPlayer || nested.StopPlayer
	base.PlayRequest = base.PlayRequest || nested.PlayRequest
	base.FrameDue = base.FrameDue || nested.FrameDue
	base.StatusCleared = base.StatusCleared || nested.StatusCleared
	base.StatusChanged = base.StatusChanged || nested.StatusChanged
	base.PreviewRequest = base.PreviewRequest || nested.PreviewRequest

	if nested.IntervalMs != 0 {
		base.IntervalMs = nested.IntervalMs
	}
	if nested.RangeChanged {
		base.RangeStart = nested.RangeStart
		base.RangeEnd = nested.RangeEnd
	}
	if nested.PlayheadChanged {
		base.Playhead = nested.Playhead
	}
	if nested.MaxDurationChanged {
		base.MaxDuration = nested.MaxDuration
	}
	if nested.PlayRequest {
		base.PlayStartUsec = nested.PlayStartUsec
	}
	if nested.PreviewRequest {
		base.PreviewUsec = nested.PreviewUsec
		base.PreviewRequestID = nested.PreviewRequestID
	}

	return base
}

// Snapshot is the view the Qt shell paints and enables its controls from.
type Snapshot struct {
	BufferActive   bool
	BufferStart    int64
	BufferEnd      int64
	MaxDuration    int64
	Playhead       int64
	FollowLive     bool
	Playing        bool
	PreviewPending bool
	ExportState    int32
	ExportError    int32
	SelectionCount int

	CanPlay           bool
	CanSeekKeyframe   bool
	CanExportSeparate bool
	CanExportMerge    bool
	CanExportAll      bool
	CanClear          bool
}

// Row is one entry of the selections list, with the times offset to the start
// of the buffered window.
type Row struct {
	Index     int
	StartUsec int64
	EndUsec   int64
	SpanUsec  int64
}

// Range is one export range in the cache's microsecond clock.
type Range struct {
	StartUsec int64
	EndUsec   int64
}

type state struct {
	bufferActive bool
	bufferStart  int64
	bufferEnd    int64
	// maxDuration is the cache duration configured in the native replay settings.
	maxDuration int64
	// rangeStart and rangeEnd are the mirrored timeline range; both stay zero
	// until the first packet reaches the cache.
	rangeStart int64
	rangeEnd   int64
	playhead   int64
	followLive bool

	playing       bool
	playStartUsec int64
	playEndUsec   int64
	playStartNs   int64

	pendingPlay      bool
	pendingPlayStart int64

	previewPending       bool
	previewRequestID     uint64
	lastPreviewRequestMs int64

	exportState int32
	exportError int32
}

// Model is the dock state. Every exported method is safe to call from the C
// bridge, which is synchronous but not pinned to one thread.
type Model struct {
	mu       sync.Mutex
	timeline SelectionSource
	state    state
}

// New returns a dock that follows the live edge of an empty buffer.
func New(timeline SelectionSource) *Model {
	return &Model{timeline: timeline, state: state{followLive: true, exportState: ExportIdle}}
}

func (m *Model) selections() []timelinemodel.Selection {
	if m.timeline == nil {
		return nil
	}
	return m.timeline.Selections()
}

/* --------------------------------------------------------------- snapshot */

// Snapshot returns the full paint-side view of the dock.
func (m *Model) Snapshot() Snapshot {
	m.mu.Lock()
	defer m.mu.Unlock()

	s := &m.state
	count := len(m.selections())
	exporting := s.exportState == ExportRunning
	buffered := s.bufferActive && s.bufferEnd > s.bufferStart

	return Snapshot{
		BufferActive:      s.bufferActive,
		BufferStart:       s.bufferStart,
		BufferEnd:         s.bufferEnd,
		MaxDuration:       s.maxDuration,
		Playhead:          s.playhead,
		FollowLive:        s.followLive,
		Playing:           s.playing,
		PreviewPending:    s.previewPending,
		ExportState:       s.exportState,
		ExportError:       s.exportError,
		SelectionCount:    count,
		CanPlay:           buffered,
		CanSeekKeyframe:   s.bufferActive,
		CanExportSeparate: s.bufferActive && count > 0 && !exporting,
		CanExportMerge:    s.bufferActive && count > 1 && !exporting,
		CanExportAll:      buffered && !exporting,
		CanClear:          count > 0 && !exporting,
	}
}

/* ----------------------------------------------------------------- buffer */

// SetMaxTime applies the cache duration configured in the native replay
// settings. The axis keeps its zoom reset with every change.
func (m *Model) SetMaxTime(usec int64) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	effects := NewEffects()
	m.state.setMaxDuration(usec, &effects)
	return effects
}

func (s *state) setMaxDuration(usec int64, effects *Effects) {
	if usec == s.maxDuration {
		return
	}

	s.maxDuration = usec
	effects.MaxDurationChanged = true
	effects.MaxDuration = usec
	effects.ResetZoom = true
	effects.Changed = true
}

// SyncBuffer folds one poll of the output into the dock. It drives the buffer
// lifecycle: switching on follows the live edge from an empty window, switching
// off drops the preview, the range and the playhead.
func (m *Model) SyncBuffer(active bool, startUsec, endUsec, maxTimeUsec int64) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	effects := NewEffects()
	s := &m.state

	if active != s.bufferActive {
		s.bufferActive = active

		if active {
			s.followLive = true
			s.bufferStart = 0
			s.bufferEnd = 0
			s.playhead = 0
			s.rangeStart = 0
			s.rangeEnd = 0
			s.previewPending = false
			s.lastPreviewRequestMs = 0
			s.exportState = ExportIdle
			s.exportError = 0

			effects.RangeChanged = true
			effects.MaxDurationChanged = true
			effects.MaxDuration = s.maxDuration
			effects.ResetZoom = true
			effects.ClearPreview = true
			effects.StatusCleared = true
			effects.Changed = true
		} else {
			effects = merge(effects, s.stopPlayback())
			s.previewPending = false
			s.bufferStart = 0
			s.bufferEnd = 0
			s.playhead = 0
			s.rangeStart = 0
			s.rangeEnd = 0

			effects.RangeChanged = true
			effects.PlayheadChanged = true
			effects.Playhead = 0
			effects.MaxDurationChanged = true
			effects.MaxDuration = s.maxDuration
			effects.ResetZoom = true
			effects.ClearPreview = true
			effects.StatusCleared = true
			effects.Changed = true
		}
	}

	if !active {
		return effects
	}

	if maxTimeUsec > 0 {
		s.setMaxDuration(maxTimeUsec, &effects)
	}

	s.bufferStart = startUsec
	s.bufferEnd = endUsec

	if endUsec > startUsec {
		if s.rangeStart != startUsec || s.rangeEnd != endUsec {
			s.rangeStart = startUsec
			s.rangeEnd = endUsec
			effects.RangeChanged = true
			effects.RangeStart = startUsec
			effects.RangeEnd = endUsec
		}

		if s.followLive {
			s.setPlayhead(endUsec, &effects)
		} else if s.playhead < startUsec {
			s.setPlayhead(startUsec, &effects)
		}
	} else if s.rangeStart != 0 || s.rangeEnd != 0 {
		s.rangeStart = 0
		s.rangeEnd = 0
		effects.RangeChanged = true
		effects.Changed = true
	}

	return effects
}

func (s *state) setPlayhead(usec int64, effects *Effects) {
	if s.playhead == usec {
		return
	}

	s.playhead = usec
	effects.PlayheadChanged = true
	effects.Playhead = usec
	effects.Changed = true
}

/* ---------------------------------------------------------------- preview */

// requestPreview supersedes any request in flight. An inactive output drops the
// decoded frame instead of asking for another one.
func (s *state) requestPreview(usec, nowMs int64) Effects {
	effects := NewEffects()
	s.previewPending = false

	if !s.bufferActive {
		effects.ClearPreview = true
		return effects
	}

	s.previewRequestID++
	s.lastPreviewRequestMs = nowMs
	effects.PreviewRequest = true
	effects.PreviewUsec = usec
	effects.PreviewRequestID = s.previewRequestID
	return effects
}

func (s *state) seekLocked(usec, nowMs int64) Effects {
	effects := NewEffects()
	s.followLive = false
	s.setPlayhead(usec, &effects)
	return merge(effects, s.requestPreview(usec, nowMs))
}

// SeekTo moves the playhead off the live edge and decodes that frame right away.
func (m *Model) SeekTo(usec, nowMs int64) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	return m.state.seekLocked(usec, nowMs)
}

// Scrub follows the playhead while the user drags it, throttling the decode
// requests so the preview does not fall behind.
func (m *Model) Scrub(usec, nowMs int64) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	s := &m.state
	effects := NewEffects()

	if s.playing {
		effects = merge(effects, s.stopPlayback())
	}

	s.followLive = false
	s.setPlayhead(usec, &effects)

	if nowMs-s.lastPreviewRequestMs >= ScrubPreviewMs {
		effects = merge(effects, s.requestPreview(usec, nowMs))
	}

	return effects
}

// GoLive puts the playhead back on the live edge and decodes it.
func (m *Model) GoLive(nowMs int64) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	s := &m.state
	effects := NewEffects()

	if !s.bufferActive || s.bufferEnd <= s.bufferStart {
		return effects
	}

	s.followLive = true
	s.setPlayhead(s.bufferEnd, &effects)
	return merge(effects, s.requestPreview(s.bufferEnd, nowMs))
}

// TickPreview is the idle heartbeat: it asks for a new still every
// IdlePreviewMs while the dock is visible and nothing else is in flight.
func (m *Model) TickPreview(nowMs int64, visible bool) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	s := &m.state
	effects := NewEffects()

	if s.playing || s.previewPending || !visible || !s.bufferActive || s.bufferEnd <= s.bufferStart {
		return effects
	}

	if nowMs-s.lastPreviewRequestMs < IdlePreviewMs {
		return effects
	}

	usec := s.playhead
	if s.followLive {
		usec = s.bufferEnd
	}

	return s.requestPreview(usec, nowMs)
}

// SetPreviewPending records whether the output accepted the last decode request.
func (m *Model) SetPreviewPending(pending bool) {
	m.mu.Lock()
	defer m.mu.Unlock()

	m.state.previewPending = pending
}

/* --------------------------------------------------------------- playback */

// TogglePlayback either pauses and re-seeks the current frame, or asks for a
// playback session starting at the playhead. The shell reports the answer with
// PlaybackStarted.
func (m *Model) TogglePlayback(nowMs int64) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	s := &m.state
	effects := NewEffects()

	if s.playing {
		effects = merge(effects, s.stopPlayback())
		return merge(effects, s.seekLocked(s.playhead, nowMs))
	}

	if !s.bufferActive || s.bufferEnd <= s.bufferStart {
		return effects
	}

	start := s.playhead
	if start < s.bufferStart || start >= s.bufferEnd {
		start = s.bufferStart
	}

	s.pendingPlay = true
	s.pendingPlayStart = start
	effects.PlayRequest = true
	effects.PlayStartUsec = start
	effects.Changed = true
	return effects
}

// PlaybackStarted records the answer of REPLAY_PROC_PLAYER_START.
func (m *Model) PlaybackStarted(accepted bool, nowNs int64) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	s := &m.state
	effects := NewEffects()

	if !accepted || !s.pendingPlay {
		s.pendingPlay = false
		return effects
	}

	s.pendingPlay = false
	s.playing = true
	s.followLive = false
	s.playStartUsec = s.pendingPlayStart
	s.playEndUsec = s.bufferEnd
	s.playStartNs = nowNs

	effects.Changed = true
	effects.IntervalMs = PlayIntervalMs
	return effects
}

func (s *state) stopPlayback() Effects {
	effects := NewEffects()

	if !s.playing {
		return effects
	}

	s.playing = false
	effects.StopPlayer = true
	effects.IntervalMs = IdleIntervalMs
	effects.Changed = true
	return effects
}

// StopPlayback ends the session and reports whether the output still has to be
// told about it.
func (m *Model) StopPlayback() Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	return m.state.stopPlayback()
}

// PlaybackTarget is the wall-clock position the next frame is due at.
func (m *Model) PlaybackTarget(nowNs int64) int64 {
	m.mu.Lock()
	defer m.mu.Unlock()

	s := &m.state
	if !s.playing {
		return s.playStartUsec
	}

	return s.playStartUsec + (nowNs-s.playStartNs)/1000
}

// PlaybackFrame decides what one peek of the playback decoder means: the frame
// is due, it is still ahead of the clock, or the session reached its end.
func (m *Model) PlaybackFrame(nowMs int64, status int32, dtsUsec, targetUsec, width, height, size int64) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	s := &m.state
	effects := NewEffects()

	if !s.playing {
		return effects
	}

	switch status {
	case PlaybackEnd:
		end := s.playEndUsec
		effects = merge(effects, s.stopPlayback())
		effects = merge(effects, s.seekLocked(end, nowMs))
	case PlaybackFailed:
		effects = merge(effects, s.stopPlayback())
	default:
		if dtsUsec >= s.playEndUsec {
			end := s.playEndUsec
			effects = merge(effects, s.stopPlayback())
			effects = merge(effects, s.seekLocked(end, nowMs))
		} else if dtsUsec <= targetUsec && width > 0 && height > 0 && size > 0 {
			effects.FrameDue = true
		}
	}

	return effects
}

// PlaybackAdvanced moves the playhead once a playback frame was decoded.
func (m *Model) PlaybackAdvanced(dtsUsec int64) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	effects := NewEffects()
	m.state.setPlayhead(dtsUsec, &effects)
	return effects
}

/* ----------------------------------------------------------------- export */

// ApplyExportStatus folds one poll of the export state into the dock.
func (m *Model) ApplyExportStatus(exportState, exportError int32) Effects {
	m.mu.Lock()
	defer m.mu.Unlock()

	effects := NewEffects()
	s := &m.state

	if s.exportState == exportState {
		return effects
	}

	s.exportState = exportState
	s.exportError = exportError
	effects.StatusChanged = true
	effects.Changed = true
	return effects
}

// ExportRanges is the range list the export call needs: the selections in list
// order, or the whole buffered window.
func (m *Model) ExportRanges(all bool) []Range {
	m.mu.Lock()
	defer m.mu.Unlock()

	if all {
		if m.state.bufferEnd <= m.state.bufferStart {
			return nil
		}

		return []Range{{StartUsec: m.state.bufferStart, EndUsec: m.state.bufferEnd}}
	}

	selections := m.selections()
	ranges := make([]Range, len(selections))
	for i, selection := range selections {
		ranges[i] = Range{StartUsec: selection.StartUsec, EndUsec: selection.EndUsec}
	}

	return ranges
}

// Rows is the selections list, in timeline order, offset to the window start.
func (m *Model) Rows() []Row {
	m.mu.Lock()
	defer m.mu.Unlock()

	selections := m.selections()
	rows := make([]Row, len(selections))

	for i, selection := range selections {
		start := selection.StartUsec - m.state.bufferStart
		if start < 0 {
			start = 0
		}

		end := selection.EndUsec - m.state.bufferStart
		if end < 0 {
			end = 0
		}

		rows[i] = Row{Index: i, StartUsec: start, EndUsec: end, SpanUsec: end - start}
	}

	return rows
}
