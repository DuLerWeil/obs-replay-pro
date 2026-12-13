package replayui

import (
	"embed"

	"fyne.io/fyne/v2"
)

//go:embed icons/*.svg
var panelIcons embed.FS

func panelIcon(name string) fyne.Resource {
	data, err := panelIcons.ReadFile("icons/" + name)
	if err != nil {
		panic("replayui: missing icon " + name)
	}
	return fyne.NewStaticResource(name, data)
}

var (
	iconMediaPrevious = panelIcon("media_previous.svg")
	iconMediaPlay     = panelIcon("media_play.svg")
	iconMediaPause    = panelIcon("media_pause.svg")
	iconMediaNext     = panelIcon("media_next.svg")
	iconChevronRight  = panelIcon("right.svg")
	iconSaveSelection = panelIcon("replay-save-selection.svg")
	iconSaveMerge     = panelIcon("replay-save-merge.svg")
	iconSaveAll       = panelIcon("replay-save-all.svg")
)
