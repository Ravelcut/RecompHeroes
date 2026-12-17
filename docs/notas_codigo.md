# Notas de código

Detalle de diseño e ingeniería inversa sacado de los comentarios del código (`runtime/src`). En el código queda un resumen y la referencia `notas_codigo.md#ancla`.

## button_icons

`runtime/src/button_icons.cpp`

```
Controller button icons: the game's GameCube button art (identified by texture content hash)
can be swapped for Xbox- or PlayStation-style prompts. Icons are drawn procedurally here (plain
circles, letters and geometric symbols) at 4x the texture size, so they stay sharp.

The pad mapping is positional (aurora pad.cpp): south = A, west = B, east = X, north = Y. A prompt
for a GameCube button therefore shows the face button the player actually presses.

Windows draws with GDI+ (Segoe UI letters); Linux with a small anti-aliased rasterizer here
(signed distances per pixel) and Liberation Sans Bold from SonicHeroes.pak through ImGui's
stb_truetype (compiled static in this file, as hd_font.cpp does).
```

## coop

`runtime/src/coop.cpp`

```
2P mode: who is who. On the game's 2P menu (advertiseD ADV_2P, its mode list) a panel at the
bottom shows player 1 (the red 1J arrow of the 2P team select) and player 2 (the blue one) with the
controller / keyboard each one plays with, and the east face button (PS circle, Xbox B, GameCube X;
keyboard: the key of GameCube X) opens the Co-op settings menu, where each player claims a device
with START (a controller) or the keyboard's START key (Enter). Both are drawn by aurora
(pc_menu.cpp); this side follows the game (ADV_2P Exec), publishes the devices every frame and
applies a new assignment on the game thread, before PADRead.

ADV_2P (decomp adv_2p.cpp): +0x28 mode (5 the mode list, 6 the players' screen, 8 a submenu),
+0x2C state. Its Exec, fn_1_10054 (recompiled at 0x90010140), is only called through the vtable:
replaced at run time (SetRelOverride), no recompiler [wrap].

Devices: "controller 1 / 2" are the connected controllers by connection order (SDL instance ids
grow with every connection).

Who drives ports 0 and 1 (ApplyPlayerDevices, every frame before PADRead): outside 2P the last
device something was pressed on (a controller: any button but Guide, a stick or trigger past
halfway; the keyboard: a bound key) is player 1, and player 2 is the next one: the controller
pressed last after it, else the keyboard (never pressed: the first controller connected). With a
controller and the keyboard the game therefore sees two pads and 2P starts without "connect the
second controller"; with the keyboard alone it still asks. Controllers move with aurora's
PADSetPortForId (session only, no file write); the keyboard's bindings move between ports 0 and 1
(Controles rebinds them on the first of those that has them). Others get no port.
A on 2P on the main menu (mode 5 handler wrap_fn_1_47D8: cell 1, +0x2C 1, +0x60 10; the game's
"2 pads?" check, obj+0x3B4 from fn_1_3AC0, ran this frame on the pads already there) locks the pair
(CoopLock), as does ADV_2P's Exec; the main menu's cursor running again unlocks it. The Co-op menu
sets a new locked pair. A locked controller that is unplugged hands its player to one nobody has.
The old ini keyboard_player is gone (SettingsSave drops its line).
```

## hd_font

`runtime/src/hd_font.cpp`

```
HD font: the game's text atlases redrawn at 4x with Nunito (SIL OFL, fonts/Nunito.ttf in
SonicHeroes.pak).

Menus, dialogs and hints draw their letters into a 512x512 C8 atlas: one letter per 24x24 cell,
left-aligned, white. Which letter each cell holds is not known here, so each cell is recognised
against reference letters drawn with Arial (a close match to the game's font, from Windows; on
Linux the metric-compatible Liberation Sans, SIL OFL, in SonicHeroes.pak): the shapes that could
be confused (l / I / |) look alike in Nunito too. The recognised letter is then
drawn with Nunito into the cell of the 4x atlas, centred where the game's letter was, on the same
baseline and cap height. Cells that are not recognised keep the smoothed original.
```

## hd_text

`runtime/src/hd_text.cpp`

```
HD dialog letters for atlases the texture pack lacks.

The game draws each dialog's letters into a 512x512 C8 glyph atlas (one letter per 24x24 cell,
left-aligned). The HD pack has 4x versions of the atlases of the English game; in another
language the atlas holds other letters in another order, so the pack misses it. Here each cell
of such an atlas is matched against the pack's HD letters (custom/hd_font_glyphs.png, built from
the player's own pack by tools/make_hd_font.py) and its HD version pasted into the smoothed 4x
atlas. Accented letters reuse the HD base letter under a sharp redraw of the game's accent, and
are saved to custom/hd_font_accents.png as they appear (loaded back next time).
```

## installer

`runtime/src/installer.cpp`

```
First-run launcher: an animated menu where the player picks the game language and their own
Sonic Heroes disc image, which is checked, exported to game/ and verified (SHA-1 of main.dol and
every REL the recompiled code was built from). Once game/ exists the executable boots the game
directly and this window never shows again.

Artwork: "launcher" folder next to the executable (background.png, title.png, character1.png,
character2.png, character3.png; .jpg also works). A file there wins; else the default art in
Launcher.pak (shipped next to the exe); else a placeholder is written there, ready to edit.
While background.png is still the untouched default the animated background is drawn instead.
"SonicHeroes.exe --launcher" opens this window even when the game is installed (to preview art).
```

## menu_title_font

`runtime/src/menu_title_font.cpp`

```
Words in the game's title font (white fill, blue outline) for the PC options menu: its title and
the section tabs.

The game has no font for these: every title is a pre-rendered word texture in
advertise/<lang>/adv_*.one of the disc (the Options, 2P, Audio Room, Challenge and main menu
titles, in E, F, G, I and S). At run time the letters are cut from those words on the player's
own disc (nothing of the disc is shipped), remapped onto one palette and set side by side with
the game's spacing. Letters the disc lacks are built from others: y (u with g's descender), '/'
(a slanted bar with the same outline) and accented letters (a letter plus the mark of another).

Prototype with the same algorithm (pixel for pixel): the A1 phase scripts (tfont.py, tword.py).
```

## menu_words

`runtime/src/menu_words.cpp`

