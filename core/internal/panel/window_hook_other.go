//go:build !windows

package panel

func (rt *panelRuntime) installCloseHook() {}

func (rt *panelRuntime) uninstallCloseHook() {
	rt.hwnd.Store(0)
}

func (rt *panelRuntime) wakeWindow() {
	rt.requestRedraw()
}
