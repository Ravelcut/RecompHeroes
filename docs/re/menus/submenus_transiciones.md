# Menús advertiseD: navegación entre pantallas, submenús y transiciones

RE del 2026-12-12 (G9SE8P, REL advertiseD = módulo 1). Complementa `menu_principal_extra.md` (película
Maestro MAIN.ANM, segmentos de cursor, micro zoom); aquí: quién crea/destruye cada pantalla, la máquina de
estados de ADV_MAINMENU, el fondo vivo y las recetas para una pantalla propia desde EXTRA y SALIR.

Marcas: **[V]** leído en el código recompilado o en los datos del REL/DOL; **[D]** deducido (nombre, papel o
efecto visual no comprobado en ejecución).

Convenciones: `fn_1_X` = offset en .text del REL; `sub_9000XXXX` = X + 0xEC (nombre en `ppc/`). Secciones del
REL en ejecución: `g_rel_sec[1][2]` .text, `[5]` .rodata, `[6]` .data, `[7]` .bss. Aquí "data+X" = .data
(sección 6), "rodata+X" = sección 5, "bss+X" = sección 7.
Herramientas (`tools/re_menus/`, dol.py de aquí = dol_sub.py): `cz.py sub_X` condensa una función de `ppc/` a
pseudo-ensamblador (reconstruye el índice `fidx.txt` si falta), `rl.py <sec> <off> <n>` vuelca palabras del REL
con relocaciones, `dol.py <addr> <n>` lee main.dol.

---

## 1. Arquitectura: el anfitrión EasySelect y el registro de pantallas

Cada pantalla del menú (título, menú principal, Sala de audio, Teatro CG, Opciones, 2P...) es **un objeto
EasySelect distinto**. Nunca hay dos a la vez: cambiar de pantalla = la actual se suicida, el anfitrión libera
sus recursos, carga los de la siguiente y la crea. Lo persistente (fondo TAdvBg) cuelga de la raíz del
anfitrión, no de la pantalla.

### Anfitrión global `0x80303EC8` (decomp `SelectionState lbl_80303EC8`, mobject modos 0/1/4)

| Offset | Qué | |
|---|---|---|
| +0x04 | estado del anfitrión: 1→2, 2→[+0x08], **3 = cambiar de pantalla**, **4 = en marcha**, 5 = salir al juego | [V] |
| +0x08 | estado tras crear (entrada[1] = 4) | [V] |
| +0x0C | id de pantalla actual / pedida (la escribe el dtor de la pantalla) | [V] |
| +0x10 | id de la pantalla anterior (la lee el ctor de ADV_MAINMENU para colocar el cursor) | [V] |
| +0x1C/+0x20/+0x24 | petición de pantalla inicial al volver del juego: `fn_800A92CC(host,id,x)` pone 1/id/x | [V] |
| +0x28 | **contenedor TObject** (padre de la pantalla activa), creado por `sub_800A9444` (padre = +0x68) | [V] |
| +0x30 | entrada del registro de la pantalla activa | [V] |
| +0x40 | tabla A (arranque): data+0x2A08 | [V] |
| +0x44 | **tabla B (registro de pantallas)**: data+0x2A68 | [V] |
| +0x48 | callback de ayuda Omochao {0x8013BC78, create 0x8013BA88, 0x8013BBE0} (data+0x2BB8) | [V] |
| +0x4C..+0x54 | posición de cámara (floats) | [V] |
| +0x58 | flags (0x10/0x20/0x40/0x100 idioma/recursos; **0x200 = dibujar fundido**) | [V] |
| +0x64 | u8 alfa del fundido (0 = negro total: solo borra pantalla) | [V] |
| +0x68 | **raíz TObject**: de ella cuelgan TAdvBg (fondo) y el contenedor +0x28 | [V] |
| `*0x8042C34C` | callback "¿fondo activo?" = fn_1_11000 (TAdvBg.mode != 0) | [V] |

Init `sub_800A9ED4` (ppc_recomp.2.cpp:59477) [V]: pone a 0 MODESWITCH 0x18/0x1E/0x27/0x28, ids = 15, enlaza
advertiseD (`sub_80042310`, corre el prolog → rellena +0x40/+0x44/+0x48), y elige la primera pantalla: si
+0x1C == 0, tabla A con id = MODESWITCH+0x38 (0 escaneo progresivo, 1 título, 4 créditos); si no, tabla B con
id = +0x20 (vuelta del juego a Historia/Desafío/2P...).

