package replayui

import "testing"

func TestUpdateMediaState(t *testing.T) {
	UpdateMediaState(false, false)
	video, audio := mediaState()
	if video || audio {
		t.Fatal("initial media state should be inactive")
	}

	UpdateMediaState(true, false)
	video, audio = mediaState()
	if !video || audio {
		t.Fatalf("unexpected video/audio state: %v/%v", video, audio)
	}

	UpdateMediaState(true, true)
	video, audio = mediaState()
	if !video || !audio {
		t.Fatalf("unexpected video/audio state: %v/%v", video, audio)
	}

	UpdateMediaState(false, false)
}
