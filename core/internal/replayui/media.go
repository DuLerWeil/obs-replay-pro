package replayui

import "sync/atomic"

var rawVideoActive atomic.Bool
var rawAudioActive atomic.Bool

// UpdateMediaState publishes callback-presence telemetry without retaining or
// copying OBS-owned frame/audio buffers. The callback data remains borrowed.
func UpdateMediaState(videoActive, audioActive bool) {
	rawVideoActive.Store(videoActive)
	rawAudioActive.Store(audioActive)
}

func mediaState() (bool, bool) {
	return rawVideoActive.Load(), rawAudioActive.Load()
}
