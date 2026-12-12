# Pantalla de Opciones (ADV_OPTION) y sus hexágonos

RE del 2026-12-12. Fuentes: `advertiseD.rel` (secciones y relocaciones), `advertise/<idioma>/adv_option.one`
(PRS → `ADV_OPTION.TXD` + `OPTION.ANM`), decomp (`adv_option.cpp`, `adv_challenge.cpp`, `adv_bg.cpp`,
`game/easySelect.cpp`) y recomp `ppc_recomp.9.cpp`/`.10.cpp`.
Scripts (`tools/re_menus/`): `scene.py` (escena del ANM), `rd.py` (datos del REL con
relocaciones), `sheet.py`; y `one.py` (PRS), `kf3.py`/`an.py` (keyframes), `rel.py`.

Marcas: **[V]** verificado (leído en datos o código); **[D]** deducido (coherente, sin confirmar en código).

Notación: `fn_1_X` = offset en .text del REL; recomp `sub_9000(X+0xEC)`. `ro+X` = `g_rel_sec[1][5]+X`
(.rodata), `da+X` = `g_rel_sec[1][6]+X` (.data). Secciones del REL: 2 .text (fichero 0xEC), 5 .rodata
(0x15420, 0x1D08), 6 .data (0x17128, 0x8593), 7 .bss (0x84C). **Ojo:** `options_hex.cpp` usa
`g_rel_sec[1][5]+0xF48`: es .rodata (bien), aunque la decomp lo llame `lbl_1_rodata_F48`.

## 0. Resumen de una línea

Toda la pantalla de Opciones es **una película Rt2dMaestro (`OPTION.ANM`) con un único cabezal**
(EasySelect `obj+0x34`). Los hexágonos no son objetos del código: son 45 objetos fijos de la escena
del ANM. Seleccionar un hexágono = poner el cabezal en bucle sobre un **segmento de keyframes** con
etiquetas (`audio`→`audioed`, etc.) en el que ese hexágono sale resaltado y su icono animado. Igual
que el menú principal (`menu_principal_extra.md`). El código solo elige segmentos.

## 1. Objeto ADV_OPTION (EasySelect + extensión), tamaño 0x40C

Clase: nombre `"ADV_OPTION"` (da+0x3C98, puntero da+0x3CA4), vtable da+0x3CA8. **[V]**