```
HD menu words. The disc's menu labels are pre-rendered word textures (main menu buttons, option
titles and buttons, stage names, pause words): low-resolution Kimberley letters, each stretched on
its own. With HD fonts on and the game in a language that has words (es, en) they are replaced by
4x versions; so are the mission cards and the HUD digits.

HDMenus_<lang>.pak holds only what we drew: one text layer per texture (menu_words/<lang>/<id>.png,
the letters with their fill, outline and shadow, transparent elsewhere) and
menu_words/<lang>/words.txt, which names the disc texture each layer belongs to (a layer named
"es/<id>.png" is the Spanish one: the texture is the same on both discs). Words written over disc art (button bars,
stage name bars) also give the box the letters sit in: here the player's own texture has that box
rebuilt from the mean colour of each row outside the letters, is upscaled 4x, and gets the layer
on top (one box per word: a plate has "TEAM" on its tab and the team name in its frame; a word
over a glow that must stay has no box, the layer only goes over the upscaled texture). Nothing of
the disc is in the pak.

The textures are recognised the way the texture hook sees them: XXH3 of their GameCube texels,
computed at start from the player's disc archives (game\files). Textures with the same texels
and other palettes (dim / lit buttons) are told apart by their decoded colours.

Everything is built ahead, on a worker thread, as soon as "Fuente HD" is on (at start or when it
is turned on): each final 4x texture is kept as a zstd frame of its RGBA (Build). The texture hook
(render thread) then only looks the texture up and unpacks it: no pak read, PNG decode or upscale
while drawing (those took 2-10 ms per texture, 35 ms when the main menu appeared, 46 ms for the
HUD digits). A texture asked before its turn is built there and then, as before.
```

## options_hex

`runtime/src/options_hex.cpp`

```
PC options as a native entry of the game's Options screen.

The Options screen (REL module 1) lays out 5 hexagons (Audio, Rumble / Game Data, Language,
Movie) and moves its cursor with a 2+3 grid helper. fn_1_BF80 is its per-frame selection logic;
it is replaced here (config/recomp.ini [hle]) by the same logic on a 3+3 grid whose third upper
cell is the PC hexagon: the game's cursor stays on Rumble underneath while it is selected, and A
opens the PC options menu. gxcore lays the hexagons out 3+3 and draws the PC one with the game's
own hexagon art plus our icon (and our title while selected).

Options object (r3): +0x2C state, +0x44/+0x48/+0x60..+0x6C submenu request, +0x94 option id,
+0x2CC cursor grid (ids[], +0x80 count, +0x84 cell, +0x88 wrap).
```

## pad_led

`runtime/src/pad_led.cpp`

```
Controller light bar in the team's colours (setting pad_led, on by default; PS4 / PS5 and any
controller SDL can set a LED colour on).
  In a stage: the leader of the player's team. Team object i = *(u32*)(0x80303DC8 + 4 i)
    (lbl_80303DC8, decomp action.cpp / eff_muteki.cpp): +0x3B s8 leader slot, +0x110 s8[3] slot
    kinds (0 speed, 1 fly, 2 power). Checked against the HUD while changing formation.
  In story select: the team under the cursor. The ADV_STORY task (advertiseD adv_story.cpp) runs
    its per-frame OnExec fn_1_810C (wrapped in hle.cpp); ADV_STORY +0x10C is the current page.
  Anywhere else: the controller's usual player-1 blue.
The colour reaches the controller through aurora's PADSetColor (applied on the next PADRead).
```

## pause_options

`runtime/src/pause_options.cpp`

```
In-stage pause menu with an Options line: Continue / Restart / Options / Quit.

The game's 1-player pause menu has three lines; fn_80019BFC (ACTION::EnterPauseMode, called
every frame of pause mode 6 before the START confirm test) moves its cursor (+0x24C, 0..2) with
up / down, skipping Restart when restarting is not allowed. It is wrapped here
(config/recomp.ini [wrap]) by the same logic over four lines; the game's cursor is kept on its
third line (Quit) for both Options and Quit, and START on Options is taken from the pad state
before the game sees it: it opens the PC options menu (the game stays paused underneath, its pad
blocked while the menu is up) and closing that menu comes back to the pause menu.

Drawing (gxcore kPause* roles): the box art is drawn one line taller, "Options" in the Quit
line and Quit (plus the selection bar while it is selected) one line lower. The "Options" word
and the taller box are built at startup from the pause menu's own textures on the player's disc
(game_disp<lang>.one): the letters are cut from the game's pre-rendered words (Continue,
Restart, Quit in the five languages) and set side by side, so the word uses the game's font and
shading. Nothing of the disc is shipped. The 2-player pause menu (split screen, game_disp2) uses
the same art and the same cursor function: it gets the Options line too.
```

## platform paths

`runtime/src/platform.h`

```
Files and environment. Paths are std::filesystem; strings are UTF-8.
ExeDir: where the game keeps its files (game/, saves/, mods/, custom/, the ini, logs): next to the
executable, or next to the .AppImage file when run from an AppImage (its own folder is read-only).
Started by RecompLauncher: the game's folder ({install}, the parent of RECOMPLAUNCHER_DATA =
{install}/recompdata), laid out as a manual install; updates unpack over it and keep what the game
wrote (an unpacked AppImage's program is in {install}/usr/bin, replaced by every update).
ResourceDir: our read-only files shipped with the executable (SonicHeroes.pak, Launcher.pak,
initial_pipeline_cache.db): the executable's folder (inside the AppImage when run from one).
```

## save_import

`runtime/src/save_import.cpp`

```
Import Sonic Heroes saves (G9SE/8P) from Dolphin into our slot A memory card image, before the
card is loaded (DevicesInit). Players coming from Dolphin keep their progress.

Sources:
 1. Folder `import/` next to the exe (tests: SH_IMPORT_DIR): every *.gci (Dolphin GCI folder files /
    exported saves: 0x40-byte DEntry + blocks) and every raw card image *.raw (any size 512 KB..16 MB,
    e.g. Dolphin's MemoryCardA.USA.raw). A source is renamed to <name>.importado once used (
    .importado-parcial when some of its saves did not fit); if it can't be renamed it is listed in
    import/importados.txt (name, size, time) and skipped from then on: never imported twice.
    Same-named files already on our card are replaced; between sources, the newest save wins.
 2. Automatic, once (marker saves/dolphin_importado.txt), only when our card has no G9SE/8P file yet
    (and only for the default card, not SH_CARD;
    tests: SH_DOLPHIN_DIR=<Dolphin GC folder> searches only there, also with SH_CARD): Dolphin's own
    folders (USA\Card A|B\*.gci, MemoryCardA|B.USA.raw); the source with the newest save wins. Dolphin's
    files are only read.
The card is backed up to <card>.bak-<yyyymmdd-hhmmss> before it changes. A card that exists but can't
be read, or holds data that is not a valid card, is never touched. A missing / blank card
becomes a freshly formatted 59-block card (serial built the way CARDFormat does with the zero flash ID
our SRAM reports, so the game's VerifyID accepts it).
```

