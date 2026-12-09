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

#ifdef __cplusplus
}
#endif