| Off | Campo | Notas |
|---|---|---|
| +0x18 | vtable | da+0x3CA8 |
| +0x28 | modo actual | lo lee Exec (`sub_9000C578`) **[V]** |
| +0x2C | modo pedido | EasySelect `fn_800A8290`: si ≠ +0x28 → copia y llama a SetMode (vt slot8) **[V]** |
| +0x34 | f32 cabezal (frame) | `fn_8012CEF0(anim, frame)` cada tick **[V]** |
| +0x38 | modelo de animación | da+0x3AB4 (OPTION.ANM); en modo 11 da+0x3B8C (deflicker) **[V]** |
| +0x40 / +0x44 / +0x48 | destino de salida | dtor: si +0x48≠0 usa +0x40 (=4) si no +0x44 (=4; Datos de partida pone 8) **[V]** |
| +0x50 / +0x54 / +0x58 | ventana de ayuda / modo de vuelta / id de mensaje | modo 4 (`fn_800A8174`) **[V]** |
| +0x60 | modo tras el segmento | modo 1 **[V]** |
| +0x64 / +0x68 | índices de clave inicio / fin del segmento de modo 1 | `fn_1_7B24` (sub_90007C10) copia par **[V]** |
| +0x6C | 1 = acaba un frame antes | `fn_800A8194` **[V]** |
| +0x70 / +0x74 | índices de clave del bucle (modo 6…) | `fn_1_B03C`, `fn_800A8120` **[V]** |
| +0x80 | latch de ventanas de tarjeta | SetMode lo pone a 0 **[V]** |
| +0x84 | Audio: 0 estéreo, 1 mono, 2 Dolby (config 0x12) | `fn_1_A9E0`/`AA10` **[V]** |
| +0x88 | Vibración (config 0x15 invertida) | `fn_1_A91C`/`A954` **[V]** |
| +0x8C | idioma de texto (config 0x13, 3↔4 intercambiados) | `fn_1_A808`/`A85C` **[V]** |
| +0x90 | idioma de voz (config 0x14) | `fn_1_A76C`/`A79C` **[V]** |
| +0x94 | **id del hexágono seleccionado** 0..4 | **[V]** |
| +0x98 | Anti parpadeo (flag 0x8042C0C0 == 0) | `fn_1_A714`/`A72C` **[V]** |
| +0x9C, +0x128, +0x1B4, +0x240, **+0x2CC**, +0x358 | 6 cursores de 0x8C (audio 3, vib 2, texto 6, voz 2, **rejilla de hexágonos 5**, antiparpadeo 2) | `__construct_array(…,0x8C,6)` **[V]** |
| +0x3E4/+0x3E8/+0x3EC | modos según respuesta de ventana | `fn_1_B218` **[V]** |
| +0x3F8 | control de tarjeta (`fn_80126200`) | **[V]** |
| +0x3FC | ventana de mensaje | `fn_1_AAC0` la libera **[V]** |
| +0x400 / +0x404 | 2.º modelo (da+0x3BF4, start/stop) y su frame | solo modo 11 **[V]** |
| +0x408 | paso de Idioma: 0 voz, 1 texto | **[V]** |

Cursor (`adv_bg.cpp`, 0x8C bytes) **[V]**: `s32 arr[32]` (ids), +0x80 count, +0x84 index, +0x88 wrap.
Rejilla de hexágonos: base +0x2CC → arr +0x2CC.., count **+0x34C**, index **+0x350**, wrap **+0x354** (0).

### Funciones del objeto

| fn_1 | sub_ | Papel |
|---|---|---|
| C608 | sub_9000C6F4 | Create: EasySelect ctor, cursores, +0x94 = 2 si se vuelve de Datos de partida (`fn_800A8BF0(0x80303EC8)+4` ∈ {3,8}) si no 0; rejilla += 0,1,2,3,4 |
| C1F0 | sub_9000C2DC | SetMode(mode) (vt slot8) |
| C48C | sub_9000C578 | Exec (vt slot9): switch +0x28; si +0x400, `fn_8012CEF0(+0x400,+0x404)` |
| C54C | sub_9000C638 | dtor |
| C450 | sub_9000C53C | libera dibujo (`fn_800A8264`, +0x400) |
| C8D0 | sub_9000C9BC | OnExec (crea el objeto con `advE3Rom_resume(0x40C)`) |
| C910 / C944 | sub_9000C9FC / sub_9000CA30 | llaman a `fn_8012CA94` / `fn_8012CB70` con los descriptores da+0x3C80 y da+0x3B3C (carga/descarga de .one; la decomp tiene los nombres cruzados) **[D]** |
| C1CC | sub_9000C2B8 | modo 5 (entrada): `+0x2C=1, +0x60=6, +0x64=0 ('opt'), +0x68=7 ('audio')` |
| BF80 | sub_9000C06C | **modo 6: selección de hexágono** (hoy HLE `hle_fn_1_BF80`) |
| BE0C | sub_9000BEF8 | modo 7: Audio (Estéreo/Mono/Dolby) |
| BC98 | sub_9000BD84 | modo 8: Vibración ON/OFF |
| B9E8 | sub_9000BAD4 | modo 10: Idioma (voz → texto) |
| B828 | sub_9000B914 | modo 11: Anti parpadeo (otra película: `adv_deflicker.one`) |
| B734, B674, B1B4, B5DC, B518, B400 | sub_9000B820, B760, B2A0, B6C8, B604, B4EC | modos 12-17: ventanas de tarjeta (guardar al salir) |
| B03C | sub_9000B128 | `+0x70=t[i].a, +0x74=t[i].b, +0x34 = keys[t[i].a].frame` (keys de da+0x3AB4+8, fijo) **[V]** |
| B078 / B218 | sub_9000B164 / sub_9000B304 | ventanas de mensaje |