## stick_options

`runtime/src/stick_options.cpp`

```
Controles: stick dead zones (deadzone_left / deadzone_right) and camera inversion (invert_camera_x / _y).
  Dead zone -1 (original, the default): aurora's own, 8000 of 32767 (24.4 %) on each axis, no rescale
    (an axis jumps from 0 to 31): exactly as before. 0..50 %: aurora applies a radial dead zone to each
    controller's analog stick (PADSetStickDeadZones), the rest of the travel rescaled to the full range,
    before the keyboard's digital axes are combined with it (they are never dead-zoned).
  The game has its own: ChkController (80014F60) runs PADClamp (801DDC88, ClampRegion 0x8023D450:
    sticks min 15, max 72 / 59) on every read, then Peripheral's ClampAnalogPad (|v| < 6 -> 0, clamp
    64). Each moved axis gets PADClamp's 15 back on top, so the game sees the rescaled value from just
    past our edge (only its own 6 is left) and the two dead zones do not stack.
  Inversion: the C stick of every port (the pad, the keyboard's camera keys and the tests'
    SH_AUTOSTICK alike), before the game reads it: the game's first-person look follows too. L / R
    (camera turn) are buttons: unchanged (the Controles remap can swap them).
```

## updater

`runtime/src/updater.cpp`

```
Update check at startup: asks GitHub for the latest release
(3 s at most, silent when offline). Newer than SH_VERSION: a modal Yes / No / Don't ask again.
Yes: the package for this platform is downloaded next to the exe, checked against the release's
SHA-256, and a small script applies it once this process has closed (extracts over the folder,
only the program files: game/, saves/, mods/, custom/ and the ini are not in the package), then
starts the new version. Don't ask again: update_check = false in SonicHeroes.ini.
The modal is a placeholder (SDL message box) until the designed window exists.
```

## hle object tags

`runtime/src/hle.cpp`

```
Which object each draw is, for the frame interpolation (aurora_interp identity). Every
RenderWare atomic draw goes through the default atomic render callback fn_8014F1B0 (r3 = atomic;
the custom ones read, 8005CD40/8005CE78/8005D574/8005D66C, end calling the callback they saved
through a pointer; interp.log "tags:" shows what is covered): around it, XF 0x104C = atomic, 0x104D = instance, then 0.
Instance: objects drawing copies of one shared model move its frame with RwFrameTranslate
(fn_8019EB94, r4 = the vector) right before rendering it: ringDisp passes &ring->pos (each
RingSubstance, 1-20 rings a group), DispLaserBeam the segment's vector (gadget+0x134+0x14*k).
That vector is the copy's identity when the frame translated is the atomic's frame or one of
its parents (+4 chains) and the vector is not on the stack (a local is the same for every
copy). Written to the FIFO only when the tags change and the FIFO is linked (GxTagObject,
devices.cpp, same channel as GxTagPlayer/GxDepthBias). 0x1048-0x104F are reserved in real GX;
gxcore copies the XF window 0x1018-0x1057 per draw.
```

## hle widescreen frustum

`runtime/src/hle.cpp`

```
RenderWare camera frustum (fn_8019C9DC builds it, then calls fn_80199E98 for the bounding
box of its 8 corners). In widescreen the renderer widens the horizontal field of view by
1 / g_perspective_x_scale, so objects culled against the 4:3 frustum vanish at the sides:
widen the left/right planes (camera+0x94, 6 x {normal, dist, closest-corner bytes}) and
the corners (camera+0x124) by the same factor before the box is computed.
```

## hle PE finish and frame trace

`runtime/src/hle.cpp`

```
The GP finishes instantly: raise PE "finish" (delivered once GXDrawDone re-enables interrupts).
Threaded GX: like the real GP, PE "finish"/token fire once the render thread has consumed
every command written so far (the game then reuses that memory). The game thread is not
blocked meanwhile: other guest threads (audio, streaming) keep running, as on hardware.
SH_FRAME_TRACE=<from_s>: frametrace.log, 10 s of frame events (ms after the frame's VI retrace):
where the game spends the time between the retrace and its GXCopyDisp (present).
```

## hle 2P at 60 FPS

`runtime/src/hle.cpp`

```
2P at 60 FPS (two_player_60, Otros; off = the console game). Split screen: the game manager
(fn_8001AB48) runs one world tick per viewport each frame (+0x264 = 2: 2 ChkController/PADRead)
and asks for each frame to stay 2 retraces (fn_801AD5E0(2)): 60 ticks/s shown at 30 FPS. On:
one retrace per frame and the tick loop stops after its first tick: 60 ticks/s at 60 FPS, the
same game speed. fn_800215A8 is called right after the loop's remaining count (+0x268) drops.
```

## PAL60 speed (PAL EUR at 60 Hz)

`runtime/src/hle.cpp` (`Pal60ModeFrame`, `hook_fn_800215A8`)

```
PAL EUR's main.dol uses the same fn_8001AB48 and tick table as NTSC-U; its default MODESWITCH
byte +0x11 is 2 (NTSC-U 1). fn_8001AB48 reads +0x11 once per frame: region 2 selects the PAL
schedule (1P ticks 1,1,1,1,2 per frame -> 6 ticks per 5 frames = 72 ticks/s = 120 % at 60 Hz;
2P row 2,3,2,3,2) and asks one retrace per frame when +0x1E is 0. Region != 2 is the original
NTSC-U path (1 tick/frame). +0x11 is only read by fn_8001AB48, so the menus keep their normal
60 Hz pace, as in the PAL EUR disc.
Otros option pal60_speed writes MODESWITCH +0x11 = 2 (on) / 1 (off) once per game frame and
from the SetModeSwitch wrap; the VI retrace itself stays at 60 Hz. The 2P 60 FPS tick
accumulator targets 72 ticks/s while the option is on, so split screen keeps the 120 % instead
of cancelling it back to 60 ticks/s.
```

