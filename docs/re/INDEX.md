# RE encyclopedia (read first; grep the rest)
Files: `funcs.txt` (DOL code by unit + named data + runtime sources, grep it), `rels/<mod>.txt` (REL modules),
regenerate: `python -I tools/gen_encyclopedia.py` (source: decomp `../sonicheroes`, real C/C++ in `src/`, `include/`).
Recomp names: DOL `sub_XXXXXXXX` in `ppc/ppc_recomp.*.cpp`; map `config/G9SE8P.map`; REL `fn_<modid>_<off>`.
Grep: `grep -n "STORYMANAGE" docs/re/funcs.txt`, address→unit: find `@unit a-b` / `~ a-b` range holding it.

## Memory / ABI
- MEM1 0x80000000 24 MB. r13 (SDA) 0x80432D60, r2 (SDA2) see `_SDA2_BASE_`. Args r3..r10, f1..; ret r3/f1.
- Runtime access: `Read32/Write32/Read16/Write16` (runtime.h), `GuestPtr(ea)`. Per-frame hook: `hook_GXCopyDisp` (hle.cpp).
- Calls into guest from native: set ctx.r3.., `ctx.lr`, call `sub_X(ctx, base)` (ppc_symbols.h) on the guest thread.

## Game flow
- Game manager 0x8029C310 (vt 0x80240E2C), Exec sub_8001B120 = switch(+0x0C) 0..0x11, jump table 0x80240E64.
  = ACTION Action, see below.
- StoryManage 0x8042C7E0 {STORY_TYPE currentStory; s32 seqStep}; storyInfo 0x8028CA48 [5]{STORY_TABLE*,ele};
  storyTable_Sonic/Dark/Roses/Chaotix/Last 0x8028C448/58C/6D0/820/964 (entries {seqFlag, SEQ_TYPE, data}).
  STORYMANAGE::SetStory/StepStageSeq/WarpSeqStep… in game/storyTable.cpp 801380B8-80138ECC.
- STORY_TYPE 0 Sonic 1 Dark 2 Roses 3 Chaotix 4 Last.
- ACTIONSTAGE_NUMBER (include/game/storyTable.h): 1 test(grey) 2 SeasideHill 3 OceanPalace 4 GrandMetropolis
  5 PowerPlant 6 CasinoPark 7 BINGOHighway 8 RailCanyon 9 BulletStation 10 FrogForest 11 LostJungle 12 HangCastle
  13 MysticMansion 14 EggFleet 15 FinalFortress 16-24 bosses (EggHawk, VsTeam1, RobotCarnival, EggAlbatross,
  VsTeam2, RobotStorm, EggEmperor, MetalMadness, MetalOverlord) 25 tutorial 26-28 bonus 29-35 special
  36 train_50 37-51 2P battle 52-61 bonus.
- Stage→REL table 0x80240B10 {u32 id, char* module}: pairs share a REL (2,3→stage01; 4,5→stage03 …),
  bosses reuse action RELs, 22-24 stage26/27/28, 26-28 stage31/32/33, 29-35 + 52-61 stage40.
- stage00D.rel (id 1, grey test level) was linked against an OLDER main.dol: its imports hit wrong
  addresses (bl 801C7184 = mid __ieee754_pow instead of _savegpr). Unusable. Don't split the map for it.
- Start/goal locators: gStartStageLocator 0x8024FEB0, gGoalStageLocator 0x8025105C, gIntroStageLocator 0x80252970.

## Text / language
- Language byte 0x80452C33 (*(u32*)0x8042C180 +0x13): 0 jp 1 en 2 fr 3 es 4 de 5 it 6 ko. Save overrides it;
  runtime forces it each frame (`SyncGameLanguage`, options_hex.cpp). Text*.utx table 0x8028ADA0 (stride 0x18).
- OnLangChange__Fv 800CE0CC, MESSAGE::DisplayMessage 800CE5F0, DispMessageTask ctor 80111C24,
  eventVoiceTopList__14EventVoiceList 0x8023AAB0, MessageEuc 0x8042C478.

