#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Starts the in-process OBS controller. It uses libobs callbacks and does not
 * create widgets or depend on Qt. */
bool replay_controller_start(void);
void replay_controller_stop(void);

#ifdef __cplusplus
}
#endif