### Máquina de estados (EasySelect `fn_800A8290`, game/easySelect.cpp:460) **[V]**

- Modo 1: al entrar, frame = keys[+0x64].frame; cada tick +1; al llegar a keys[+0x68].frame → modo +0x60.
- Modo 2: sale (destino +0x40/+0x44 según +0x48). Modo 3: fundido. Modo 4: ayuda (callback de
  0x80303EC8 crea la ventana con id +0x58; al cerrar vuelve a +0x54 → **vuelve a llamar a SetMode**).
- Siempre: slot9 (Exec) y luego `fn_8012CEF0(anim, frame)`.

Flujo de Opciones: 5 (entrada) → 1 ('opt'→'audio', 19 kf) → 6 (selección).
Desde 6 (`fn_1_BF80`, decomp adv_challenge.cpp:2128) **[V]**:
- `fn_800A8120` (bucle: frame+1; si > keys[+0x74].frame → keys[+0x70].frame).
- `id = fn_1_11AA8(+0x2CC, 2, 3, -1)`; si cambia: SE 0xE007, +0x94 = id, `fn_1_B03C(ro+0xF48, id)`.
- Botón (`fn_800A9398(0x80303EC8,-1)`): 3 ayuda → `fn_800A8174(obj, ro+0x1018[id])`; 1 atrás →
  `fn_80116B68(0x803E774C)` ∈ [0,0x63) ? modo 12 (¿guardar?) : +0x48=1, modo 2; 2 decidir (SE 0xE008):
  - id 0,1,3: modo 1, +0x60 = id+7 (7/8/10), +0x6C = 1, segmento = ro+0xF70[id].
  - id 2: modo 1, +0x60 = 2, claves 0x22/0x23 ('file2'→'file2ed', salida animada), +0x44 = 8 (pantalla de archivos).
  - id 4: modo 1, +0x60 = 0xB, claves 0x22/0x23.
  - id 5 (no existe en la rejilla original): como atrás.
- Sonidos: `fn_800B52E8(*0x8042C388, se, 0, 0)`: 0xE007 cursor, 0xE008 decidir, 0xE009 atrás **[V]**.

## 2. Los hexágonos: escena de OPTION.ANM

`adv_option.one` existe por idioma (E/F/G/I/J/K/S), con `ADV_OPTION.TXD` (44 texturas, C4 casi todas)
y `OPTION.ANM` (159 858 B). **Los keyframes son idénticos en todos los idiomas**; solo cambian los
`path` (anchos) de las formas de los títulos (p. ej. E option_037 x[-91..145], S x[-91..181]) **[V]**.

Cabecera Maestro (chunk 0x1B1): `0, 0, -0.0, 640.0, 480.0`, luego 40 etiquetas `{u32 len, char[len]
(sin alinear), u32 tipo, u32 valor}`; tipo 2 = etiqueta de keyframe, tipo 1 = de objeto (`/`, `//`).
Por eso todo lo que sigue va a offset ≡ 2 mod 4 **[V]**. Coordenadas de escena: 640×480, x a la derecha,
**y negativa hacia abajo** **[V]**.