## hle draw-sync wait

`runtime/src/hle.cpp`

```
RenderWare draw-sync check (fn_801B2894(token) -> 1 once GXReadDrawSync has passed the token): its
callers spin on it before reusing memory the GPU may still read. Not passed yet: wait for the
render thread (IdleForGpu) before the caller asks again.
Two callers only look once and go on: the skin / morph instancer (fn_802267A4, return 0x802268B4)
builds a fresh vertex buffer when the GPU still reads the old one, and the retrace handler
(0x801ABB00) frees a frame-buffer slot on a later retrace. Sleeping there cost up to 0.25 ms per
animated model per viewport: in 2P with both teams in view the game frame went past 16.7 ms (#146).
```

## hle team select first frames

`runtime/src/hle.cpp`

```
Team select characters (advertiseD adv_player): Disp (fn_1_5CBC) only draws the extra clumps
(eyelids and eyelashes at +0xEC, wings at +0xC4/+0xD8) once the frame counter at +0x194 (0 at
creation, +1 per Exec) passes 2, because the first updates still pose them wrong (Rouge's wings
open, away from her back), so a newly picked team shows Rouge without them for 2 frames. That is
the original game: kept by default. Nitpick option (nitpick_team_select): a new character's first
Exec (fn_1_5E8C) runs three times, so its first drawn frame is already the settled one.
```

## hle load pacing

`runtime/src/hle.cpp`

```
Loading without a picture: menu loads advance one step per game frame, and the game's
per-frame tick (fn_8001D718: perf, VIWaitForRetrace, pads) waits a VI retrace even when the
frame drew nothing, so on PC, with instant disc reads, title -> menus, file select and team
select froze 4-6 frames (~66-85 ms). A tick that follows an undrawn frame makes the next
retrace fire at once; drawn frames keep the real 60 Hz. (Also speeding CRI's file server,
adxm_fs_proc, measured worse.) SH_REAL_LOAD_PACING=1 keeps the console pacing.
```

## hle CRI file server pacing

`runtime/src/hle.cpp`

```
CRI's file server (adxm_fs_proc: `while (act) { VIWaitForRetrace(); SVM_ExecSvrFs(); }`) streams the
boot's SH_VOICE_E.afs table one 2 KB sector per vsync (19 sectors, ~320 ms on the static logo screen)
while main polls GetDvdreadingStatus. The DVD read and its interrupt complete at once here, yet extra
SVM_ExecSvrFs / SVM_ExecSvrMwIdle passes in the same vsync (tried at VIWaitForRetrace / OSSuspendThread
entry with interrupts on, and inside OSSleepThread) issue no further read: the ADXSTM/ADXF chain only
moves on at the next vsync. Left at console pacing (2026-11-29, see PENDIENTES 35c).
```

## hd_font Liberation as Arial

`runtime/src/hd_font.cpp`

```
Liberation Sans as Arial vertically (font units, both 2048 per em): Arial's capitals and digits
are 1466 tall, Liberation's 1409; Arial's ascenders (b d l ...) end at that same 1466, Liberation's
at 1484. Without this I and l, which Arial draws the same height (the game's l / I cells look
alike too), differ by a pixel and the game's I came out as l ("lnicio"); Liberation's t, shorter
against the cap height than Arial's 1409, came out as f or not at all.
```

## hd_font atlas classification

`runtime/src/hd_font.cpp`

```
gxcore asks twice per new atlas (test with hd4x null, then draw): the cell classification of
the test is kept and reused by the draw when the texels are the same (it was half the cost).
The game fills the cells in reading order (21 per row) with the distinct letters of its text
and leaves the rest of the buffer as it was: after a stage that is stale memory, coloured noise
in hundreds of cells, never sampled ("Continue without saving" on leaving a stage, #90). A
leading run of letters (empty cells allowed) is enough then; the noise after it is copied
as it is, at 4x, without the smoothing.
```

## hd_font leading letters

`runtime/src/hd_font.cpp`

```
Otherwise the atlas must start with a run of letters at the first cell, where the game puts
the first one. Letters after a cell that is not one are still a real text atlas with odd
cells ("Save successful" in Options, file select): it used to stay original whole. Cells up
to the last letter found are smoothed, the rest (stale memory the game does not sample)
copied 4x.
```

## options_hex game language

`runtime/src/options_hex.cpp`

```
Game language: byte +0x13 of the DOL settings block at *(r13 - 0x6BE0), in the game's order
0 jp, 1 en, 2 fr, 3 es, 4 de, 5 it, 6 ko (OnLangChange reads it; the Text*.utx table follows it).
The game boots in English and a loaded save puts its own language there, so the launcher / ini
language is written over it every frame. A change made in the game's own Options (the options
screen ran in the last 30 s) is taken over instead and saved to the ini.
What the game's Options do on choosing a text language (sub_9000BAD4 → sub_9000A948): SetModeSwitch
(ms, 0x13, lang) (byte + fn_8011273C: the language's texture dictionary kept in the DOL, table
0x80288B28), host 0x80303EC8 +0x58 |= 0x10 (sub_800A9224: at the next screen switch the host frees
and reloads texts, hints and font: sub_800CE010.. / sub_800CD138, OnLangChange, sub_80110C38, font)
and the Options screen leaves to itself (+0x44 = 7, mode 2): its adv_option.one is read again in
the new language. Every menu screen reads its advertise/<lang>/*.one at Load, so the main menu
changes when it is entered again.
A PC menu change: SetModeSwitch while a menu screen runs (also whenever the language SetModeSwitch
last saw, g_lang_txd, is not ours). Texts and hints are reloaded by hand on a screen waiting for the
player (sub_800CE010 / OnLangChange, sub_80110C18 / sub_80110C38 between hints, host+0x5C told):
host flag 0x10 is not used, since its path also stops the music (sub_800CC280) and the next Load
starts it from the top. 15 frames after the last change, with the PC menu still up (its blurred
backdrop hides the game; the pad is neutral under it), the screen on show leaves to itself and is
created again; once settled and its HD words loaded the PC menu takes its backdrop again
(aurora_pcmenu_retake_backdrop; the old one stays drawn until the new one is ready).
Per screen (only from the modes that wait for the player; the new object gets its place back):
main menu 5/6/8 (host+0x0C set to 5 / 10 before it leaves: its dtor copies it to host+0x10, the
previous screen its ctor reads; item written back in mode 1), Story 6/7 page < 4 (fn_1_7854 +
selector before SetMode(6)), Challenge 5/6 (stage, team and the stage's frame once in 5), Options 6,
CG theatre 6 (item), 2P 5 and 6 with nobody/one ready (category, then A as the game does, then both
teams back). Not reloaded (next screen): title and Audio room (their own code stops and restarts
the music), progressive scan, game files 3/8 (new memory card manager, card checked again), PAL,
CG player, Last Story, 2P stage choice, and any transition, window or decided choice. Only
ADV_MAINMENU's ctor reads host+0x10/+0x0C (RE 2026-12-13).
In a stage (stage_language.cpp): OnLangChange at once; every language's game_disp<team><lang>.one has
the same textures, so the texture hook draws each one of the stage's language as the same-named one
of the new language (map by texel hash, built off-thread) with its HD word on top; g_game_language
(HD words, the pause's Options word, set again under the PC menu) follows once the map is in; the
hints are reloaded between hints. Undone when the stage is left or its HUD loaded again.
PC hexagon title: English cut from the disc's letters (HD from the pak); other languages the PC menu's
own title (Opciones PC, PC-Einstellungen...) drawn with MakeTitle (Windows; Linux keeps English).
```

