/* Running modes (issue #18; run.c): DEFAULT (the game's), ALWAYS, TOGGLE, HOLD, UNTIL STOP, all with one Run input.
 * The values go in settings.ini: new modes are added at the end. */
#ifndef YW4_RUN_H
#define YW4_RUN_H

enum { RUN_DEFAULT, RUN_ALWAYS, RUN_TOGGLE, RUN_HOLD, RUN_UNTIL_STOP, RUN_MODES };

int run_mode(void);
void run_mode_set(int mode);
const char *run_mode_name(int mode);  /* upper case, for the Controls page */
const char *run_mode_save(int mode);  /* the settings file's value */

/* The B BUTTON row: B only jumps, however long it is held (YW4_B_JUMP_ONLY). */
int run_b_jump_only(void);        /* the setting */
void run_b_jump_only_set(int on);
int run_b_jump_only_active(void); /* and in use: not in DEFAULT, where B is the only way to run */

#endif