Loop `sub_800A99F8` (ppc_recomp.2.cpp:59016) [V]:
- **estado 4**: ejecuta el árbol `+0x68` (`sub_80018368`), `MODESWITCH+0x30 += 1`, dibuja (`fn_800A96D4`).
  Si el contenedor `+0x28` se queda **sin hijos** (`[+0x28]+0x14 == 0`) → estado 3.
- **estado 3**: `entrada.Release()` (+0x14); si +0x0C == 15 → estado 5 (al juego). Si no, busca en `+0x44` la
  entrada con id == +0x0C; `+0x30 = entrada`, `+0x08 = e[1]`, `+0x04 = e[2]`; cámara; `+0x64 = 0xFF`,
  `flags &= ~0x200`; **callback de lectura de disco** `sub_8001303C(0x800A923C)`; `e.Load()`;
  `e.Create(host+0x28)`; `sub_8001303C(0)`.
- `fn_800A923C` (callback mientras se lee disco): si el fondo está activo ejecuta el árbol +0x68 y dibuja →
  **el fondo sigue vivo durante la carga** [V código, efecto D].

### Registro de pantallas (tabla B, data+0x2A68, entradas de 0x18 bytes, fin id = -1) [V]

`{ s32 id; s32 estadoTrasCrear (=4); s32 estadoInicial (=1); void Load(); TObject* Create(parent); void Release(); }`

| id | Pantalla | Load | Create | Release |
|---|---|---|---|---|
| 1 | Título (adv_title) | fn_1_1278 | fn_1_1210 | fn_1_1250 |
| 2 | Escaneo progresivo | fn_1_7014 | fn_1_6F70 | fn_1_6FD8 |
| 3 | Selección de partida (adv_fileselect) [D] | fn_1_39D0 | fn_1_38C8 | fn_1_390C |
| **4** | **ADV_MAINMENU** (principal + 1P + EXTRA) | fn_1_53D8 | fn_1_52EC | fn_1_532C |
| 5 | Historia (adv_story) | fn_1_8668 | fn_1_85FC | fn_1_863C |
| 6 | Desafío (adv_challenge) | fn_1_A578 | fn_1_A460 | fn_1_A4A0 |
| 7 | Opciones (adv_option) | fn_1_C944 | fn_1_C8D0 | fn_1_C910 |
| 8 | Selección de partida, variante [D] | fn_1_39D0 | fn_1_3884 | fn_1_390C |
| **9** | **Sala de audio (ADV_AUDIO)** | fn_1_D758 | fn_1_D5F8 | fn_1_D638 |
| **10** | **Teatro CG (ADV_CG)** | fn_1_EBE8 | fn_1_EB80 | fn_1_EBC0 |
| 11 | 2P (adv_2p) | fn_1_104E8 | fn_1_103F0 | fn_1_10430 |
| 12 | PAL 50/60 Hz (adv_pal) [D] | fn_1_10C24 | fn_1_10B80 | fn_1_10BE8 |
| 13 | Reproductor de CG (ADV_MOVIE) | fn_1_DD58 | fn_1_DCD0 | fn_1_DD10 |
| 15 | (no está en la tabla) = salir al juego (estado 5) | | | |

Tabla A (data+0x2A08): {1 título}, {0 progresivo}, {4 → fn_1_13510/1338C/13400 = créditos (adv_staffroll)}, -1.
Ojo: el id 4 de la tabla A NO es el menú; las tablas son independientes.

### Prolog/epilog del REL (recursos compartidos) [V]

- `fn_1_8740` (sub_9000882C, ppc_recomp.9.cpp:73137), llamado por `_prolog` y por `fn_1_DD10`: escena/cámara del
  anfitrión (`sub_800A9584`, `sub_800A94E8`), fuente "adv_num24", **carga adv_bg.one** (fn_1_11994),
  **crea TAdvBg con padre host+0x68** (fn_1_118E4), carga adv_help.one (fn_1_10FD8), Omochao
  (sub_8013BC78), ventanas (fn_1_15294), sub_801262DC, fn_1_6A0C (12 bancos de sonido bss+0x140);
  `sub_800A9418(host, {data+0x2A08, data+0x2A68, data+0x2BB8, fn_1_11000})` → host+0x40/+0x44/+0x48 y
  `*0x8042C34C`; `sub_800A9444` crea el contenedor host+0x28.
- `fn_1_86C8` (sub_900087B4), llamado por `_epilog` y por el Load de la pantalla 13: deshace todo,
  incluido **borrar TAdvBg** (fn_1_11940: libera adv_bg.one y llama al dtor virtual +0x08 con 1).

---

## 2. Base EasySelect (todas las pantallas) [V]