Escena (chunk 0x1A5) **[V]**: raíz `{flag 1, tipo 1 (escena), prof 0x29A, mult[4], off[4], matriz
(chunk 0xD + struct 0x34)}` + `{3, 0x2D objetos de primer nivel, 0x25 formas}`; luego la biblioteca de
37 formas (`{1, nNodos}` + por nodo `{4, 1, path 0x1A1, brush 0x1A2 con chunk textura 6 (nombre), ext 3}`;
46 nodos); luego los 45 objetos de primer nivel. Registro de objeto: `{flag, tipo (1 escena / 2 forma),
prof, mult[4], off[4], matriz}` + `n hijos` (escena) o `índice de forma` (forma). Casi todos son una
escena envoltorio con una forma dentro (la forma lleva el tamaño en su `path`, la escena recibe la
posición de los keyframes). **Los keyframes indexan los 45 objetos de primer nivel (T0..T44).**

### Objetos (T = índice en los keyframes) **[V]**

| T | Textura (tamaño) | Qué es | Pos. final (x,y) | Prof. |
|---|---|---|---|---|
| 0 | option_001 483×48 | banda amarilla | (249.4,-54.6) | 39 |
| 1 | option_004 | rótulo "OPTIONS" | (115,-57) | 43 |
| 2 | option_007 140×150 | hexágono Audio | (304.8,-186) | 34 |
| 3 | option_010 52×76 | icono altavoz | (304.8,-186) | 36 |
| 4 | option_007 | hexágono Anti parpadeo | (506.1,-300) | 1 |
| 5 | option_013 80×64 | icono TV con Sonic | (506.1,-300) | 3 |
| 6 | option_007 | hexágono Vibración | (439,-186) | 28 |
| 7 | option_016 82×24 | líneas de vibración | (439,-157) | 30 |
| 8 | option_019 66×84 | mano | (436,-192) | 32 |
| 9 | option_007 | hexágono Datos de partida | (236.1,-300) | 14 |
| 10 | option_022 74×64 | libro | (236.1,-297) | 24 |
| 11 | option_025 35×41 | lápiz | (229.9,-276.5) | 26 |
| 12 | option_007 | hexágono Idioma | (371,-300) | 5 |
| 13 | option_028 78×66 (C8) | silueta Sonic | (364,-307) | 10 |
| 14 | option_031 86×42 | bocadillo (escala 0.5) | (375,-270) | 12 |
| 15 | option_034 140×150 | **hexágono resaltado (crema), uno para todos** | se mueve al elegido | la del oculto |
| 16-19 | option_037/040/043/046 | títulos Audio Setting / Rumble Setting / Game Data / Language Setting | (141,-131) (118,-132) (129,-131) (118,-132) | 41 |
| 20-23 | option_049 8×8 | puntos "…" del bocadillo | (348/364/381/397,-261) | 14-20 |
| 24, 26 | option_052 / option_057 80×64 | TV con rayas (parpadeo) | (506.1,-300) | 3 |
| 25 | option_055 | título "Anti Flicker" (path absoluto) | (0,0) | 41 |
| 27-44 | option_060…100 | listas de los submenús (Estéreo/Mono/Dolby, ON/OFF, idiomas, flecha option_066) | — | — |

Son **5 hexágonos** (ids 0 Audio, 1 Vibración, 2 Datos de partida, 3 Idioma, 4 **Anti parpadeo**; el
5.º no es "Películas": su icono es una TV y su título "Anti Flicker", etiqueta `mon`). La cuenta está
fijada **en los datos** (objetos y keyframes del ANM, tablas de .rodata) y en el código solo por la
rejilla (`fn_1_11AA8(…,2,3)`) y los `case` de BF80 **[V]**. Cada hexágono = escena con `option_007`
+ 1-2 iconos encima (mismo centro, profundidad +2/+4). No hay sombra aparte: la sombra va dentro de
la textura 140×150. No hay "relleno" separado: el resaltado es cambiar `option_007` por `option_034`.

Visibilidad/profundidad: campo `v = (visible, profundidad)` del keyframe; mayor profundidad = delante
(icono 36 sobre hexágono 34, título 43 sobre banda 39) **[D]**.

### Formato de keyframe (chunk 0x1B0, 60 fps, t = (k+1)/60) **[V]**

