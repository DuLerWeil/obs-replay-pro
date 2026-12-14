//go:build windows

package panel

import (
	"sync"
	"syscall"
)

var (
	user32DLL   = syscall.NewLazyDLL("user32.dll")
	kernel32DLL = syscall.NewLazyDLL("kernel32.dll")

	procCallWindowProcW    = user32DLL.NewProc("CallWindowProcW")
	procEnumThreadWindows  = user32DLL.NewProc("EnumThreadWindows")
	procGetWindowLongPtrW  = user32DLL.NewProc("GetWindowLongPtrW")
	procPostMessageW       = user32DLL.NewProc("PostMessageW")
	procSetWindowLongPtrW  = user32DLL.NewProc("SetWindowLongPtrW")
	procGetCurrentThreadID = kernel32DLL.NewProc("GetCurrentThreadId")
)

var (
	gwlpWndProc = ^uintptr(3) // -4, sign-extended

	wmNull      = uintptr(0x0000)
	wmClose     = uintptr(0x0010)
	wmNCDestroy = uintptr(0x0082)
)

var (
	hookMu      sync.Mutex
	hookHWND    uintptr
	hookOldProc uintptr
	hookRT      *panelRuntime
	enumFound   uintptr
)

var enumThreadProc = syscall.NewCallback(func(hwnd, lParam uintptr) uintptr {
	enumFound = hwnd
	return 0
})

// panelWndProc intercepts WM_CLOSE before gogpu sees it. gogpu's Windows
// backend treats WM_CLOSE as an unconditional quit and cannot be vetoed through
// SetOnClose, which would tear down the app and leave the panel without a
// window. Swallowing the message lets the runtime hide the window and stay
// alive for the next Toggle.
var panelWndProc = syscall.NewCallback(func(hwnd, msg, wParam, lParam uintptr) uintptr {
	hookMu.Lock()
	rt := hookRT
	old := hookOldProc
	active := rt != nil && hwnd == hookHWND

	if active && msg == wmClose {
		hookMu.Unlock()
		rt.desired.Store(false)
		rt.requestRedraw()
		return 0
	}

	if active && msg == wmNCDestroy {
		hookHWND = 0
		hookOldProc = 0
		hookRT = nil
		procSetWindowLongPtrW.Call(hwnd, gwlpWndProc, old)
		hookMu.Unlock()
		if old != 0 {
			result, _, _ := procCallWindowProcW.Call(old, hwnd, msg, wParam, lParam)
			return result
		}
		return 0
	}
	hookMu.Unlock()

	if old == 0 {
		return 0
	}
	result, _, _ := procCallWindowProcW.Call(old, hwnd, msg, wParam, lParam)
	return result
})

func (rt *panelRuntime) installCloseHook() {
	threadID, _, _ := procGetCurrentThreadID.Call()
	enumFound = 0
	procEnumThreadWindows.Call(threadID, enumThreadProc, 0)
	hwnd := enumFound
	if hwnd == 0 {
		return
	}

	old, _, _ := procGetWindowLongPtrW.Call(hwnd, gwlpWndProc)
	if old == 0 {
		return
	}

	hookMu.Lock()
	hookHWND = hwnd
	hookOldProc = old
	hookRT = rt
	hookMu.Unlock()

	prev, _, _ := procSetWindowLongPtrW.Call(hwnd, gwlpWndProc, panelWndProc)
	if prev == 0 {
		hookMu.Lock()
		if hookRT == rt {
			hookHWND = 0
			hookOldProc = 0
			hookRT = nil
		}
		hookMu.Unlock()
		return
	}
	rt.hwnd.Store(hwnd)
}

func (rt *panelRuntime) uninstallCloseHook() {
	rt.hwnd.Store(0)

	hookMu.Lock()
	if hookRT != rt {
		hookMu.Unlock()
		return
	}
	hwnd := hookHWND
	old := hookOldProc
	hookHWND = 0
	hookOldProc = 0
	hookRT = nil
	hookMu.Unlock()

	if hwnd != 0 && old != 0 {
		procSetWindowLongPtrW.Call(hwnd, gwlpWndProc, old)
	}
}

func (rt *panelRuntime) wakeWindow() {
	if hwnd := rt.hwnd.Load(); hwnd != 0 {
		if ok, _, _ := procPostMessageW.Call(hwnd, wmNull, 0, 0); ok != 0 {
			return
		}
	}
	rt.requestRedraw()
}
