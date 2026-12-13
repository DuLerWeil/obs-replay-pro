package replayui

import (
	"os"
	"path/filepath"
	"sync"

	"fyne.io/fyne/v2"
	"fyne.io/fyne/v2/theme"
)

// cjkTheme swaps the bundled Fyne faces for a system font that covers the
// Chinese labels used by the replay panel.
type cjkTheme struct {
	fyne.Theme
}

func (cjkTheme) Font(fyne.TextStyle) fyne.Resource {
	if font := loadCJKFont(); font != nil {
		return font
	}
	return theme.DefaultTheme().Font(fyne.TextStyle{})
}

var (
	cjkFontOnce sync.Once
	cjkFont     fyne.Resource
)

func loadCJKFont() fyne.Resource {
	cjkFontOnce.Do(func() {
		windir := os.Getenv("WINDIR")
		if windir == "" {
			windir = `C:\Windows`
		}
		for _, name := range []string{"simhei.ttf", "msyh.ttc", "Deng.ttf"} {
			path := filepath.Join(windir, "Fonts", name)
			data, err := os.ReadFile(path)
			if err != nil || len(data) == 0 {
				continue
			}
			cjkFont = fyne.NewStaticResource(name, data)
			return
		}
	})
	return cjkFont
}