`{ver, 0, nUpdates}` + updates `{u32 flags, u32 T}` + carga: flag 1 matriz (chunk 0xD, 12+0x40 B:
right, up, at, pos, flags; rotación 2D = right(c,s), up(-s,c)); flag 2 4 floats (offset de color, 0);
flag 4 4 floats (multiplicador, 1); flag 8 `(visible, profundidad)`; al final f32 t. Ver `kf3.py`.
Tras la escena hay una lista de "cels" `{0, mensaje, etiqueta, keyframe}` (solo keyframes con etiqueta
o mensaje) y mensajes de 16 B; detrás de la animación principal, 28 animaciones mini (0x1A9 con 1 kf).
No parecen usarse con EasySelect (el cabezal lo mueve el código) **[D]**.

## 3. Animaciones (OPTION.ANM, 285 keyframes) **[V]**

Etiquetas (kf): `opt` 0, `audio` 19 / `audioed` 48, `vib` 50 / `vibed` 79, `file` 81 / `fileed` 110,
`lang` 112 / `langed` 141, `mon` 143 / `moned` 173, `audio2` 175, `audio21..24` 187-190, `vib2` 192,
`vib21..23` 204-206, `lang2` 208, `lang21..29` 220-228, `file2` 229 / `file2ed` 248, `audio2ed` 249 /
`audio2eded` 260, `vib2ed` 261 / `vib2eded` 272, `lang2ed` 273 / `lang2eded` 284.

Lista de claves en RAM: modelo da+0x3AB4 = `{3, 0x26 claves, keys → da+0x3984}`, clave `{char*, f32
frame}`; `sub_8012D080` pone frame = kf de la etiqueta + 1 al cargar (ver menu_principal_extra.md).
Índices de clave: 0 opt, 1 vib, 2 vibed, 3 file, 4 fileed, 5 mon, 6 moned, 7 audio, 8 audioed,
9 audio2, 10-13 audio21-24, 14 audio2ed, 15 audio2eded, 16 vib2, 17-19 vib21-23, 20 lang, 21 langed,
22 lang2, 23-31 lang21-29, 32 lang2ed, 33 lang2eded, 34 file2, 35 file2ed, 36 vib2ed, 37 vib2eded.

Tablas en .rodata (pares `{clave a, clave b}`) **[V]**:

| Tabla | Uso | Contenido |
|---|---|---|
| ro+0xF48 | bucle de selección por id (B03C) | 0:(7,8) audio · 1:(1,2) vib · 2:(3,4) file · 3:(20,21) lang · 4:(5,6) mon |
| ro+0xF70 | transición al submenú (id 0,1,3) | (9,10) audio2→21 · (16,17) vib2→21 · (3,4) · (22,23) lang2→21 |
| ro+0xF90 / 0xFB0 / 0xFC8 / 0xFD8 | valor elegido en Audio / Vibración / voz / texto | claves de 1 kf (audio21-24, vib21-23, lang21-22, lang23-29) |
| ro+0x1018 | id de mensaje de ayuda por hexágono | 0x187, 0x188, 0x189, 0x18B, 0x18C (ro+0x102C ya es otro dato: 0.0f) |

Detrás de F48 está F70: **no se puede alargar en sitio**.

- **Entrada** (kf 0-18, 'opt'→'audio'): kf 0 oculta T2..T44. Banda T0 de x -256.6 a 249.4 (+56.2/kf,
  kf 0-9) con rebote 231→240→249 (kf 10-12); "OPTIONS" T1 de -402 a 115 igual. Cada hexágono con sus
  iconos entra desde la izquierda, escalonado: Audio kf 4-13 (-252→304.8), Anti parpadeo kf 6-19,
  Vibración kf 6-15 (-6→439), Datos kf 8-17 (-96→236.1), Idioma kf 10-19 (-76→371). Perfil: 3-4 pasos
  lineales grandes (~86-108 px/kf) y luego frenada (~20-25 px/kf). Sin escala ni giro.
