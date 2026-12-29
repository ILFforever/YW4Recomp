/* Battles (battle.c): whether the game's battle scene is running. */
#ifndef YW4_BATTLE_H
#define YW4_BATTLE_H

/* 1 while a battle runs (its scene updated less than a quarter second ago). */
int battle_active(void);
/* 1 while the battle is a Blasters mission (yw::CSceneMultiPlay). */
int battle_busters(void);
/* The stage of the battle (its yw::battlescene state), 0 outside one and in Blasters, which has states of its own. */
enum { BATTLE_INIT = 1, BATTLE_MAIN, BATTLE_START_MENU, BATTLE_STOPWATCH, BATTLE_MENU, BATTLE_EVENT, BATTLE_END_EVENT,
       BATTLE_ESCAPE, BATTLE_END, BATTLE_GAME_OVER, BATTLE_RESULT };
int battle_stage(void);

#endif
