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
							ui.VBox(
								ui.Label("实时预览"),
								ui.VBox(
									ui.Label("等待回放输出启动"),
									ui.Label(mediaVideoStatus()),
								).Spacing(10).MainWeight(1),
							).Spacing(12).MainWeight(3),
							ui.VBox(
								ui.Label("回放缓存"),
								ui.Label("等待缓存状态"),
								ui.Label("音轨"),
								ui.Label(mediaAudioStatus()),
							).Spacing(16).MainWeight(1),
						).Spacing(16).MainWeight(3),
						ui.VBox(
							ui.Label("时间轴"),
							ui.Label("回放区间与片段将在核心状态接入后显示"),
						).Spacing(10).MainWeight(1),
						ui.HBox(
							ui.Label("导出"),
							ui.HBox().MainWeight(1),
							ui.Label("导出任务状态"),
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
		return "OBS 原始视频回调：活动中（帧数据未复制）"
	}
	return "OBS 原始视频回调：等待帧"
}

func mediaAudioStatus() string {
	_, audio := mediaState()
	if audio {
		return "OBS 原始音频回调：活动中（帧数据未复制）"
	}
	return "OBS 原始音频回调：等待帧"
}