- **Seleccionado** (bucle de ~30 kf, se repite): kf de entrada oculta el `option_007` del elegido y pone
  T15 (`option_034`, crema) en su sitio y profundidad; el título va en el kf anterior a la etiqueta.
  Icono: Audio = altavoz escala 1.0→1.2 (kf 20-33, +1/70) →1.0 (kf 34-48); Vibración = sacudida de la
  mano (±4 px) y líneas a 0.9-1.0 (kf 51-60) y quieto hasta 78; Datos = lápiz escribiendo (giro hasta
  30°, kf 82-110); Idioma = bocadillo 0.5→1.0 (kf 113-116), puntos T20..T23 uno cada 5 kf, se ocultan
  (kf 137) y vuelve a 0.5; Anti parpadeo = la TV alterna option_013 ↔ option_052 ↔ option_057 cada 8 kf.
  No hay zoom del hexágono ni brillo: solo el cambio de textura y el icono.
- **Salida del segmento** (`*ed`+1: kf 49, 80, 111, 142, 174): restaura el hexágono normal, oculta T15,
  cambia el título al del siguiente segmento. Los segmentos van encadenados y cada uno deja la escena
  "neutra" para el siguiente.
- **Submenús** (`audio2`, `vib2`, `lang2`, 12 kf): los demás hexágonos salen por la izquierda
  (~74 px/kf) y el elegido se encoge a cabecera (p. ej. Audio a (123,-158)); `*2ed` (12 kf) los trae
  de vuelta. **Salida a Datos de partida** `file2` (19 kf): entrada al revés (banda y todo hacia la
  izquierda); kf 229 es una foto completa que reasigna objetos a otros sitios.
- Mover el cursor = saltar a otro segmento; el estado = keyframes 0..índice acumulados (la búsqueda
  reinicia y reaplica; ver `fn_8012C9D4`), así que saltar atrás es correcto y saltar adelante pasa por
  todos los `*ed` intermedios **[D: por los datos y la decomp de fn_8012C9D4]**.

## 4. Cursor, rejilla, fn_1_BF80 original

- `fn_1_11AA8(cursor, col, rowlen, port)` = `sub_90011B94` (adv_bg.cpp:428) **[V]**: índice 0..col-1 fila
  de arriba, col..col+rowlen-1 fila de abajo. Arriba: `index -= col; while(index >= col) index--`;
  abajo: `index += col; while(index < col) index++`; izquierda bloqueada en 0 y col; derecha en col-1 y
  col+rowlen-1; luego `fn_1_11A38` (clamp/wrap) y devuelve `arr[index]` (el id, no el índice).
  Con (2,3): Audio↔Datos, Vibración↔Idioma, Anti parpadeo↑ → Vibración.
  **Con (3,3) funciona tal cual** (comprobado a mano): fila de arriba 0..2, abajo 3..5.
- Ayudantes: `fn_1_119E0` sub_90011ACC (index por id), `fn_1_120C4` sub_900121B0 (añade id),
  `fn_1_120B4` sub_900121A0 (vacía), `fn_1_12124` sub_90012210 (reset+wrap 0), `fn_1_11A38` sub_90011B24.
- Pad: `fn_800A92E0(0x80303EC8, máscara, puerto)` (1 izq, 2 der, 4 abajo, 8 arriba);
  `fn_800A9398(0x80303EC8, -1)` → 1 atrás, 2 decidir, 3 ayuda.
- No hay objeto "cursor" dibujado: el cursor es el T15 crema que mueve cada segmento.

## 5. Textos

- Título del hexágono: **texturas por idioma** en `advertise/<L>/adv_option.one` (option_037, 040, 043,
  046, 055; "OPTIONS" option_004), mostradas por keyframes (T16-T19, T25) **[V]**.