decomp `src/game/easySelect.cpp`; **los nombres de campo del decomp van corridos**: +0x28 es el modo ACTUAL y
+0x2C el PEDIDO (`fn_800A8290`: si +0x2C != +0x28 → +0x28 = +0x2C y cambio de modo).

| Offset | Campo |
|---|---|
| +0x04 | u16 flags TObject (1 matar, 0x10 no dibujar...) |
| +0x18 | vtable |
| +0x28 / +0x2C | modo actual / modo pedido |
| +0x34 | f32 cabezal de la película Maestro (frame) |
| +0x38 | película (registro con tabla de claves {char* etiqueta, f32 frame}) |
| +0x40 / +0x44 / +0x48 | id siguiente si +0x48 != 0 / id siguiente si +0x48 == 0 / selector |
| +0x4C | contenedor de hijos temporales (ayuda Omochao) |
| +0x50 / +0x54 / +0x58 | objeto ayuda / modo al que volver / id de ayuda |
| +0x60 / +0x64 / +0x68 | modo al acabar la animación / clave inicial / clave final |
| +0x78 / +0x7C | espera antes del fundido / u8 alfa |

Modos genéricos (`fn_800A8290` = Exec, slot +0x0C):

| Modo | Efecto |
|---|---|
| 0 | nada |
| 1 | al entrar: `frame = claves[+0x64]`; cada tick frame += 1.0; al llegar a `claves[+0x68]` → modo +0x60 |
| 2 | `flags |= 1` → el padre lo borra → dtor `fn_800A8620` → `host+0x10 = host+0x0C; host+0x0C = (+0x48 ? +0x40 : +0x44)` (si id 9 o 13, flags |= 0x20) |
| 3 | espera +0x78 frames, luego alfa −8/frame (32 frames) a host+0x64 con flag 0x200 (fundido a negro) → modo 2 |
| 4 | ayuda Omochao: `host.callback->create(self, &+0x58)` = `fn_8013BA88` (objeto 0x8C + `sub_80111578(hint, id)`); al terminar vuelve a +0x54 |

Tras el switch: slot OnExec (+0x30) y `fn_8012CEF0(película, frame)`. Disp (slot +0x10) = `fn_800A8264` →
`fn_8012CC20(película)`. `fn_800A8174(obj, id)` = pedir ayuda (modo 4).

Vtable (offsets): +0x08 dtor, +0x0C Exec, +0x10 Disp, +0x14 TDisp, +0x18 PDisp, +0x1C ImmAftSetRaster,
+0x20 Debug, +0x24 Error, +0x28 Render, **+0x2C SetMode** (cambio de modo), **+0x30 OnExec** (cada tick).

| Clase | vtable | dtor | Disp | SetMode | OnExec | Tamaño |
|---|---|---|---|---|---|---|
| ADV_MAINMENU | data+0x10D8 | fn_1_4E18 | 800A8264 | fn_1_4A84 | fn_1_4D50 | 0x3C0 |
| ADV_AUDIO | data+0x5964 | fn_1_D3F8 | fn_1_D288 | fn_1_D090 | fn_1_D32C | 0x1E4 |
| ADV_CG | data+0x63CC | fn_1_E9D0 | fn_1_E7C4 | fn_1_E820 | fn_1_E890 | 0x13C |
| TAdvHelp | data+0x7D98 | fn_1_10ED8 | fn_1_10E44 | (Exec fn_1_10E70) | | 0x30 |
| TAdvBg | data+0x81CC | fn_1_115DC | fn_1_112CC | (Exec fn_1_1151C) | | 0x70 |

Botones (`sub_800A9398(host,-1)`, máscaras en 0x8042CFA0/A4/A8) [V]: **1 = B** (0x200), **2 = A o START**
(0x1100), **3 = Y** (0x800, ayuda Omochao). Direcciones (`sub_800A92E0(host, máscara, puerto)` con repetición):
0x1 izq, 0x2 der, 0x4 abajo, 0x8 arriba.
Efectos (`sub_800B52E8(*0x8042C388, id, 0, 0)`): 0xE007 mover, 0xE008 decidir, 0xE009 atrás, 0xE018 bloqueado.

---

## 3. ADV_MAINMENU: un objeto, tres menús (principal, 1P, EXTRA)

1P y EXTRA **no son pantallas**: son modos del mismo objeto y de la misma película MAIN.ANM. Solo 2P y
OPCIONES (y lo que cuelga de 1P/EXTRA) cambian de pantalla.

### Campos propios [V]