## main stack sampler

`runtime/src/main.cpp`

```
Walks a suspended thread's stack with the OS unwind tables (no dbghelp, no allocation: StackWalk64
while the thread was suspended inside the heap or dbghelp could deadlock the sampler). Code without
unwind data (driver JIT, shader compilers) is taken for a leaf, which can lead the walk to a bad
stack address: the read faults are caught and the walk stops there (before, they killed the game
when the render thread was sampled in a level).
```

## main precompile and launcher paths

`runtime/src/main.cpp`

```
--precompile (started hidden by the launcher after installing): opens the renderer only, lets
the pipeline thread compile the bundled seed list (initial_pipeline_cache.db) into the GPU
shader cache, prints "done total" progress lines on stdout and exits. The first real launch
then loads the compiled shaders instead of building them while the menus wait.
RecompLauncher: pad mappings and the shader caches go in the game's folder too (cache/shaders),
with everything else the game writes (plat::ExeDir). Otherwise aurora's own places.
```

## devices SI latch

`runtime/src/devices.cpp`

```
Ports whose SI input buffer holds this retrace's latch. The real SI polls twice per field
(SIPOLL Y = 2), so a second PADRead later in the frame finds fresh data (RDST). In 2P the game
(30 FPS) calls PADRead twice ~1 ms apart: on the GC the slow CPU spaced them past the next poll;
here the second one found RDST clear -> PAD_ERR_TRANSFER with zeroed buttons, and every held
button turned into a new press each frame (jump repeating). A status read re-arms RDST for a
latched port whose data the game already took (same data, as a poll in between would give).
```

## devices XF tags

`runtime/src/devices.cpp`

```
Tags the following draws as playable-character ones: XF 0x104F (reserved, unused by GX, inside the
register window the renderer snapshots per draw) = 1 / 0. Only into the live FIFO, never into a
display list being built.
Depth bias for the following draws: XF 0x104E (reserved, inside the snapshotted window) = the
bias's float bits, 0 = none; gxcore adds it to the projection's z row (constant NDC offset).
```

## perf drop profiler

`runtime/src/perf.cpp`

```
---- perf_bajones.log: drop profiler -------------------------------------------------------------
Off unless SH_PERF_DROPS=1. A timeline of the
three threads: game (each game frame), render (parse, present, in-between frames) and submit (every
present to the screen, with its GPU time). Each present to the screen much longer than the usual ones
(a drop) is written with the probable cause and the events of the 50 ms before it; each second under
the target rate gets a summary line.
```

## mods gecko codes

`runtime/src/mods.cpp`

```
---- Gecko codes ----
Dolphin game ini files inside a mod (any *.ini with a [Gecko] section, e.g. GameSettings\G9SE8P.ini).
Codes listed under [Gecko_Enabled] run; with no such section every code of the file runs.
They are applied once per retrace on the game thread, like Dolphin. Memory writes and
conditions work; code patches (writes into the executable's code, C2 assembly inserts) cannot:
the game's code is recompiled to native code and never read back from memory.
```

## gxcore_draw texture cache key

`lib/GXRuntime/graphics/aurora/lib/gfx/gxcore_draw.cpp`

```
Guest-identity texture cache (S13 A3). Keyed by the texture's guest identity
AND the TLUT identity it indexes: the same CI image bytes re-palettized to a
different TLUT decode to different pixels, so the palette address/format/
entries are part of the key. 63/Mfin adds `content_hash` (xxh3 of the actual
source texels + TLUT): the live game reuses one guest texture-buffer address
for different images across screens (stadium select overwrites the captain
art) and streams movie frames through a single buffer, so identity alone would
bind the stale decode. Hashing the content makes a content change under an
unchanged identity a distinct entry (Dolphin/Aurora texel-hash model). Static
replay fixtures never rewrite an address, so the no-reconvert property holds.
```

## gxcore_draw texture eviction and recycling

`lib/GXRuntime/graphics/aurora/lib/gfx/gxcore_draw.cpp`

```
address -> the keys cached at that guest address (newest last). When new content arrives at an
address (movie streaming, screen transitions), the oldest entry for that address is evicted so
the content-hashed cache stays bounded to a few live entries per buffer instead of accumulating
every historical frame. A few, not one: animated textures cycle a handful of contents through
one buffer, and a single slot made them decode again every frame (stage water, 2x per frame).
Small textures (16 KB or less: animated water/shadow frames) keep a longer history.
Retired decoded textures, reused for new content of the same size. Some textures get new texels
(or a new palette) every frame (Ocean Palace: a 64x64 I8 water map and an 8x8 C8 HUD element):
each new content used to create a texture, a view and a bind group, Dawn calls that take the
device lock, which the render worker holds while it submits and presents (2+ ms of waiting per
game frame with interpolation on). A reused texture keeps its view, so its bind group is found in
the cache. Reuse only once no draw of the current or the previous game frame binds it (interp
in-between presents replay the current game frame's draws); the new texels are uploaded in this
frame's packet, ordered after every earlier frame's draws. SH_TEX_RECYCLE=0 turns it off.
```

