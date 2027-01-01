/* Loading screens (loading.c): whether the game's loading screen is up. */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

int loading_active(void);
int loading_just_now(void);  /* up, or less than a second ago: the game's flag goes before the black has faded */

#ifdef __cplusplus
}
#endif