| Offset | Campo |
|---|---|
| +0x3C | índice de película en data+0xDF4 (siempre 0) |
| +0x80 / +0x84 / +0x88 / +0x8C / +0x90 | elemento elegido por slot: 1P / – / **EXTRA** / – / **principal (celda)** |
| +0x94 + k·0x8C | `sel[k]` {s32 ids[32]; +0x80 cuenta; +0x84 índice; +0x88 vuelta}: sel0 +0x94 (1P), sel2 **+0x1AC** (EXTRA), sel4 **+0x2C4** (principal); sel1/sel3 sin uso |
| +0x350 + slot·0xC | segmento de cursor {inicio, bucle, fin} (ver menu_principal_extra.md) |
| +0x38C..+0x3B0 | habilitado[10]: [0..3] celdas, [4..7] 1P, [8..9] EXTRA (fn_1_3B28; deshabilitado → textura "icon_no") |
| +0x3B4 | 1 si hay ≥ 2 mandos (fn_1_3AC0, cada tick) |
| +0x3B8 | 1 = fundido a negro al salir (solo al ir al juego) |
| +0x3BC | ventana de diálogo activa (fn_1_150AC) |

### Etiquetas de MAIN.ANM (data+0xC0C, 61 claves) [V]

`0 main 1 mained | 2-6 1p 1ped apeded 1pent 1pented | 7-11 2p… 2pent 2pented | 12-16 ex… exent exented |
17-21 opt… optent optented | 22 1p2 23 1p2m 24 1p2ed | 25-29 story… | 30-34 chal… | 35-39 hard… |
40-44 tut… | 45 1p3 46 1p3ed | 47 ex2 | 48-52 cg cged cgeded cgent cgented | 53-57 aud auded audeded audent
audented | 58 ex3 59 ex3ed 60 ex2m`

### Máquina de estados (OnExec `fn_1_4D50` / SetMode `fn_1_4A84`) [V]

| Modo | Función (sub_) | Qué hace |
|---|---|---|
| 1 | (EasySelect) | reproduce [+0x64 → +0x68] y pasa a +0x60 |
| 2 / 3 | (EasySelect) | salir de la pantalla / fundido y salir |
| 4 | (EasySelect) | ayuda Omochao (Y) |
| **5** | fn_1_47D8 (sub_900048C4) | **menú principal**: cursor 2×2, A/B/Y |
| **6** | fn_1_45A4 (sub_90004690) | **submenú 1P**: cursor 2×2 (sel0) |
| 7 | fn_1_4588 (sub_90004674) | `+0x48=1, +0x40=11, +0x2C=2` → pantalla 2P |
| **8** | fn_1_4360 (sub_9000444C) | **submenú EXTRA**: lista vertical (sel2) |
| 9 | fn_1_4344 (sub_90004430) | `+0x48=1, +0x40=7, +0x2C=2` → Opciones |
| 10 | fn_1_4294 (sub_90004380) | transición principal→submenú: claves rodata+0xC4[celda], luego modo **celda+6** |
| 11 | fn_1_423C (sub_90004328) | salida: claves rodata+0xE4[celda], luego modo 3 (si +0x3B8) o 2 |
| 12 | fn_1_4200 (sub_900042EC) | vuelta al principal: claves {0 "main", 1 "mained"} → modo 5 |
| 13 | fn_1_416C (sub_90004258) | diálogo Súper Difícil (ventana de 4 textos, grupo 8): 1 → empezar, 2 → continuar, 3 → cancelar (modo 6) |
| 14 | fn_1_4118 (sub_90004204) | aviso "hacen falta 2 mandos" (texto 6,2) → resultado 1 → modo 5 |

SetMode `fn_1_4A84` (sub_90004B70): siempre cierra la ventana +0x3BC; 5/6/8: coloca cursor (`fn_1_119E0(sel,
item)`, `fn_1_4058(obj,slot,item)`, `fn_1_4028`); 13/14: crea la ventana (`fn_1_152C0` params,
`fn_8012ECA8(grupo,i)` textos, `fn_1_150AC(obj,&p)`). **Un modo desconocido (≥ 15) no hace nada aquí ni en
OnExec** (solo fn_1_3AC0): se puede usar libremente para modos nuestros [V].

Helpers: `fn_1_3FDC` (sub_900040C8) "decidir": `+0x2C=1, +0x60=11`, claves "Xent/Xented" de
`data+0xF70[slot][item]`. `fn_1_3F3C` (sub_90004028) "atrás": `+0x2C=1, +0x60=12`, claves rodata+0xE4[+0x90],
`+0x80=+0x88=0`, `+0x90 = 2` si venía de EXTRA (modo 8) o 0 si de 1P, fondo `fn_1_11750(1)`.

