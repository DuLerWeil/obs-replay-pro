#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Creates the replay dock and hands it to the OBS frontend. Does nothing when
 * the dock already exists or the frontend rejects it. */
void replay_dock_register(void);

/* Removes and destroys the dock created by replay_dock_register(). The frontend
 * owns the widget, so this only tells it to let go. */
void replay_dock_unregister(void);

/* Creates the Qt-backed OBS controller without registering a visible Qt dock.
 * GOUI owns the visible window; this object temporarily reuses the existing
 * OBS output/encoder orchestration until it is separated from QWidget. */
void replay_dock_create_controller(void);
void replay_dock_destroy_controller(void);

#ifdef __cplusplus
}
#endif
