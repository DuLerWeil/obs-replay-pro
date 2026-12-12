// Package replayui hosts the GOUI window inside the OBS plugin process.
package replayui

import (
	"errors"
	"fmt"
	"runtime"
	"sync"
	"time"

	"github.com/golang-gui/goui/layout"
	"github.com/golang-gui/goui/ui"
)

var ErrRunConsumed = errors.New("replay GOUI: application event loop has already exited")

var (
	startOnce sync.Once
	mu        sync.Mutex
	app       ui.App
	startErr  error
	runStarted bool
	tickOnce sync.Once
	done      = make(chan struct{})
)

// Start launches GOUI on a dedicated, OS-thread-locked UI thread. The current
// Go core is loaded as an in-process C shared library by the Windows plugin.
func Start() error {
	startOnce.Do(func() {
		mu.Lock()
		runStarted = true
		mu.Unlock()
		ready := make(chan struct{})
		var readyOnce sync.Once
		signalReady := func() { readyOnce.Do(func() { close(ready) }) }

		go func() {
			runtime.LockOSThread()
			defer runtime.UnlockOSThread()
			err := ui.Run("com.obsreplaypro.plugin", func(a ui.App) ui.RootView {
				mu.Lock()
				app = a
				mu.Unlock()
				tickOnce.Do(func() {
					a.TickFunc(250*time.Millisecond, func() { a.RequestUpdate() })
				})
				signalReady()

				window := ui.Window("obs-replay-pro").
					Title("OBS Replay Pro").
					Chrome(ui.WindowChromeIntegrated).
					Size(1120, 760).
					MinSize(860, 600).
					Center(true).
					OnDestroy(a.Quit).
					Content(ui.VBox(
						ui.HBox(
							ui.Label("OBS Replay Pro"),
							ui.HBox().MainWeight(1),
							ui.Label("OBS 进程内 GOUI"),
							ui.Label("● 已加载"),
						).Spacing(12).CrossAlign(layout.CrossCenter),
						ui.HBox(
							ui.Button("启动 / 停止缓存").OnClick(func() { QueueAction(ActionToggleBuffer) }),
							ui.Button("保存回放").OnClick(func() { QueueAction(ActionSaveReplay) }),
							ui.Button("导出全部").OnClick(func() { QueueAction(ActionExportAll) }),
						).Spacing(8),
						ui.HBox(
							ui.Button("后退 5 秒").OnClick(func() { QueueAction(ActionSeekBackward) }),
							ui.Button("前进 5 秒").OnClick(func() { QueueAction(ActionSeekForward) }),
							ui.Button("回到实时").OnClick(func() { QueueAction(ActionGoLive) }),
						).Spacing(8),
						ui.HBox(
							ui.VBox(
								ui.Label("实时预览"),
								ui.VBox(
									ui.Label(dockBufferStatus()),
									ui.Label(mediaVideoStatus()),
									ui.Label("预览渲染：GPU 互操作待接入"),
								).Spacing(10).MainWeight(1),
							).Spacing(12).MainWeight(3),
							ui.VBox(
								ui.Label("回放缓存"),
								ui.Label(dockCacheStatus()),
								ui.Label(dockPlaybackStatus()),
								ui.Label("音轨"),
								ui.Label(mediaAudioStatus()),
							).Spacing(16).MainWeight(1),
						).Spacing(16).MainWeight(3),
						ui.VBox(
							ui.Label("时间轴"),
							ui.Label(dockTimelineStatus()),
						).Spacing(10).MainWeight(1),
						ui.HBox(
							ui.Label("导出"),
							ui.HBox().MainWeight(1),
							ui.Label(dockExportStatus()),
						).Spacing(12).CrossAlign(layout.CrossCenter),
					).Spacing(18).Padding(24))
				return ui.Root().Windows(window)
			})
			mu.Lock()
			startErr = err
			app = nil
			mu.Unlock()
			signalReady()
			close(done)
		}()

		<-ready
	})
	mu.Lock()
	defer mu.Unlock()
	select {
	case <-done:
		if startErr == nil {
			return ErrRunConsumed
		}
	default:
	}
	return startErr
}

// Stop requests orderly shutdown of the in-process GOUI event loop.
func Stop() {
	mu.Lock()
	current := app
	started := runStarted
	mu.Unlock()
	if current != nil {
		current.Quit()
	}
	if started {
		<-done
	}
}

// Done is closed after the GOUI event loop has returned.
func Done() <-chan struct{} { return done }

func mediaVideoStatus() string {
	video, _ := mediaState()
	if video {
		return "已收到 OBS 原始视频回调（帧数据未复制）"
	}
	return "尚未收到 OBS 原始视频回调"
}

func mediaAudioStatus() string {
	_, audio := mediaState()
	if audio {
		return "已收到 OBS 原始音频回调（帧数据未复制）"
	}
	return "尚未收到 OBS 原始音频回调"
}

func dockBufferStatus() string {
	state := currentDockState()
	if !state.BufferActive {
		return "回放缓存：未启动"
	}
	return fmt.Sprintf("回放缓存：运行中 · %.1f / %.1f 秒", float64(state.BufferEnd-state.BufferStart)/1e6, float64(state.MaxDuration)/1e6)
}

func dockCacheStatus() string {
	state := currentDockState()
	if !state.BufferActive {
		return "等待缓存启动"
	}
	return fmt.Sprintf("已选片段：%d · 缓存时长 %.1f 秒", state.SelectionCount, float64(state.BufferEnd-state.BufferStart)/1e6)
}

func dockPlaybackStatus() string {
	if currentDockState().Playing {
		return "回放：播放中"
	}
	return "回放：暂停"
}

func dockTimelineStatus() string {
	state := currentDockState()
	if !state.BufferActive || state.BufferEnd <= state.BufferStart {
		return "时间轴：等待缓存数据"
	}
	return fmt.Sprintf("时间轴：0.00 — %.2f 秒 · 播放头 %.2f 秒", float64(state.BufferEnd-state.BufferStart)/1e6, float64(state.Playhead-state.BufferStart)/1e6)
}

func dockExportStatus() string {
	state := currentDockState()
	switch state.ExportState {
	case 1:
		return "导出：进行中"
	case 2:
		return "导出：完成"
	case 3:
		return fmt.Sprintf("导出失败（错误码 %d）", state.ExportError)
	default:
		return "导出：空闲"
	}
}
