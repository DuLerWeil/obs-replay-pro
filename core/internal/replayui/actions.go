package replayui

const (
	ActionNone int32 = iota
	ActionToggleBuffer
	ActionSaveReplay
	ActionTogglePlayback
	ActionExportAll
	ActionSeekBackward
	ActionSeekForward
	ActionGoLive
)

var uiActions = make(chan int32, 32)

// QueueAction posts a UI command for the OBS-side controller to consume.
func QueueAction(action int32) bool {
	if action <= ActionNone || action > ActionGoLive {
		return false
	}
	select {
	case uiActions <- action:
		return true
	default:
		return false
	}
}

// TakeAction is called by the OBS-side controller on its owning thread.
func TakeAction() int32 {
	select {
	case action := <-uiActions:
		return action
	default:
		return ActionNone
	}
}
