// Command replay-pro-desktop is the standalone native desktop shell.
// Business state remains in core; this process owns presentation and IPC.
package main

import (
	"log"

	"github.com/golang-gui/goui/layout"
	"github.com/golang-gui/goui/ui"
)

func section(title, detail string) ui.View {
	return ui.VBox(
		ui.Label(title),
		ui.Label(detail),
	).Spacing(8)
}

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
				ui.Label("独立桌面端"),
				ui.Label("● 未连接"),
			).Spacing(12).CrossAlign(layout.CrossCenter),

			ui.HBox(
				ui.VBox(
					ui.Label("实时预览"),
					ui.VBox(
						ui.Label("等待 OBS 插件连接"),
						ui.Label("连接后将在此显示回放预览"),
					).Spacing(10).MainWeight(1),
				).Spacing(12).MainWeight(3),

				ui.VBox(
					section("回放状态", "尚未收到 OBS 状态"),
					section("录制缓存", "等待连接后读取缓存时长与状态"),
					section("音轨", "音轨配置由 OBS 插件提供"),
				).Spacing(20).MainWeight(1),
			).Spacing(16).MainWeight(3),

			ui.VBox(
				ui.Label("时间轴"),
				ui.Label("时间轴数据将在 IPC 快照接通后显示"),
				ui.Label("片段列表"),
				ui.Label("尚无可用片段"),
			).Spacing(10).MainWeight(1),

			ui.HBox(
				ui.Label("导出"),
				ui.HBox().MainWeight(1),
				ui.Label("导出任务将在连接后启用"),
			).Spacing(12).CrossAlign(layout.CrossCenter),
		).Spacing(18).Paddings(24))
	return ui.Root().Windows(window)
}

func main() {
	if err := ui.Run("com.obsreplaypro.desktop", build); err != nil {
		log.Fatal(err)
	}
}
