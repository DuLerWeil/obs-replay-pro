package replayui

import "testing"

func TestActionQueue(t *testing.T) {
	for {
		if TakeAction() == ActionNone {
			break
		}
	}
	if QueueAction(ActionNone) || QueueAction(99) {
		t.Fatal("invalid action accepted")
	}
	if !QueueAction(ActionToggleBuffer) || !QueueAction(ActionSaveReplay) || !QueueAction(ActionSeekBackward) || !QueueAction(ActionSeekForward) || !QueueAction(ActionGoLive) {
		t.Fatal("valid actions were not queued")
	}
	if got := TakeAction(); got != ActionToggleBuffer {
		t.Fatalf("first action = %d, want %d", got, ActionToggleBuffer)
	}
	if got := TakeAction(); got != ActionSaveReplay {
		t.Fatalf("second action = %d, want %d", got, ActionSaveReplay)
	}
	for _, want := range []int32{ActionSeekBackward, ActionSeekForward, ActionGoLive} {
		if got := TakeAction(); got != want {
			t.Fatalf("queued action = %d, want %d", got, want)
		}
	}
	if got := TakeAction(); got != ActionNone {
		t.Fatalf("empty queue action = %d, want %d", got, ActionNone)
	}
}

func TestDockStateSnapshot(t *testing.T) {
	want := DockSnapshot{BufferActive: true, BufferStart: 100, BufferEnd: 900, MaxDuration: 1000, Playhead: 800, Playing: true, ExportState: 1, SelectionCount: 2}
	UpdateDockState(want)
	if got := currentDockState(); got != want {
		t.Fatalf("snapshot = %+v, want %+v", got, want)
	}
}