### Menú principal (modo 5) [V]

- 4 celdas, ids en sel4 (+0x2C4) puestos en el ctor; **el movimiento está en código** (`fn_1_11C8C` =
  sub_90011D78), rejilla fija: 0 (1P) arriba-izq, 1 (2P) abajo-izq, 2 (EXTRA) arriba-der, 3 (OPCIONES) abajo-der.
  Índice ≥ 4 no tiene casos (no se mueve) y `fn_1_11A38` lo recorta a cuenta−1.
- Al cambiar: 0xE007, `fn_1_4058(obj,4,celda)`, `fn_1_4028(obj,4)`, `fn_1_11704()` (paso de color del fondo).
- **B**: 0xE009, `+0x48=0, +0x2C=2` → pantalla +0x44 = 1 (título).
- **A**: si `+0x38C[celda]`: 2P sin 2 mandos → 0xE018 y modo 14; si no 0xE008, `+0x2C=1, +0x60=10`, claves
  `data+0xF20[celda]` ({5,6} 1pent, {10,11} 2pent, {15,16} exent, {20,21} optent), fondo
  `fn_1_11750(rodata+0xB0[celda])` = 2/3/4/5. Deshabilitada → 0xE018.
- **Y**: `fn_800A8174(obj, rodata+0x10C[celda])` (≥ 2 mandos: 0x141,0x142,0x144,0x145) o +0x11C (0x143 en 2P).

Transiciones por celda (modo 10 = rodata+0xC4, modo 11/atrás = rodata+0xE4):

| Celda | Entrar (modo 10) | Destino | Salir/atrás |
|---|---|---|---|
| 0 1P | 22 "1p2" → 25 "story" | modo 6 | 45 "1p3" → 46 "1p3ed" |
| 1 2P | 22 "1p2" → 24 "1p2ed" | modo 7 → pantalla 11 | 45 → 46 |
| 2 EXTRA | 47 "ex2" → 48 "cg" | modo 8 | **58 "ex3" → 59 "ex3ed"** |
| 3 OPCIONES | 22 → 24 | modo 9 → pantalla 7 | 45 → 46 |

### Submenú 1P (modo 6) [V código; nombres por las etiquetas]

4 elementos (sel0, rejilla 2×2 de `fn_1_11C8C`), habilitado `+0x39C + 4·item`, ayuda rodata+0x134.
0 Historia → `fn_1_3F0C`: +0x40=5; 1 Desafío → `fn_1_3EDC`: +0x40=6 (habilitado si progreso guardado +0x22);
2 Súper Difícil ("hard", habilitado si `sub_80117274(...,5) == 141` = 141 emblemas) → modo 13 → `fn_1_3D30`
(14 fases de rodata+0x144 con Team Sonic, MODESWITCH 0x28=2, 0x2A=4, +0x40=15, +0x3B8=1);
3 Tutorial ("tut") → `fn_1_3C40` (fase 0x19, +0x40=15). B → `fn_1_3F3C` (1p3 → main → modo 5).

### Submenú EXTRA (modo 8) [V]

- 2 elementos en sel2 (+0x1AC): ids 0 = CG, 1 = Audio. Cursor `fn_1_11FFC` (sub_900120E8): **lista genérica**
  arriba −1 / abajo +1, recortada por la cuenta (sin vuelta) y devuelve `ids[índice]`. Añadir un id a sel2
  basta para que el cursor del juego llegue a él, pero todas las tablas por elemento tienen solo 2 entradas.
- Habilitado `+0x3AC[item]` (= [8],[9]); segmentos `data+0xEF4`; Xent `data+0xF60` {51,52} cgent, {56,57}
  audent; ayuda Y `rodata+0x12C` = {0x17C, 0x17B}.
- **A**: 0xE008; item 1 → `+0x48=1, +0x40=9` (Audio); item 0 → `+0x40=10` (CG); `fn_1_3FDC`. Item ≥ 2: solo
  suena 0xE008, no pasa nada. **B**: 0xE009, `fn_1_3F3C`.

### Ctor `fn_1_4E9C` (sub_90004F88): volver al sitio correcto según `host+0x10` [V]

| Pantalla anterior | Modo tras la animación | Animación de entrada | Cursor | Fondo |
|---|---|---|---|---|
| 5 Historia / 6 Desafío | 6 (1P) | 23 "1p2m" → 25 "story" | +0x80 = 0 / 1, +0x90=0 | 2 |
| **10 CG / 9 Audio** | **8 (EXTRA)** | **60 "ex2m" → 48 "cg"** | **+0x88 = 0 / 1**, +0x90=2 | 4 |
| 7 Opciones / 11 2P | 5 | frame 0 → 0 "main" | +0x90 = 3 / 1 | 1 |
| otra (título...) | 5 | frame 0 → 0 "main" | +0x90 = 0 | 1 |