## gxcore_draw encoder dedup

`lib/GXRuntime/graphics/aurora/lib/gfx/gxcore_draw.cpp`

```
Encoder state of the current render pass (render worker thread), so that render() skips the
calls that would set what is already set: Dawn validates and records every call, and a frame
re-encodes ~400-2000 draws per present (each in-between present of interpolation too). The
geometry buffers are bound once per pass and the draw's place in them is given as first index /
base vertex (same vertices fetched; the shaders do not read vertex_index). reset_render_state()
at each pass start and after any draw of another renderer (they set their own state).
SH_ENCODE_DEDUP=0: one call per binding as before (comparison).
```

## gxcore_draw EFB copy

`lib/GXRuntime/graphics/aurora/lib/gfx/gxcore_draw.cpp`

```
Resolve the current EFB region into a texture the guest-identity path can bind
later, keyed by the copy's destination address (63/S16). Mirrors aurora
lib/dolphin/gx/GXFrameBuffer.cpp copy_tex on the same substrate: map the EFB
source rect through the logical->render scaling, allocate (or reuse) a resolve
target, then gfx::resolve_pass — which converts per format (tex_copy_conv,
incl. depth targets) and optionally clears the EFB to the game's copy-clear
color/Z afterwards. The bound draw's geometry is already in the pass (the
sink flushed the pending draw before firing this).
```

## gxcore_draw copy clear

`lib/GXRuntime/graphics/aurora/lib/gfx/gxcore_draw.cpp`

```
Mirror the copy-clear color/Z (BP 0x4F-0x51 at this copy) into the gx
state GXSetCopyClear would have written: begin_frame's pass-0 EFB clear
reads g_gxState.clearColor/clearDepth, and in gxcore mode the live gx
layer that normally maintains them is bypassed. Without this every frame
cleared to the default alpha=1 and e.g. the Strikers shadow-grab alpha
background inverted (glxSwap display-copy clears to {0,0,0,0}).
```

## gxcore_draw geometry cache

`lib/GXRuntime/graphics/aurora/lib/gfx/gxcore_draw.cpp`

```
Persistent geometry cache. ~90% of a frame's draws carry the same final vertex/index bytes as a
draw of the previous frame (static level geometry: only the matrices, separate uniforms, move).
Such a draw is uploaded once and then drawn from g_geomVertexBuffer/g_geomIndexBuffer: the
per-frame staging traffic drops to the bytes that really changed. Keyed by the exact bytes, so a
hit draws precisely what an upload would have. Entries go in only on their second consecutive
frame (one-off and CPU-skinned geometry stays out). The buffers are two halves used as
generations: entries of the current and the previous generation are valid; when the current
half fills, the next frame starts a new generation over the oldest half (its entries die; live
previous-generation hits are copied forward). Cache copies are encoded at frame end, after the
frame's passes, so a region is never rewritten under a draw of the frame that reads it.
SH_GEOM_CACHE=0 turns it off.
```

## gxcore_draw anisotropic extras

`lib/GXRuntime/graphics/aurora/lib/gfx/gxcore_draw.cpp`

```
Anisotropic filtering extras (smooth filter, anisotropy > 1, 3D draws): a single-level texture gets a
mip chain of its own at its first decode, so distant and grazing surfaces filter instead of shimmering
(half the stage textures of Rail Canyon, Frog Forest, Lost Jungle and the special stages have none),
and the sampler uses mips and AF under any GX min filter. Original (anisotropy 1): the game's own
filtering (its 4x on the stage floors); No (0): no AF at all, not even the game's.
SH_AF_OLD=1 (A/B tests): the filtering before these extras and before the game's own 4x.
```

## gxcore_draw 2D half pixel shift

`lib/GXRuntime/graphics/aurora/lib/gfx/gxcore_draw.cpp`

```
Upscaled rendering samples sub-pixels the console never does: the game's
2D starts half a pixel in (RenderWare style), which at 1x still covers
pixel 0 but leaves the first upscaled row/column empty. Shift by
0.5 - 0.5/scale so the first render pixel center lands on that edge
(zero at native 640x480). Each axis on its own: 16:9 at 1x is 853x480,
wider only (the left render column stayed empty: white line).
```

## aurora_interp

`lib/GXRuntime/backends/aurora/aurora_interp.cpp`

```
Frame interpolation (more than 60 FPS without touching the game's 60 Hz logic).

The game logic stays tied to its 60 Hz retrace. Instead of drawing each game frame once, the
render thread records the frame's draws (gxcore DrawPlans) and EFB copies, pairs every draw with
the same draw of the previous game frame, and presents extra frames in between: each paired
draw's matrices (camera and object: modelview, normal, projection, texture and skinning
matrices, light positions) are blended from the previous frame to the latest. The picture is
one game frame behind (it shows the path from frame N-1 to N while N+1 is being made).

Pairing: a key from the draw's textures, vertex/index counts and a sample of its object-space
vertices (identical between frames for rigid models); draws sharing a key (rings, clones) pair
with the previous draw nearest in view space. Unpaired draws, 2D/HUD draws and the special
passes (subtitles, PC hexagon) are drawn as in the latest frame. Jumps (camera cuts, teleports)
are drawn without blending.
```

## aurora_interp identity

`lib/GXRuntime/backends/aurora/aurora_interp.cpp`

```
The frame's draws used to be paired by guessing: same mesh and textures (draw_key), then
the nearest one. Copies of one mesh drawn by different objects swapped partners whenever
they moved more than what separated them (the team's balls out of a cannon, Klagen lasers)
or one of them was missing a frame (lost rings skip 1 frame in 4 before vanishing, crate
debris 2 in 4): in the in-between images a piece crossed the screen to another copy.
Now the runtime tags each draw with the object it is (hle object tags): the RenderWare
atomic drawn and its instance. Tagged draws pair only with the previous frame's draw of the
same (atomic, instance, ordinal), or stay unpaired (drawn as they are now); untagged ones
(world sectors, immediate-mode effects, 2D) keep the old pairing, which never takes a tagged
draw. The object vote (mfix), the adoption of matrices and the "still" pass leave tagged
draws alone: their partner is known, not guessed.
Same instance with another mesh (a laser segment picks one of 3 clumps every frame): no
vertex blend, its matrices blend from that draw (idm -> mprev). Only when one atomic draws the
instance in both frames: with several (a clump on the translated frame), another atomic is
another piece.
An object drawing one mesh more than once (oid and key repeated in either frame: an atomic drawn
several times without an instance, a shared model placed from a local vector) has copies whose
order is no identity: one culled or blinking shifted the rest onto the wrong copy. Those take
the nearest previous draw of their oid and key (where the camera's motion puts it).
assign_ids runs on the present thread (pair_frames), once per frame; interp.log "tags:"
gives the coverage.
```

