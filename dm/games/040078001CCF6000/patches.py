# STREET FIGHTER 6 (040078001CCF6000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies those of a module's
# NSO build ID ("Registered patches" there).

# main faba45b8: the fight at real speed below 60 fps (dm/host/hle_fpslock.c re_steps). app.bFixedUpdate.update runs round(BaseFps / MaxFps) steps of 1/60 s a frame, or, while the byte
# at its +0xb0 is set, as many as fit in the real time that passed. The fight sets the byte for the intro and at the end of a round, and clears it for the round with these two stores
# (w8 = 0x100, x20 the flow). The callback makes w8 0x101, which keeps it set. Both words are position independent and checked by the rewriter. Names and addresses come from the
# engine's type database, read in the running game (docs/reference/frame-rate.md)
_RE_STEPS = 30   # OBS_RE_STEPS in dm/host/dm.h
OBS = {
  'faba45b8f2817e968f036338175a158f': [
    (0x7604b20, _RE_STEPS, '79016288', "app.battle.bBattleFlow.updateIntro: real-time stepping off after the intro (strh w8,[x20,#0xb0])"),
    (0x7604f8c, _RE_STEPS, '79016288', "app.battle.bBattleFlow.updateSetupRound: real-time stepping off for the round (strh w8,[x20,#0xb0])"),
  ],
}

# How general each patch is and could be (dm/tools/docs_patches.py "Binding", listed in docs/agents/game-patches.md)
BINDING = [
    {'what': "the fight's steps follow real time, so it keeps its speed below 60 fps (DM_FPS_DECOUPLE)",
     'now': 'build', 'goal': 'game', 'purpose': 'frame rate',
     'why': "app.battle.bBattleFlow is the game's own code; the engine's type database names its methods, but fills in their addresses only when the game runs",
     'blocked': 'one build on hand (1.0.17); the two functions could be found by fingerprint',
     'checked': '1.0.17 by disassembly, 2026-12-30: both original words read from main (faba45b8)'},
]