En todos: `+0x28 = +0x2C = 1` (arranca ya en modo 1, sin pasar por SetMode), `+0x40 = +0x44 = 1`, crea su
TAdvHelp (`fn_1_10F40(new 0x30, obj)`), fn_1_3B28 (habilitados), sel0/sel2/sel4 con sus ids.

---

## 4. EXTRA → Sala de audio / Teatro CG y vuelta [V salvo lo marcado]

1. Modo 8, A sobre CG: 0xE008, `+0x48=1, +0x40=10`, modo 1 con "cgent→cgented" (14 frames, destello).
2. Modo 11: "ex3 → ex3ed" (las tarjetas de EXTRA salen) → como `+0x3B8 == 0`, **modo 2 directo, sin fundido**.
3. Dtor: host+0x10 = 4, host+0x0C = 10. El contenedor queda vacío → estado 3 en el siguiente tick del anfitrión.
4. Release(4) = `fn_1_532C` (libera adv_mainmenu.one y las texturas bss+0x90/+0xE0).
   Load(10) = `fn_1_EBE8`: `fn_1_11750(4)` (fondo y música SNG_SYS4 sin cambios) + carga `adv_cg_us.one`
   (data+0x60A0). Create(10) = `fn_1_EB80(host+0x28)` → ADV_CG (`fn_1_EA48`): `+0x40=+0x44=4`, 6 elementos,
   su TAdvHelp, su película (data+0x5D40). Su entrada la anima su propia película (estado 5 → lista → 6).
   El fondo TAdvBg no se toca: sigue dibujándose debajo (cuelga de host+0x68 y se creó antes que el
   contenedor → se ejecuta/dibuja antes = detrás [D orden]).
5. ADV_CG, B: 0xE009, modo 2 → id 4 → Release(10), Load(4) (`fn_1_53D8`: recarga adv_mainmenu.one y resuelve
   texturas), Create(4) → ctor ve `host+0x10 == 10` → "ex2m → cg" y modo 8 con el cursor en CG.
6. ADV_CG, A sobre un vídeo: `fn_1_E328`: `+0x78=120, +0x2C=3` (**fundido a negro**), `+0x40=+0x44=13`,
   bss+0x720 = vídeo. Load(13) = `fn_1_DD58` = epilog completo (**destruye el fondo**) + enlaza movieD;
   Release(13) = `fn_1_DD10` → `fn_1_8740` (lo recrea todo).

Sala de audio (id 9): igual pasos 1-3 con "audent". Load `fn_1_D758` libera lo compartido para hacer sitio
(bancos de sonido fn_1_69AC, sub_80126254, ventanas fn_1_15268, Omochao, adv_help.one), desbloquea pistas por
progreso, carga `adv_audio.one` (data+0x4D78) y pone `SNG_SYS4.adx`; **no** toca TAdvBg. Create
`fn_1_D5F8` → ADV_AUDIO (`fn_1_D47C`): `+0x40=+0x44=4`, empieza en modo 1 con frame 0 → clave 0 → modo 5.
Release `fn_1_D638` vuelve a cargar todo lo compartido (y crea TAdvBg si faltara).

## 5. Fondo y barras

- **TAdvBg** (adv_bg.cpp) [V]: singleton `bss+0x7D0`, creado en `fn_1_8740` con padre host+0x68, vive todo
  el REL (solo lo borran el epilog y la pantalla 13). Tres "ventanas" Maestro de adv_bg.one dibujadas con
  `fn_8012CE00(win, x, y)` en su Exec.
  `fn_1_11750(m)` (SetMode): 1 principal (desde 2..5 pasa a 6..9 = deslizar y volver a 1; pone SNG_SYS1),
  2 1P (SNG_SYS2), 3 2P (SNG_SYS3), 4 EXTRA (SNG_SYS4), 5 Opciones (`fn_800CC1C4`). `fn_1_11704` = paso de
  color en modo 1 (lo llama el cursor del principal). Quien lo cambia: ADV_MAINMENU (rodata+0xB0, ctor,
  atrás), ADV_CG Load (4), ADV_OPTION (5), ADV_2P (3).
- **TAdvHelp** (vtable data+0x7D98, recurso global adv_help.one, data+0x7C9C) [V]: cada pantalla crea el
  suyo como hijo (`fn_1_10F40(new 0x30, pantalla)`); muere con la pantalla. Barra inferior de ayuda [D].
