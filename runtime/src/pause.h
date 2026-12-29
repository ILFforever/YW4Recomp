/* The overlay's pause: where the game's own pause is (pause.c). */
#ifndef YW4_PAUSE_H
#define YW4_PAUSE_H

enum {
    PAUSE_OFF,
    PAUSE_WANTED,  /* Plus is being pressed for the player */
    PAUSE_ON,      /* the game is paused: its pause screen is open (hidden by the window) */
    PAUSE_RESUME,  /* resume asked: A on Continue until the game has left its pause */
    PAUSE_TITLE,   /* Return to Title asked: its buttons pressed (window.c) until the game has left its pause */
};

int pause_state(void);
void pause_request(void);  /* before pressing Plus for the player */
int pause_resume(void);    /* paused -> resume asked; 0 if the game isn't paused */
int pause_to_title(void);  /* paused -> Return to Title asked; 0 if the game isn't paused */
void pause_forget(void);   /* give up (the game didn't pause, or didn't resume) */
/* 1 while the title screen's menus are up (SceneTitle until SceneRpg): the mouse works them as a menu (bindings.c),
 * and HUD LAYOUT keeps them in the middle (gpu_draw.c) */
int scene_on_title(void);
/* 1 from the game itself opening until the title does; 0 also for the logos and notices before the first title. */
int scene_in_game(void);

#endif