- No hay línea de descripción inferior en el ANM. La ayuda es la ventana de EasySelect (modo 4,
  botón ayuda) con mensajes 0x187-0x18C (ro+0x1018) **[V]**, texto de fuente (tablas de mensajes
  `fn_8012ECA8(banco,id)` → `lbl_8042C770`) **[D: la ventana la crea el callback de 0x80303EC8]**.
  La barra de botones de abajo no está en OPTION.ANM (la pinta otro objeto común de los menús) **[D]**.

## 6. Receta: 6.º hexágono NATIVO (Ajustes PC)

Idea: que el juego cargue un `OPTION.ANM`/`ADV_OPTION.TXD` ampliados (generados al arrancar desde el
disco del jugador, nada empaquetado) y que su EasySelect lo maneje con un id 5.

### 6.1 Datos (parche del .one por idioma, en memoria)

1. **TXD**: añadir 2 texturas nativas GC (copiar el chunk de `option_013` y cambiar nombre, tamaño,
   formato y texels): `option_pc0` (icono, quad 80×64; puede ir a 2× o 4× de resolución: el tamaño en
   pantalla lo da el `path`, no la textura) y `option_pc1` (título "PC Settings"/"Ajustes PC" del idioma,
   ya se genera en `GameTitle`). Subir el contador de texturas del TXD.
2. **Escena** (chunk 0x1A5): raíz `0x2D→0x30` objetos, `0x25→0x27` formas.
   - Forma 37: 1 nodo, path rectángulo x[-40..40] y[-32..32] (copiar el de forma 4), brush → `option_pc0`.
   - Forma 38: 1 nodo, path como el título de Audio de ese idioma (x desde -91), brush → `option_pc1`.
   - Objetos nuevos **al final** (no mueven los índices 0..44): T45 = escena{forma 2 (`option_007`,
     compartida, como hacen los 5)}, T46 = escena{forma 37}, T47 = escena{forma 38}.
3. **Diseño 3+3** (lo que hoy hace gxcore con `kOptLayoutDx` = −0.10 NDC = **−32 px** en 640):
   sumar −32 a x en todas las matrices de T2..T15, T20..T24, T26 en los 285 kf. Quedan arriba Audio
   272.8, Vibración 407, **PC 541.9**; abajo 204.1, 339, 474.1 (y −186/−300). Sin el desplazamiento el
   PC en 573.9 se sale 4 px por la derecha. (Alternativa sin tocar nada: arriba a la izquierda,
   x 170.3; queda debajo del título.)
4. **Keyframes**:
   - kf 0: `T45..T47 v(0,…)`.
   - Entrada: pista de Vibración (T6) +134.9 x, desfasada 2 kf (kf 8-17) para T45 y T46; prof. 33 / 35
     (libres: 27, 29, 31, 33, 35, 37, 40, 42).
   - Submenús y salida (`audio2`, `vib2`, `lang2`, `file2`, `*2ed`): misma pista que el vecino de
     Vibración + 134.9, y `v0` en el mismo kf que lo oculta.
   - **Segmento nuevo al final** (no desplaza los índices de los kf existentes, ni cels ni mensajes):
     kf 285 = **foto completa** de los 48 objetos (flags 15: estado final de la entrada con T45 oculto,
     T15 en (541.9,-186) prof. 33, T47 visible en (141,-131), resto de títulos y submenús ocultos),
     porque al saltar adelante desde cualquier segmento se aplican antes los kf de submenús 175-284;
     kf 286..N: animación del icono T46 (giro con matriz, p. ej. 12°/kf, o el pulso 1.0→1.2→1.0 de Audio).
   - Etiquetas nuevas tipo 2 `pc` = 285 y `pced` = N; cel `{0,-1,etq,kf}` para cada una por coherencia
     **[D]**. Subir nº de keyframes del chunk 0x1A9 y los tamaños de 0x1B0/0x1A9/0x1A5/0x1B1 **sumando
     solo los deltas** (el escritor RW cuenta raro: p. ej. el path 0x94 incluye su cabecera).
