// Panel entry points of the Go core.
//
// The plugin loads this library and calls replay_core_ui_start once with its
// single dispatch entry point. Everything the panel needs from libobs goes back
// through that pointer, so this side never links against OBS.
package main

/*
#include <stdint.h>

// The plugin passes its dispatch entry point as an opaque pointer; the first
// call casts it back to the exact signature the two sides agreed on.
typedef int32_t (*replay_core_host_call)(int32_t op, const void *in, void *out);

static int32_t replay_host_dispatch(void *call, int32_t op, const void *in, void *out)
{
	return ((replay_core_host_call)call)(op, in, out);
}
*/
import "C"

import (
	"unsafe"

	"github.com/DuLerWeil/obs-replay-pro/core/internal/panel"
)

//export replay_core_ui_start
func replay_core_ui_start(call unsafe.Pointer) C.int32_t {
	started := panel.Start(func(op int32, in, out unsafe.Pointer) int32 {
		return int32(C.replay_host_dispatch(call, C.int32_t(op), in, out))
	})

	if !started {
		return 0
	}
	return 1
}

//export replay_core_ui_toggle
func replay_core_ui_toggle() {
	panel.Toggle()
}

//export replay_core_ui_shutdown
func replay_core_ui_shutdown() {
	panel.Shutdown()
}