## Top level / modes
- MAIN::Loop 0x80015F14 switches on MODESWITCH (*(u32*)0x8042C180): s8 flags[0x2C] at +i (lang +0x13),
  words +0x2C..+0x40 via idx 0x2D..0x32; idx 0x30 = mode @+0x38, 0x31 = nextMode @+0x3C.
  SetModeSwitch 0x8001F4E8 (r3=MODESWITCH*, r4=idx, r5=val). Flags: 0x27 story, 0x18 demo, 0x28 rule
  (0 normal, 1 extra mission?), 0x1E playMode, 0x24 gameRule.
- mobject_table 0x80253068: mode 0/1/4 menu host EasySelect @0x80303EC8 (Init 800A9ED4 Loop 800A99F8
  End 800A9D20; write +4 = 5 → menu exits → mode 2), 2 Action (Init 8001D3F0 Loop 8001B120 End 8001D32C),
  3 debug stage select @0x8042C458 (START handler fn_800C7E34), 5 movie.

## ACTION (the "manager" 0x8029C310, decomp src/game/action.cpp:166)
- +0x0C mode: 1 load … 5 play, 6 pause, 7 freeze, 8 exit, 12 goal. +0x20 pause allowed (1 = yes; 0 during events). +0x2C stage.
- +0x3C stageConnect[] (queue). +0x23C teams[4] (u32; P1 0x8029C54C; -1 none; 0 Sonic 1 Dark 2 Rose 3 Chaotix).
- InitStageAndTeamInfo 0x8001938C (r3=Action), SetStageConnect 0x8001936C (r3,idx,stage),
  SetTeam 0x8001934C (r3,player,team), SetPlayMode 0x800191F8 (r3,playMode,gameRule).
- Direct start (boot into a stage): Init; SetStageConnect(0,stage); SetTeam(0,team); SetPlayMode(0,0);
  modeswitch 0x27/0x18/0x28 = 0; EasySelect+4 = 5 while mode is 0/1/4. Verified: any team on any stage.
- Spawn: subInit fn_8001C484 loop → team ctor fn_8009DFE0(Malloc(0x280),1,player,team,player,0/1,*(r13-0x6C58));
  team objects lbl_80303DC8[4]. Stage 23 forces team 2, 24 forces team 0. SetStory 0x80138C78.
- Victory: ACTION::SetGoalAction 0x80019898 (r3=Action, r4=teamNo 0) only in mode 5/7 → mode 12, goal pose, results.

## Hints / dialogue
- DispMessageTask* at 0x8042C610 (created in stage by fn_80110C38; ctor 0x80111C24 loads font/hint%03d<lang>.bin,
  number = stage id; menus hintmenu*.bin). Table *(task+0x80): 12-byte {s16 id; s16 variant; u32 text; s16 len;
  s16 start}, ends at id 0. variant = speaking character (-1 any).
- Show: fn_8011137C (r3=task, r4=variant, r5=id) → 0 if busy (task+0x2C!=0 or +0x58!=-1) or not found.
  fn_80111578(r3,id) = variant -1 (TMissionFailure 0x12B). Hint rings fn_3_6EF20 → fn_80111558, id = u16 ring+0x50,
  variant = byte+1 of 0x802AD0D0[char]. Voice table lbl_8025BA98 {s32 sound; s16 id; s16 sub} via fn_800CB368.
- MESSAGE::DisplayMessage 800CE5F0 only draws. OnLangChange 800CE0CC. EventVoiceList 0x8023AAB0 not analysed.

## In-engine story events (RE 2026-12-01)
- Engine lives in each stage REL (EventManager/EventScript, "event%04d_scean%02d.one", "event%04d%s.scr"). REL prolog
  stageInit fills DOL hook table 0x803E7F88: [0] InitEventManager (mgr *0x8042C6E4, script *0x8042C6E0) [1] End
  [2] _loadEvent(n) (0 if no scean files) [3] _eventStart [4] _eventRewind. DOL "event%04d.scr" = CGI subtitles only.