## aurora_interp exact candidates

`lib/GXRuntime/backends/aurora/aurora_interp.cpp`

```
The candidates exactly there first (positions only); the vertices are compared only when
there are several (a single one is taken whatever its vertices: same result, without the
scattered vertex reads).
The first one there with the same vertex fingerprint is taken at once: the same sampled
positions (vert_dist 0, what the pick below looks for first), known from the fingerprints
alone. Before, every draw went on through its key's other candidates (some 30 a draw,
about 2000 draws a frame) and then read both draws' vertices to confirm it.
```

## aurora_interp mirrored pieces

`lib/GXRuntime/backends/aurora/aurora_interp.cpp`

```
Nearest previous draw, preferring one turned the same way. A pair of mirrored pieces a
unit apart (a character's two pupils: same mesh and texture) crossed over when the
character moved against the camera's motion: each eye took the other's previous draw,
the mirror made both jumps, and unpaired they moved by the camera alone while the head
blended with its own motion: pupils behind the eye whites for whole shots (event 207,
Amy after the cut from Cream).
```

## aurora_interp object vote

`lib/GXRuntime/backends/aurora/aurora_interp.cpp`

```
Pieces with no source at all join their object's too: the borrowing above needs the normal
matrix equal as well, and unlit pieces keep a stale one (Casino Park, Bingo Highway, Egg
Fleet: thousands of pieces a minute moved by the camera only, apart from their object).
The source is the one most of the object agrees on (votes weighted by vertex count; the
best fit only breaks ties). Taking the best fit alone picked the least motion: for a
running character a mispaired piece standing still, so its head blended from there while
its eyes (other bones) kept their own motion, and the pupils sank behind the eye whites
in the in-between images (white eyes, 0.9.0).
```

## aurora_interp present rate

`lib/GXRuntime/backends/aurora/aurora_interp.cpp`

```
The presents a second really used. Linux: never more than the display's refresh. Interpolation
forces FIFO vsync, so the display takes at most one image per refresh; asking more (240 on a 180 Hz
screen) gave cadence k = 4 at 180 presents/s: each game frame held 4 refreshes (22 ms) and every
4th frame skipped to catch up, the picture running at 3/4 speed with a jump (the "slow motion",
FPS counter stuck at 180). Limited, 240 on 180 Hz runs k = 3; on a 60 Hz screen interpolation is
off. Windows too (2026-12-07): with interpolation's forced vsync its presents stop at the refresh
as well (120 asked on a 59 Hz screen: 60 presents/s, the pace guard then cut to 60 after a few
seconds, "stuck at 60"). SH_INTERP_NOLIMIT=1: off.
Rates above the refresh (2026-12-08): with the user's vsync off and a non-blocking present mode
(mailbox, else immediate) the rate is kept, not limited: presents go out on the steady clock at the
asked rate (180 on a 59 or 144 Hz screen: 180 presents/s) and the display shows the latest at each
refresh, its blend matching the moment it was drawn (at most one present period, 5.6 ms at 180,
away from the refresh). Below the refresh the same (120 on 144 Hz: under FIFO the clock lost ticks).
FIFO + cadence stays for rates at the refresh (+-2; 180 on 180 Hz: mailbox there drifted against the
refreshes, an image dropped or shown twice now and then). With vsync on (or no such mode) the old
limit to the refresh applies.
```

## aurora_interp pace guard

`lib/GXRuntime/backends/aurora/aurora_interp.cpp`

```
Pace guard (#96, Steam Deck report: the cutscenes before a level out of step with their voices
above 60 FPS). Each in-between image draws the whole frame again. A GPU that cannot keep up holds
the render thread and the game thread waits for it: the game ran below its 60 Hz while the sound
kept real time (Linux, software GL, 120 asked: 22-62 presents/s and the game at ~30 frames/s; at 60
the same machine kept the game at full speed). And a display slower than the asked rate (refresh
unknown, e.g. Xvfb or a nested compositor) gives fewer presents than the cadence needs: frames cut,
the picture skipping. Judged once a second from the frames' arrival (stall-free seconds only):
the game under 54 frames/s for 3 seconds in a row turns interpolation off until the rate is asked
again (next level); presents under 90 % of the cadence's need for 2 seconds cap the rate at the
measured one (60 or less: off).
```

## aurora_interp pace guard rules

`lib/GXRuntime/backends/aurora/aurora_interp.cpp`

```
No long locks (user 2026-12-08: "que nunca se bloquee abajo"; paused at 240, 66 presents/s
capped it to 60 until the next level). Fewer presents than asked is not judged any more: they go
out as the PC can (a paused or static picture gives fewer). Only the game slowing counts: under
54 frames/s for 5 seconds (not the first 5 after a load) lowers the rate by a quarter (not below
72); good seconds raise it again (a quarter of the asked rate every 2 s, up to the rate that
slowed it only after 20 s). Still slow at 72: off, retried after 10 s (#96, a GPU that cannot
draw the in-between frames). With vsync on no lower rate: under FIFO only the refresh paces
right (0.9.5: 144 -> 108 on a 144 Hz screen, the picture falling apart; user 2026-12-09), so
there it goes straight to off and retries.
```

## gxcore lighting uniforms

`lib/GXRuntime/graphics/gxcore/src/gxcore.cpp`

```
Lighting uniforms (S15): 8 XF lights + 4 material/ambient registers. Light
words (gx_recomp.h): [3]=RGBA8 color, [4..6]=cosatt, [7..9]=distatt,
[10..12]=pos, [13..15]=dir (f32 bit patterns). Lights are read only when a
light is enabled (lit_valid); the material registers are read by any channel
taking the full path (register material/ambient or lighting). Both are left
zero otherwise — the WGSL for such a draw never references them.
```