- **TAdvBar** (vtable data+0x7D6C, adv_bar.one) [V clase, D uso]: misma forma, por pantalla.
- Fundido: solo de salida (modo 3, host+0x64/0x200); la entrada de cada pantalla es su propia película.

---

## 6. Recetas

### (a) Una pantalla propia desde EXTRA como un submenú más

**Lo que no es viable**: reutilizar ADV_AUDIO/ADV_CG con datos nuestros (están cableadas a adv_audio.one /
adv_cg_us.one, sus tablas y su lógica); que su tarjeta sea parte de MAIN.ANM sin parchear la
película (ver menu_principal_extra.md). La tarjeta y la pantalla se dibujan en nativo; lo que sí puede ser del
juego es **toda la lógica, la transición y el fondo**.

**Opción B (recomendada): modo propio dentro de ADV_MAINMENU** — misma transición que Audio/CG, fondo vivo
sin tocar, sin capturas, sin tablas nuevas ni direcciones guest nuevas.
1. Cursor: mantener `+0x88` del juego en 0/1 y un indicador propio para la tarjeta nueva. No meter el id 2 en sel2: SetMode(8) y fn_1_3FDC indexan tablas de 2 entradas
   (`data+0xEF4`, `data+0xF60`) → basura.
2. A sobre la tarjeta nueva (en `wrap_fn_1_4360`): 0xE008; destello propio (o ninguno: "cgent/audent" destellan otra
   tarjeta); `+0x64 = 58 ("ex3"), +0x68 = 59 ("ex3ed"), +0x60 = 15, +0x2C = 1` → el juego reproduce la salida
   de EXTRA exactamente como antes de abrir Audio/CG.
3. Modo 15: SetMode/OnExec no lo conocen (inerte), EasySelect sigue llamando a `fn_8012CEF0` con el frame
   quieto en "ex3ed". En `wrap_fn_1_4D50`: si `+0x28 == 15`, ejecutar y dibujar la pantalla nativa
   (entrada animada propia: es lo que haría la película de Audio/CG). Si en "ex3ed" queda algo visible de la
   película, ocultar el objeto con `obj+4 |= 0x10` mientras dure (ojo: también oculta su TAdvHelp; por
   comprobar con captura) [D].
4. Ayuda Y (opcional): `sub_800A8174(obj, id_hint)` con un id de hintmenu existente.
5. B en la pantalla: 0xE009; `+0x64 = 60 ("ex2m"), +0x68 = 48 ("cg"), +0x60 = 8, +0x2C = 1` (el frame lo pone
   EasySelect al entrar en modo 1). Al llegar a modo 8, SetMode coloca el cursor con `+0x88` (dejarlo en 0/1)
   y nosotros reactivamos el indicador propio. Es la misma animación que vuelve de Audio/CG.
6. Fondo y música: no tocar (queda en modo 4 / SNG_SYS4, como en el Teatro CG).
Hooks: ya están en [wrap] `fn_1_4360` y `fn_1_4D50`; no hace falta nada más. Diferencia con el original:
el juego destruye ADV_MAINMENU y libera adv_mainmenu.one; aquí sigue vivo (sin coste visible).

**Opción C: pantalla real nueva (id 16)** — fiel también en el ciclo de vida, más trabajo:
1. Runtime: API para registrar funciones nativas en direcciones guest falsas (`g_func_extra`,
   machine.cpp:35, hoy sin función pública; `ppc_call_indirect` → `LookupFunc` ya la consulta). Direcciones
   fuera de DOL/REL (p. ej. 0x8F000000 + 4n); solo se usan como destino de llamada.
2. Wrap de `fn_1_8740` (sub_9000882C): tras el original, reservar en el heap del juego (`sub_80012994`) una
   copia de data+0x2A68 (14 entradas) + `{16, 4, 1, Load, Create, Release}` + terminador, y
   `Write32(0x80303EC8 + 0x44, copia)`. Rehacerla en cada llamada (prolog y vuelta de la pantalla 13; las
   direcciones del REL cambian en cada enlace). Liberarla en un wrap de `fn_1_86C8`.
3. Create(parent): `obj = sub_80012994(0x80+)`, ctor EasySelect `sub_800A8828(obj, parent)`, vtable propia en
   memoria guest (copia de la de ADV_AUDIO con +0x2C/+0x30 y Disp apuntando a nuestras funciones),
   `+0x40 = +0x44 = 4`, `+0x28 = +0x2C = 1`, TAdvHelp con `fn_1_10F40(new 0x30, obj)`. Salir: `+0x2C = 2`.