- Created by fn_8001CE7C (ACTION mode 1) only if story flag *(s8*)(ms+0x27); Action+0x258 = manager.
- Trigger: ACTION::Exec 0x8001AB48 (block 0x8001ACB0), 3rd play frame (+0x25C started, +0x260 phase == 2): ExecTable
  0x802895B8 {s32 team, event, stage, enabled} (16 B, ends event -1), match stage == Action+0x2C, team == Action+0x23C.
  enabled 1 = intro at start; 0 = boss stages, played by the boss after defeat (story only). No "seen" flag.
- While playing: ms+0x40 = event number (-1 none), Action+0x20 = 0. End: SetModeSwitch(0x32, -1), players restored.
- 42 in-engine events (team: event/stage): 0: 3/4 5/6 7/8 13/12 15/14, post 2/16 6/18 8/19 14/21 16/22; 1: 101/2 103/4
  105/6 107/8 113/12 115/14, post 102/16 106/18 108/19 114/21 116/22; 2: 203/4 ... post 202/16 ... (as team 0 +200);
  3: 301/2 303/4 305/6 307/36 313/12 315/14, post 302/16 306/18 308/19 314/21 316/22. CGI (sfd) events: 0 4 9 12 17
  (+100/200/300 per team), 400-404.

## Objects / heap / player teardown (RE 2026-12-03)
- TObject (decomp src/game/Task.cpp): +4 u16 flags (1 kill: parent's ExecChild deletes it, 2 re-exec, 4 skip exec,
  8 pause, 0x10 skip disp, 0x20 destructing), +8 prev (head: = tail), +0xC next (tail: 0), +0x10 parent, +0x14 first
  child, +0x18 vtable. ~TObject: DeleteChild, unlink only if parent != 0, --count 0x8042C124. Heap THeapCtrl *0x8042C148.
- Game heap alloc/free pair: fn_80012994(size) / fn_800126C8(p) (heap at r13-0x6CB4). fn_8020C2D8 = RwFree (engine +0x138).
- Player slot tables (fn_8003EE58 register, fn_8003EDA8 release, idx = byte +0x760): 0x802AD070 object, 0x802AD090
  +0x6F0 action, 0x802AD0B0 +0x720 motion, 0x802AD0D0 +0x760 record. All embedded in the player, nothing allocated.
- Playable character dtor fn_80081B88 (vt 0x8024D420; r3 obj, r4 delete flag). ONLY if obj+0x6F0 == 0x802AD090[slot]:
  fn_8003EDA8(slot) (anim states 0x10, still animates), team +0x268/26C/270 = 0 (win/super/boss TMB cameras), kind 0:
  A68..A80 = 0, EffBall orig clumps 3/4 = 0, destroys +0xA90 (Super sparkle); fn_8003F678 (model set +0x5D8: entries
  {kind[3], ptr} until '\n': UVB fn_8011B7CC, TMB RwFree, else fn_80150958 clump destroy; delete[] table),
  +0x8E0 = 0, fn_8003F308, fn_801A46D0(+0x5D4 TXD destroy). Always: EffWink +0xAE8, EffBall +0xA2C, EffShadow +0x9EC,
  base dtor_8003FFB8 (dtor_800F1618 on anim players +0x91C/+0x8AC, C_COLLI +0x28, TObject), free.
- fn_8003F308(player): anim table 0x802AD280 (0x307 x 0x10 {id, user mask, anim, ARAM handle}) - clears bit
  1<<(+0x761) from every entry; users 0 -> fn_800D075C(handle), fn_800126C8(anim+0x10 keyframes), fn_8020C2D8(anim).
  Two entries sharing one anim would free it twice.
- Anim player (embedded, +0x8AC / +0x91C), dtor_800F1618: +0x38 hierarchy (cleared only), +0x3C/+0x40 blend
  hierarchies RpHAnimHierarchyDestroy sub_8013EEE0, +0x30 defs (0x18 B: s16 anim id, s16 mode, s16 next, f32 start/end/
  speed/blend), 14 cache slots s16 +0x44 (-1 free) + age bytes +0x60; frees table[id].anim+0x10 when resident.