5. **Claves en RAM**: tras enlazar el REL y antes de cargar el .one, copiar las 38 claves de da+0x3984 a
   memoria guest propia + `{"pc",0}`, `{"pced",0}` (índices 38, 39) y escribir da+0x3AB4+4 = 40,
   +8 = puntero nuevo (`sub_8012D080` rellena los frames por nombre; B03C y EasySelect leen +8).

### 6.2 Código (hooks)

| Dónde | Qué |
|---|---|
| carga del .one | servir el .one parcheado (PRS: basta un codificador de solo literales) por la capa DVD de aurora (`aurora_dvd_overlay_callbacks/files`, existe y no se usa) o envolviendo `ONEFILE::OneFileLoadMaestro` 0x800BBCF4 (lee TXD y luego `FindChunk 0x1B1` → `sub_80203B74`) **[D]** |
| `sub_9000C6F4` (Create), después | rejilla +0x2CC = ids [0,1,5,2,3,4], count +0x34C = 6, wrap 0, `sub_90011ACC(+0x2CC, +0x94)` |
| `fn_1_BF80` (ya HLE) | igual que el original pero `sub_90011B94(grid, 3, 3, -1)`; `B03C` con tabla propia de 6 pares en memoria guest (F48 + (38,39)); id 5 + decidir → `aurora_pcmenu_request_open()` (sin modo 1 o con un segmento propio); ayuda con id 5 → no llamar a `fn_800A8174` con ro+0x1018[5] (leería 0 → mensaje 0) |
| `sub_9000C2DC` (SetMode) caso 6 | si +0x94 == 5 usar la tabla propia: el original hace `B03C(ro+0xF48, 5)` = par (9,10) → bucle de `audio2`. Pasa al volver de la ayuda (modo 4 → SetMode(6)) |

### 6.3 Qué sobra de la maqueta actual

- gxcore: roles `kOptHexBottom/kOptHexTopFirst/kOptHex/kOptIcon/kOptTitle`, `kOptLayoutDx`, el
  hexágono PC duplicado (`observer(pc)`), `opt_spin` del icono, el cambio de título (slot 1), los slots
  0/1 de `set_opt_texture*` y `g_opt_pc_selected`/`g_opt_alive_frame` para Opciones.
- options_hex.cpp: `g_pc`, el cursor del juego "aparcado" en Vibración, `Dir`/movimiento propio,
  `SetOption`; queda solo el HLE de BF80 simplificado, `Back`, el puente de sonidos del menú PC y la
  generación del arte (que pasa a escribir texturas GC dentro del TXD en vez de slots de gxcore).
- Independiente y conservable: el "levantar 1 texel" de los títulos de 36 de alto (arreglo estético
  de los títulos del juego, no de la maqueta).

### 6.4 Riesgos

- Formato Rt2d: cualquier tamaño de chunk incoherente rompe la lectura; validar con un parser propio
  (re-leer el ANM parcheado con `scene.py`/`kf3.py`) antes de servirlo.
- 7 idiomas: un parche por .one (anchos de título distintos; los keyframes son los mismos).
- El estado se reconstruye reaplicando kf desde 0: el segmento al final (kf ≥ 285) cuesta más por
  frame; la foto completa evita depender de lo que dejan los submenús.
- Mensajes/cels de Maestro: si el juego los procesara, el segmento nuevo necesitaría los suyos **[D]**.
- Packs HD: las texturas nuevas tendrán su propio hash; el título HD puede ir ya a 4× en el TXD.
- Guardar al salir (modo 12) solo mira los valores del juego: no le afecta el id 5.
- El cursor con id 5 no debe llegar a otros modos (Create con +0x94 = 2/0; nunca guardar 5).
