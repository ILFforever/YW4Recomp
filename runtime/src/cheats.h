/* Cheats (cheats.c): the overlay's Cheats page switches them (settings.c's cheats table, saved in settings.ini). */
#ifndef YW4_CHEATS_H
#define YW4_CHEATS_H

#include <stdio.h>

/* YW4_CHEATS: 0 hides the overlay's Cheats page and turns every cheat off (the launcher's "Cheats" setting passes
 * it); anything else, or unset, shows it. */
int cheats_allowed(void);
/* yw4 --cheats: what this game has, for the launcher's Manage cheats page, so a new cheat needs no new launcher (decision 0074). */
void cheats_print(FILE *out);
/* Unlimited Crank-a-kai (YW4_CHEAT_CRANK): 1 on, 0 off, as chosen (cheats_allowed() decides whether it acts). */
int cheat_crank_get(void);
void cheat_crank_toggle(void);
/* Unlimited coins (YW4_CHEAT_COINS): spending a Crank-a-kai coin keeps its count; 1 on, 0 off, as chosen. */
int cheat_coins_get(void);
void cheat_coins_toggle(void);
/* Unlimited Arks (YW4_CHEAT_ARKS, Ark Scan): as chosen: 0 off, 1 the Arks that work once a day, 2 the ones that work once too. */
enum { CHEAT_ARKS_OFF, CHEAT_ARKS_DAILY, CHEAT_ARKS_ALL, CHEAT_ARKS_N };
int cheat_arks_get(void);
void cheat_arks_next(void);
/* 1: an Ark of this kind isn't used up now (0 while cheats aren't allowed) */
int cheat_arks_unlimited(int daily);

#endif
