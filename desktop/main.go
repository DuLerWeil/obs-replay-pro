// Command replay-pro-desktop is the standalone native desktop shell.
// Business state remains in core; this process owns presentation and IPC.
package main

import (
	"log"

	"github.com/golang-gui/goui/layout"
	"github.com/golang-gui/goui/ui"
)

func build(app ui.App) ui.RootView {
	window := ui.Window("replay-pro").
		Title("OBS Replay Pro").
		Chrome(ui.WindowChromeIntegrated).
		Size(1120, 760).
		MinSize(860, 600).
		Center(true).
		OnDestroy(app.Quit).
		Content(ui.VBox(
			ui.HBox(
				ui.Label("OBS Replay Pro"),
				ui.HBox().MainWeight(1),
				ui.Label("独立桌面端 · 预览骨架"),
			).Spacing(12).CrossAlign(layout.CrossCenter),
			ui.VBox(
				ui.Label("正在等待 OBS 插件连接"),
				ui.Label("控制协议与原生窗口已建立；下一阶段接入命名管道和实时状态。"),
			).Spacing(8),
		).Spacing(20).Paddings(24))
	return ui.Root().Windows(window)
}

func main() {
	if err := ui.Run("com.obsreplaypro.desktop", build); err != nil {
		log.Fatal(err)
	}
}