## gxcore full screen art and FMV

`lib/GXRuntime/graphics/gxcore/src/gxcore.cpp`

```
Full-screen 640x480 art (boot logos, drawn as a flat perspective plane) keeps its 4:3 size,
centred, its edge columns continued to the window edges (see still_full below).
FMV frames (512x512 RGBA8) are zoomed to fill the window with their aspect kept
(a little is cropped top/bottom) instead of being stretched.
A 4:3 video with side bars: 1 logical pixel wider per side, under the bars. Its edge column
is otherwise only partly covered and shows the white EFB clear (1x: 853x480 target).
```

## gxcore widescreen HUD

`lib/GXRuntime/graphics/gxcore/src/gxcore.cpp`

```
HUD in widescreen: this game draws its HUD and menus in perspective on a flat plane
close to the camera (all vertices at one view z, z func ALWAYS): mapped like 2D above.
With g_hud_widescreen (in levels), elements in the left/right third that do not touch
an edge are anchored to the window edges instead of the 4:3 area.
Text sheet glyphs (C4/C8 square 256/512) on one flat plane close to the camera: the subtitles
of the in-engine cutscenes and the hints use z LEQUAL (the HUD path below needs ALWAYS) and were
blended as 3D by frame interpolation, their letters jumbled in the in-between images (#96).
```

## gxcore loading screen layout

`lib/GXRuntime/graphics/gxcore/src/gxcore.cpp`

```
In levels (and their loading screen) side elements are anchored to the window
edge without stretching, also panels touching one edge (loading screen side panels
with zigzag borders, team emblems on them).
Stage loading screen (a stage is active but no 3D world has been drawn lately): its
layout stays 4:3 and centred (animated team emblems, zigzag panels, band tiles);
panels touching one edge are continued to the window edge with their outermost
texel column instead of being stretched or shifted.
```

## gxcore cached normals

`lib/GXRuntime/graphics/gxcore/src/gxcore.cpp`

```
Cached N/B/T fallback (Dolphin VertexLoaderManager normal_cache /
ConstantManager cached_normal). Expose the incoming cross-draw cache in the
uniform so a draw whose format omits an attribute reads the last-decoded
vertex's value instead of a zero input (normalize(0) = NaN). Then, if THIS
draw carried the attribute, advance the cache to its LAST vertex's raw
object-space value (Dolphin writes the cache on the loader's m_remaining==0
vertex). N/B/T are appended in the fixed vertex layout at these float slots.
```

## aurora_gx_thread publish size

`lib/GXRuntime/backends/aurora/aurora_gx_thread.cpp`

```
Publish mid-frame once this much FIFO is buffered so parsing overlaps the
game producing the rest of the frame. Small: RenderWare waits on draw-sync
tokens (GXSetDrawSync + GXReadDrawSync spin) ~3 times per frame, and each
wait lasts as long as the render thread needs to parse the unpublished
backlog. 48 KB: 1.27 ms per wait (3.8 ms/frame of game-thread spinning in
Seaside Hill); 8 KB: 0.11 ms (0.32 ms/frame), less total CPU too.
```

## aurora_gx_thread 60 FPS pacing

`lib/GXRuntime/backends/aurora/aurora_gx_thread.cpp`

```
60 FPS without vsync (mailbox, the default): a game frame is presented at a steady point after its
VI retrace (the console shows a frame at a retrace), not as soon as it is drawn. Mailbox shows a
frame at the first refresh after it is done; the moment it is done varies by a few milliseconds
with the game's and the renderer's work, and on a 120-240 Hz display that moved frames across
refreshes (held 2, 3 or 4 refreshes: a choppy 60, #70). With vsync on, the swap chain's wait
already ties presents to the display: off. The point is when frames have been ready lately (95th
percentile of the last 64) plus 1 ms, at most 9 ms (Linux 14) after the retrace; a frame ready later is
presented at once. Not while interpolating (it has its own clock). The wait ignores the game
waiting on this thread (it does GXDrawDone right after each frame and then idles until the next
retrace), but when the game misses a retrace (loading, heavy scenes) pacing pauses for a second:
holding a busy game slowed it down (a load spike once held every frame ~14 ms for 20 s).
```

## aurora_gx_thread early fences

`lib/GXRuntime/backends/aurora/aurora_gx_thread.cpp`

```
Fences queued behind the present being paced: the game waits on them (RenderWare sets a draw-sync
token right after GXCopyDisp and spins on it) while this thread sleeps until the pacing point, so
the game stood still 1.3-4.3 ms a frame. A fence only promises that the commands before it have
read guest memory; when everything before it in the queued chunks just sets registers (NOP, CP,
direct XF, BP, vertex-cache invalidate: nothing read from guest memory), it is completed now.
Caller holds g_mutex.
```

## Advanced actions split (`advanced_actions`)

`runtime/src/advanced_actions.cpp`, `config/recomp.ini`

```
Optional `Controles > Acciones avanzadas` (`adv_actions`, `adv_action_pad`, `adv_action_keys`) splits
Sonic Heroes' multiplexed GameCube B button across three independent bindings without modifying
disc or DOL logic:

- `Action / Attack` (`west` / `K`)
- `Light Speed Dash` (`lstick` / unbound)
- `Grab Lever / Switch` (`lb` / unbound)

Wraps `fn_800E2574`, `fn_800E25C4`, `fn_800E2614`, `fn_800E2654`, `fn_800E24D4` (the five DOL Action-B helpers for press/hold/release; `fn_800E259C`/`fn_800E2634` are Jump A pressed and stay unwrapped) and classifies by caller return address (`ctx.lr`): Light Speed
Dash call sites in `sub_80081DC4`, lever/pole/pulley grabs (`0x8006EB3C`, `0x800784A0`, `0x80084C44`,
`0x8008529C`, `0x80085394`), trap/cage mash escapes (`0x800AA770`, `0x800AA780`, accepting Grab or
Attack), and everything else to Action / Attack. When `adv_actions` is false or outside a stage,
wrappers forward straight to `sub_*_orig`. Retrace inputs are latched in `AdvancedActionsPoll()`
(inside `SiLatchPads`) and snapshotted once per game frame in `AdvancedActionsFrame()`.
```
