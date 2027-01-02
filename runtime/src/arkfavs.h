/* The player's favourite Arks (docs/decisions/0096-ark-book.md), by the lowest number of each place in the Ark Book, in
 * ark_favourites.txt next to settings.ini (YW4_ARK_FAVOURITES: another file). Without a settings file they last until the
 * game closes. Any thread. arkfavs.c */
#ifndef YW4_ARKFAVS_H
#define YW4_ARKFAVS_H
#include <stdint.h>

int arkfavs_has(uint32_t ark);
int arkfavs_toggle(uint32_t ark, const char *name);  /* saved at once; name: for who reads the file. 1: it is one now */
#endif