- Anim player update sub_800F2224: state s16 +0 (0 = init): takes hierarchy +0x38 and CREATES blend hierarchies +0x3C/+0x40 with sub_8013F12C (RpHAnimHierarchyCreate*) unconditionally (old ones leak: ~7 KB each = struct 0x10+nodes*16, matrices nodes*64+64, interpolator). Re-init to state 0 needs them destroyed first (+0x14 = 0, sub_8013EEE0).
- Game heap free list walk: head *0x8042C0AC, block +4 next free, +8/+0xC address neighbours, +0x10 size, data at +0x20; allocations carved from a free block's END.

## Player render (RE 2026-12-03)
- RW atomic: +0x18 geometry (numMaterials geom+0x24), +0x2C world bounding sphere, +0x48 renderCallBack, +0x60
  render frame, +0x64 world sector list. Clump +8 = atomic linklist (atomic = link - 0x40).
- fn_8003C7F0 = render callback of every player atomic (r3 = atomic).
- Super form clump (pl+0x8E0, the game's own Super model of the last story): 6 atomics, all sharing world
  sphere r=15 / sectors. 3rd in list = body, 4th = eyes: own geometry, 4 untextured materials (white, iris, pupil, shine), just in front of
  the head surface. Super has no eyelid (pl+0xA6C = 0, no mabuta drawn).
- Eye draws use zmode 0x17 (LEQUAL, z update). Win anim 772 (defs 0x54/0x55): node 31 head, 32..43 spikes (3-15
  deg per key, no bad keys); at frame 300 of the first pass the head skin crosses in front of the eyes -> irises
  become red crescents. Pure geometry: same at 60 fps, no interp, no geom cache.
- Depth bias (runtime, no caller at present): XF 0x104E (reserved, inside gxcore's snapshotted XF window 0x1018..) = depth bias float bits
  (sh::GxDepthBias); gxcore adds it to projection[2][2] (perspective): z += b*z_eye with w = -z_eye -> constant NDC
  offset, negative = closer. Brow covers the eyes' top all through the pose (170-305): -0.001 drew them
  over it (user). -0.0001/-0.0002 change only frame 300; -0.0003 leaks a few px; -0.00015 worked.
  XF 0x104F = player tag (GxTagPlayer).
- Player anim cache vs shared headers: the cache (14 def slots, sub_800F1970 upload / sub_800F1084 collect)
  frees keyframes per animation HEADER (+0x10). Two table ids on one header: evicting one def frees the
  other's playing keyframes -> fn_8020C72C (RtAnimInterpolatorSetCurrentAnim: interp+0 = anim, copies
  interpInfo, keyFrameApply callback per node from anim+0x10) reads 0 -> crash (lr fn_8020C72C+0xA8,
  caller fn_800F2224+0xBEC = chained def path, +0x10 next def != -1 -> +0xE). Never share headers.
- Sonic rail grinding: defs 0x46 (id 35), 0x47 (id 39), 0x48 (id 40); 0x4F seen on rail too. Sonic's 39
  resident in MEM1 at Rail Canyon start had prevs that are not plain absolute pointers: read it from ARAM.
- Crash log (runtime main.cpp LogGuestStack): PPC back chain from r1, saved LR at caller frame +4.

## Menus (advertiseD, RE 2026-12-12)
- Menus are Rt2dMaestro movies (.ANM in .one + .TXD); the REL only moves the playhead between frame labels.
  Full guide, formats, addresses and native recipes (new card/button/hexagon, ADV_WINDOW dialogs, own
  screens): docs/re/menus/README.md. Read-only parsers: tools/re_menus/ (maestro.py).

## Runtime-side map (SonicHeroesNative)
- Guest calls from hooks: `Call(ctx, fn, r3, r4, r5)` (saves ctx).
- `R` lines at end of funcs.txt = one-line purpose of each runtime source.
