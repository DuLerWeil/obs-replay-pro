package replayui

import "sync/atomic"

// DockSnapshot is a copied, immutable view of the OBS replay controller state.
type DockSnapshot struct {
	BufferActive   bool
	BufferStart    int64
	BufferEnd      int64
	MaxDuration    int64
	Playhead       int64
	Playing        bool
	ExportState    int32
	ExportError    int32
	SelectionCount int32
}

var dockSnapshotValue atomic.Pointer[DockSnapshot]

func UpdateDockState(snapshot DockSnapshot) {
	copy := snapshot
	dockSnapshotValue.Store(&copy)
}

func currentDockState() DockSnapshot {
	if snapshot := dockSnapshotValue.Load(); snapshot != nil {
		return *snapshot
	}
	return DockSnapshot{}
}