4. EXTRA, A sobre la tarjeta nueva: `+0x48=1, +0x40=16`, luego `+0x2C=1, +0x60=11` con claves propias (fn_1_3FDC no
   vale para item 2) → mismo "ex3" y cambio de pantalla.
5. Vuelta: wrap del ctor `fn_1_4E9C` (añadir a [wrap]): si `host+0x10 == 16`, repetir el caso 9/10:
   `+0x60=8, +0x64=0x3C, +0x68=0x30, +0x34 = claves[0x3C].frame, +0x90=2, +0x88=0/1, fn_1_11750(4)` y
   activar el indicador propio.
Riesgos: al volver se recarga adv_mainmenu.one → las texturas bss+0x90/+0xE0 cambian de dirección
(main_menu_exit.cpp debe releerlas); memoria guest en retail (24 MB, sin RAM extra); fallo de búsqueda en la tabla = el anfitrión se queda en estado 3 sin pantalla.

### (b) Quinta tarjeta SALIR en el menú principal

Viable con la lógica del juego, pero **siempre con wrapper**: el modo 5 decide destino por código
(`modo = celda + 6`), así que una celda 4 sin wrapper iría a modo 10 en bucle, leería Xent de `data+0xF20[4]`
(fuera de tabla) y ayuda de rodata+0x11C. Receta:
1. Cursor: mantener `+0x90` en 0..3 y un indicador "SALIR" (SetMode(5) indexa con +0x90 en tablas de 4).
   Movimiento: la rejilla 2×2 está en `fn_1_11C8C`; el paso a SALIR lo pone `wrap_fn_1_47D8` (ya existe).
   Al moverse: 0xE007 y `fn_1_11704()` como el juego.
2. A sobre SALIR: 0xE008 y, como hace el juego con 2P sin mandos, `+0x2C = 15` (modo nuestro). En un wrap de
   SetMode `fn_1_4A84` (nuevo en [wrap]) para modo 15: crear la ventana del juego igual que el caso 13
   (`fn_1_152C0(&p)`, textos p0..pc, `p.i10`, floats rodata+0x180.., `obj+0x3BC = fn_1_150AC(obj,&p)`; textos
   propios en memoria guest con el formato de mensajes: ver el documento de ventanas). En
   `wrap_fn_1_4D50`, modo 15: `r = fn_1_146C0(+0x3BC)` como fn_1_416C: Sí → salir del programa; No/cancelar
   (3) → `+0x2C = 5` (SetMode cierra la ventana y restaura el cursor). Ventana nula → `+0x2C = 5`.
3. B en SALIR: igual que el juego (`+0x48=0, +0x2C=2` → título). Y: interceptar (rodata+0x10C[4] no existe).
4. Resaltado de la tarjeta: la película no tiene segmento para una 5.ª celda → nativo (otro documento).

## 7. Riesgos generales

- `+0x28/+0x2C`: escribir siempre el modo PEDIDO (+0x2C); +0x28 lo pone EasySelect.
- Cualquier índice de elemento ≥ cuenta de las tablas del REL lee datos vecinos sin avisar.
- `fn_1_4A84` cierra la ventana +0x3BC en cada cambio de modo.
- Estados del anfitrión: no cambiar host+0x0C a mano (lo hace el dtor); pedir pantalla = +0x48/+0x40 y modo 2.
- La pantalla 13 (vídeos) y la salida al juego destruyen y recrean TAdvBg y recursos compartidos.

## 8. Direcciones en ppc/ (para leer el código)

ppc_recomp.2.cpp: sub_800A8174 :56806, sub_800A8290 :56913, sub_800A9398 :58401, sub_800A99F8 :59016,
sub_800A9ED4 :59477. ppc_recomp.5.cpp: sub_8013BA88 :35212. ppc_recomp.9.cpp: sub_90004028 :66495,
sub_900040C8 :66550, sub_90004204 :66660, sub_90004258 :66692, sub_900042EC :66753, sub_90004328 :66773,
sub_90004380 :66804, sub_9000444C_orig :66876, sub_90004690 :67091, sub_900048C4_orig :67311,
sub_90004B70 :67553, sub_90004E3C_orig :67788, sub_90004F88 :67923, sub_900087B4 :73092,
sub_9000882C :73137, sub_9000D724 :80136, sub_9000D844 :80246, sub_9000ECD4 :82093.
ppc_recomp.10.cpp: sub_9001183C :1157, sub_90011A2C :1347, sub_90011D78 :1688, sub_900120E8 :2010.
