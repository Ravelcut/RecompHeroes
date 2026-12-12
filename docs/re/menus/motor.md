# Motor de menús advertiseD: Rt2dMaestro, recursos, ciclo de vida y receta nativa

Ámbito: motor GENERAL (transversal) de los menús 2D del REL `advertiseD` (GameCube USA G9SE8P).
Pantallas concretas en los documentos hermanos:
`menu_principal_extra.md` (MAIN.ANM, ranuras de animación), `opciones_hexagonos.md` (OPTION.ANM),
`submenus_transiciones.md` (registro de pantallas, EasySelect, modos), `ventanas_listas_texto.md` (ADV_WINDOW, .utx, fuente).

Marcas: **[V]** verificado (código PPC leído o dato comprobado con el parser contra el fichero real);
**[D]** deducido (nombre RW por analogía, papel inferido del contexto). Sin marca = resumen de lo anterior.

Convenciones:
- decomp `fn_1_X` (REL) = recomp `sub_(0x900000EC+X)`; envoltorio → `sub_X_orig` es el cuerpo original.
- REL en tiempo de ejecución: `g_rel_sec[1][2]` .text, `[5]` .rodata, `[6]` .data, `[7]` .bss. En este
  documento `data+X` = `.data` (sección 6 del fichero REL, offset 0x17128, tamaño 0x8593) **[V]**.
- Scripts (solo lectura de disco) en `tools/re_menus/` — `maestro.py`
  (parser completo), `tree.py` (jerarquía), `tl.py` (línea de tiempo), `allanm.py` (todas las .ANM),
  `relr.py` (secciones + relocs del REL), `onels.py` (lector .one + PRS).

---

## 0. Veredicto en 10 líneas

1. Los menús advertise NO son código de dibujo: son **películas Flash convertidas a RenderWare Rt2d**
   (`Rt2dMaestro` + `Rt2dScene` + `Rt2dAnim`), ficheros `.ANM` dentro de `.one`, con texturas en un `.TXD`.
2. El código del REL solo **mueve el cabezal** (índice de fotograma) entre claves con nombre (etiquetas
   FRAME: `opt`, `opted`, …) y escucha el mando; el Maestro aplica los keyframes y dibuja **[V]**.
3. Cada tick el juego hace `reset` + "reproducir N fotogramas" desde el 0 (deltas) **[V]**.
4. El formato completo está descifrado: `maestro.py` consume las **60 .ANM 2D de advertise byte a byte
   hasta el final exacto** (incluidas MAIN.ANM y OPTION.ANM) **[V]**.
5. Vía 100 % nativa viable: **reescribir el stream de MAIN.ANM en memoria** justo después de
   descomprimirlo y antes de `Rt2dMaestroStreamRead` (añadir rep + objeto(s) al final + pistas de
   keyframes + fotogramas/etiquetas nuevos), y **añadir la textura al diccionario actual** antes de ese
   parseo. El juego la crea, anima y dibuja con su propio motor. Detalle en §11.

---

## 1. Capas (de arriba abajo)

| Capa | Quién | Dónde |
|---|---|---|
| Árbol de tareas | `TObject` (Task.cpp) | DOL 0x80016514–0x800189A4 |
| Anfitrión de pantallas | `EasySelect` global `0x80303EC8` + registro de pantallas | easySelect.cpp, REL data+0x2A68 |
| Pantalla | `ADV_MAINMENU`, `ADV_OPTION`… (`EasySelect` + campos) | REL advertiseD |
| Modelo | registro 0x68 (ANM + etiquetas + MTM) y descriptor de carga | REL .data, cargador DOL 0x8012D080 |
| Película | `Rt2dMaestro` (etiquetas, botones, mensajes, animaciones) | DOL 0x80200000–0x80205xxx |
| Escena | `Rt2dScene`/`Rt2dObject` (shape, pick region, object string) | DOL 0x80169xxx–0x80175xxx |
| Geometría | shape → `RpGeometry`/`RpAtomic` con brush (color/UV/textura) | DOL 0x80150xxx, 0x8016Axxx |
| Extras Im2D | `adv_draw.cpp` (cajas, ventanas 9-slice, fundidos) | REL (fn_1_13xxx–146xx) |

---

## 2. Ciclo de vida de un objeto ADV_*

### 2.1 TObject (base de todo) **[V]** (`sonicheroes/src/game/Task.cpp`)

Campos: `+0 kind[4]`, `+4 u16 flags`, `+8 prev`, `+0xC next`, `+0x10 parent`, `+0x14 child`,
`+0x18 vtable`, `+0x1C/+0x1E/+0x20/+0x24 u16` (field1E = 40 en ctor).
- Ctor `0x80018818 TObject(parent)`: se engancha como **último hijo** del padre (lista circular por `prev`).
- `flags`: bit0 = matar (se borra en el próximo `ExecChild`, salvo bit 0x20), bit1 = borrar hijos y
  re-Exec, bit2/bit3 = pausado (no Exec), bit 0x10 = oculto (no Disp/TDisp).
- Recorridos: `ExecChild` (Exec + hijos), `DispChild`/`TDispChild`/`PDispChild`/`ImmAftSetRasterChild`.
- `Kill()` = `flags |= 1`.
- Vtable (CodeWarrior: [0] RTTI, [1] 0): [2] dtor, [3] Exec, [4] Disp, [5] TDisp, [6] PDisp,
  [7] ImmAftSetRaster, [8] Debug, [9] Error `0x80017854`, [10] Render.

### 2.2 EasySelect (`game/easySelect.cpp`, vtable base `0x80253124`) **[V]**

Añade [11] `changeMode` (vtable+0x2C), [12] `modeExec` (vtable+0x30) y más ranuras propias.
Campos clave: `+0x28` modo actual, `+0x2C` modo pedido, `+0x30` siguiente, `+0x34 f32` cabezal,
`+0x38` → registro de modelo 0x68, `+0x60` modo tras animación, `+0x64/+0x68` clave inicio/fin,
`+0x70/+0x74` claves de bucle, `+0x78` temporizador, `+0x7C` alfa.
- `Exec 0x800A8290`: si cambia el modo llama a `changeMode`; modo 1 = reproducir de `keys[+0x64]`
  a `keys[+0x68]` y pasar a `+0x60`; 2 = matar; 3 = fundido de salida; 4 = callback. Luego `modeExec`
  y **`fn_8012CEF0(modelo, cabezal)`** (aplica la película).
- `Disp 0x800A8264` → `fn_8012CC20` (render del Maestro).
- `0x800A80E0(self, rangos, i)`: cabezal = `keys[rango[i]]`, `+0x70/+0x74` = bucle.
- `0x800A8120`: cabezal += 1 con bucle `[keys[+0x70], keys[+0x74]]`.
- Detalle de modos y anfitrión `0x80303EC8`: ver `submenus_transiciones.md`.

### 2.3 ADV_MAINMENU (REL) **[V]**

- Tamaño 0x3C0; creación = `advE3Rom_resume(0x3C0)` (operator new) + ctor `fn_1_4E9C`.
- Nombre de clase en data+0x10C4 `"ADV_MAINMENU"`, puntero a él en data+0x10D4.
- **Vtable data+0x10D8** (relocs leídas):

| Ranura | data+ | Destino |
|---|---|---|
| [2] dtor | 10E0 | `sub_90004F04` (fn_1_4E18) |
| [3] Exec | 10E4 | DOL `0x800A8290` (EasySelect) |
| [4] Disp | 10E8 | DOL `0x800A8264` (EasySelect) |
| [5]–[8] | 10EC–10F8 | `sub_90000BB0/BB4/BB8/BBC` (vacías del REL) |
| [9] Error | 10FC | DOL `0x80017854` |
| [10] Render | 1100 | `sub_90000BC0` |
| [11] changeMode (+0x2C) | 1104 | `sub_90004B70` (fn_1_4A84) |
| [12] modeExec (+0x30) | 1108 | `sub_90004E3C` (fn_1_4D50) — gancho actual de `main_menu_exit.cpp` |
| [13]–[20] | 110C–112C | fn_1_4D38 (×4), fn_1_4BD4, fn_1_4AD8, fn_1_4B24, fn_1_4B70, fn_1_4B7C (papel **[D]**) |

- Registro de pantallas data+0x2A68 (entradas 0x18 `{id, 4, 1, f0, f1, f2}`, fin id −1) **[V]**:
  id 4 (menú principal) → `fn_1_53D8 / fn_1_52EC / fn_1_532C` (búsqueda de texturas, carga, liberación **[D]**).
- Prólogo del REL `sub_9000894C` → constructores estáticos + `sub_800421B4` + `sub_9000882C`
  (inicializa el anfitrión `0x80303EC8`, carga la fuente Rt2d `"adv_num24"` data+0x29F8 con
  `sub_8016E810/868` **[D]**, registra las tablas data+0x2A08/2A68/2BB8).

---

## 3. Recursos: `.one`, `.TXD`, `.ANM`

### 3.1 Contenedor `.one` **[V]**
`{u32 0, u32 tamañoTotal, u32 ver}` + `{u32 1, u32 tamTablaNombres, u32 ver}` + tabla de nombres de 64 B
(índice = posición) + secuencia de **chunks RW** `{u32 id = índice de nombre, u32 tamaño, u32 ver}` cuyo cuerpo
está comprimido PRS. Descompresor: `sub_800D52AC` = HLE `Expand2(src, dst)` → tamaño descomprimido.

`E/adv_mainmenu.one`: nombre 2 = `ADV_MAINMENU.TXD` (834232 B), nombre 3 = `MAIN.ANM` (176059 = 0x2AFBB B).
La ruta es `./advertise/%s/adv_mainmenu.one` (data+0xE5C, `%s` = carpeta de idioma E/F/G/I/J/K/S).

### 3.2 Inventario `.ANM` 2D (todas Maestro, parseo exacto) **[V]**

| .one | ANM (etiquetas / reps / hijos raíz / anims / fotogramas raíz / botones / mensajes) |
|---|---|
| E/adv_mainmenu | MAIN 74/29/35/29/841/10/272 |
| E/adv_option | OPTION 40/37/45/29/285/0/347 |
| E/adv_audio | AUDIO_B 158/55/107/411/1339; AUDIO_Y 154/15/32/18/1339 (15 botones); AUDIO_PLAY, AUDIO_PLAY_BGM, AUDIO_B_WAKU |
| adv_audio (común) | AUDIO_J 55/17/23/21/353; MUSIC 50/49/49/1/49 |
| E/adv_2p | MD_STG_SEL 247/63/70/71/2603; TITLE 248/8/8/8/2603; TEAM_BAR1P/2P; TITLE2 |
| E/adv_story | STAGE_SEL 415/44/59/45/3046 (5 object strings); TITLE |
| E/adv_challenge | S_STG_SEL (1 object string), ARROW, EMB_LEFT/RIGHT, EME, TITLE |
| E/adv_fileselect | OPT_FILE (35 object strings, fuente `adv_num24`), WIN1, WIN2 |
| E/adv_cg(_us) | CG, CGTEAM_C/D/L/OP/R/S, IMAGE |
| E/adv_bar, adv_help, adv_save | BAR, HELP, AUTOSAVE |
| adv_bg | BG (5226 fotogramas), BG2, MAIN_CIRCLE |
| E/adv_title(_us), adv_title | TITLE, E3SEGALOGO |
| E/adv_cong, adv_deflicker, adv_ganma, adv_pal, adv_progressive | CONG, ON_OF, SLIDER, PAL, PROGRESSIVE… |

No son Maestro (otro formato RW, fuera de ámbito): `adv_pl_*`/`adv_player`/`as_emblem`/`adv_chao`
(.ANM de esqueletos 3D con .DFF) y las .ANM E3 de `adv_e3rom`/`adv_title` común (versión antigua).
`adv_window.one` y `adv_ending_*` solo traen TXD (los dibuja código Im2D o vídeo).

---

## 4. Formato del stream Rt2dMaestro (tal como lo lee el juego)

Stream **little-endian** (RW convierte con `RwMemNative32` `0x80193270`). Chunks RW 3.5, versión `0x1400FFFF`.
IDs: `0x1B1` MAESTRO, `0x1A5` 2DSCENE, `0x1A1` PATH, `0x1A2` BRUSH, `0x1A9` 2DANIM, `0x1B0` KEYFRAME,
`0x0D` MATRIX, `0x06` TEXTURE, `0x02` STRING, `0x16` TXD.
**Los tamaños de chunk no delimitan los datos reales** (p. ej. 2DSCENE dice 0x7394): el lector es secuencial
y se guía por contadores **[V]**.

Lector: `sub_80203B74 Rt2dMaestroStreamRead(maestro|NULL, stream)` **[V]**, en este orden:

### 4.1 Cabecera **[V]**
`chunk 0x1B1` · `u32 versión (0)` · `f32 bbox[4]` → maestro+0x48 (MAIN: 0, −0, 640, 480).

### 4.2 Etiquetas (`sub_80202464`) **[V]**
`u32 n` + n × `{u32 lenNombre (con NUL), char nombre[len], u32 tipo, i32 valor}`.
Tipos: **1 = ANIM** (valor = índice de anim; nombres `/`, `//`, `///`), **2 = FRAME** (valor = índice de
fotograma de la anim raíz), **3 = BUTTON** (valor = índice de botón; `RWnn`).
Memoria: `RwSList` en maestro+0xC de 0x10 B `{tipo, idxNombre → tabla de cadenas maestro+0x1C, entidad, userData}`.
MAIN.ANM: 74 = 61 FRAME + 10 BUTTON + 3 ANIM. Las 61 FRAME coinciden 1:1 con la tabla del REL (§6.2).

### 4.3 Escena (`sub_80204308`) **[V]**
`i32 hayEscena (>0)` · `chunk 0x1A5` · `Rt2dSceneStreamRead sub_80174308` → maestro+0x24. Ver §5.

### 4.4 Botones (`sub_802027F0`) **[V]**
`i32 n, i32 ?, i32 nTrans` + n × `{i32 etiqueta, i32 objeto, u32 estado, i32 trans[nTrans]}` (trans =
índices de listas de mensajes, −1 = nada). Memoria 0x90 por botón en maestro+0x10.
MAIN: cabecera (10, 4, 32); botón 9 = etiqueta 67 `RW95`, objeto 34, estado 0x10FF, trans 85..89.
El juego navega con mando: las regiones de botón no intervienen en la lógica del REL **[D]**.

### 4.5 Listas de mensajes **[V]**
`sub_80203068`: `i32 n` + n × `i32 primerMensaje` → maestro+0x18 (MAIN: 92).
`sub_80203208`: `i32 n` + n × `{i32 tipo, i32 anim (−1 = actual), i32 p1, i32 p2}` → maestro+0x14
(MAIN: 272). Cada lista termina en tipo 0. Tabla de lectura por tipo `0x80298DF8` (paso 0xC): sin datos extra.
Tipos vistos: 0 fin, 1 PLAY, 5 GOTOFRAME (p1 = fotograma), 12 TELLTARGET (p2 = anim destino) **[D nombres RW]**.
Ejemplos MAIN: lista 90 (fotograma 825 `opteded`) = GOTOFRAME 785 + PLAY (el bucle del cursor);
lista 91 (840) = GOTOFRAME 0 + PLAY; lista 84 (776) = TELLTARGET 20 / GOTOFRAME 0 / TELLTARGET 0.
El REL hace sus propios bucles (EasySelect `+0x70/+0x74`), así que estos mensajes son redundantes **[D]**.

### 4.6 Animaciones (`sub_80203E90`) **[V]**
`i32 nAnims`; memoria: lista en maestro+0x8, entradas 0x3C `{+0 flags(2), +4 Rt2dAnim, +0x20 props,
+0x30 cels, +0x34 animPadre, +0x38 posEnPadre}`. Por animación:
1. **Cels** (`sub_80205128`): `i32 n` + n × `{i32 etiqueta (−1), i32 fotograma, i32 nb, i32 botón[nb], i32 listaMensajes (−1)}`
   (0x10 B en memoria). MAIN anim 0: **841 cels = 1 por fotograma**; ej. cel 776 = (65 `opt`, 776, [], 84),
   785 = (66 `opted`, 785, [9], −1), 786 = (−1, 786, [9], −1), 825 = (68, 825, [9], 90).
2. `i32 animPadre`, `i32 posEnEscenaPadre` (anim 0: −1; las 28 anidadas: padre 0, pos = índice de hijo).
3. Cabecera de chunk 0x1A9 (12 B, `sub_80193968`).
4. `sub_8020472C` busca la escena de la anim; `sub_8020219C` crea `props` (una entrada por objeto).
5. **`Rt2dAnimStreamRead sub_80200934`**: `u32 nFotogramas` + n × `{f32 tiempo, chunk 0x1B0, KeyFrameList}`.
   MAIN: tiempo = k/60 (fotograma 0 → 0.0, 840 → 14.0).

### 4.7 KeyFrameList (`sub_80201ABC` → `sub_80201528`) **[V]**
Cabecera `{u32 1, f32 (basura), u32 nItems}`; cada item `{u32 máscara, i32 objeto}` + cargas según máscara:

| Bit | Carga en stream | Memoria (paquete) | Copia en props (`sub_80201B10`) |
|---|---|---|---|
| 0x01 | chunk 0xD matriz RW (12 f32 + u32 tipo) | 0x40 | +0x08 flag, +0x0C matriz |
| 0x02 | f32[4] **offset de color** (suma, 0..255) | 0x10 | +0x4C flag, +0x50 |
| 0x04 | f32[4] **multiplicador de color** RGBA (alfa 0..1) | 0x10 | +0x60 flag, +0x64 |
| 0x08 | `{u32 visible, i32 profundidad}` | 0x10 | +0x74 flag, +0x78 |
| 0x10 | morph `{i32 src, i32 dst, f32 alfa, u32}` | 0x10 | +0x88 flag, +0x8C (src/dst → punteros vía `sub_80202274`) |

Memoria: items empaquetados `{máscara, objeto}` (16 B) + cargas, fin = máscara 0x20; `kfList+8` = búfer.
Las matrices son **absolutas** (MTM completa del objeto), no incrementales; cada fotograma lista solo los
objetos que cambian (semántica Flash). Fotograma 0 de MAIN oculta los 35 objetos con `show(0, −666)`.

---

## 5. Escena y objetos Rt2d

### 5.1 Objeto (stream, `sub_801731D4`) **[V]**
`u32 (1, ignorado)`, `u32 tipo`, `u32 profundidad`, `f32 colorMult[4]`, `f32 colorOffs[4]` (0x2C B) +
chunk 0xD matriz → MTM. Luego datos por tipo (`sub_801732C0`).

`Rt2dObject` en memoria (0x100, freelist `0x803EC968+0x1DC`, `sub_8017306C`):
`+0 tipo` (1 escena, 2 shape, 3 pick region, 4 object string), `+4 profundidad` (def. 0x29A),
`+8 flags` (bit0 sucio), `+0x0C MTM`, `+0x4C LTM`, `+0x8C colorMult`, `+0x9C colorOffs`, `+0xAC…` datos de tipo.

### 5.2 Escena (tipo 1, `sub_80173DF0`) **[V]**
`i32 nHijos`; **solo la escena raíz**: `i32 nReps` + nReps × ShapeRep (lista compartida); después
nHijos × (objeto + datos). Memoria: `+0xAC RwSList` de hijos (0x100), `+0xB0` nº, `+0xB4 RwSList {obj*, prof}`
ordenada por profundidad, `+0xB8`.
**Índice de objeto en keyframes = índice de hijo de la escena de la anim** (la raíz para anim 0).

### 5.3 Shape (tipo 2, `sub_80175720`) **[V]**
`u32 índiceRep` (en la lista compartida de la raíz). Memoria: `+0xAC rep` (refcount++), `+0xB0` colores
originales por material, `+0xB4 RpAtomic` (creado con `RwFrameCreate 0x8019E344`, `RpAtomicCreate 0x80150140`,
`SetFrame 0x80152220`, `SetGeometry 0x8015028C`).

### 5.4 ShapeRep (`sub_80174EFC`) **[V]**
`{u32 ver, u32 nNodos}` + por nodo: `u32 has` (bit 4) · `i32 flagNodo` · chunk PATH · chunk BRUSH.
Memoria `{nodos RwSList 0xC {flag, path, brush}, refcount, +8 RpGeometry}` (geometría por `sub_80174B0C`).

### 5.5 Path `0x1A1` (`sub_80171D84` → `sub_80171BFC`) **[V]**
`{u32 1, u32 nNodos, u32 flags (bit0 cerrado, bit2 = sigue otro path), f32 inset}` +
nNodos × `{u32 tipo (0 move, 1 line), f32 x, y, nx, ny, dist}`. Tarjetas MAIN: rectángulo 266×116 (±133, ±58).

### 5.6 Brush `0x1A2` (`sub_8016A930`) **[V]**
`u32 ver=1` · 4 × `{f32 rgba 0..255, f32 uv[2]}` (top, dtop, bottom, dbottom) · `u32 flag` · `f32 medioAncho` ·
`u32 tieneTex` · si tieneTex: chunk 6 RwTexture (**`RwTextureStreamRead 0x8019ADB4`: busca por nombre en el
TexDictionary ACTUAL**; rásteres no potencia de 2 → direccionamiento clamp `|0x3300`).
Memoria 0x70: `+0x00/+0x18/+0x30/+0x48` 4 vértices de color (0x18), `+0x60` RGBA caché, `+0x64` flag
(bit0 degradado, bit1 texturizado), `+0x68` textura, `+0x70` medioAncho.

### 5.7 Pick region (tipo 3) **[V]**: chunk PATH → +0xAC.

### 5.8 Object string (tipo 4, `sub_80172C20`) **[V]** (comprobado: OPT_FILE/STAGE_SEL/S_STG_SEL parsean exactos)
`u32 lenTexto` · `f32 altura` · `char texto[len+1]` · `u32 lenFuente` · `char fuente[len+1]` · chunk BRUSH.
Ej. OPT_FILE: `"20"`, 24.0, `"adv_num24"`. Fuente por nombre `sub_8016E924` → +0xBC; texto → +0xAC; brush +0xB0.
Es **texto vivo Rt2d** que el juego reescribe (cargador §6.1 paso 6 busca estos objetos por texto).

---

## 6. Carga en el juego

### 6.1 Cargador `sub_8012D080(desc, ficheroEnMemoria)` **[V]**
Descriptor (MAIN en data+0xE7C): `+0 formato ruta` (data+0xE5C), `+4 modelos` (data+0xDF4), `+8 nModelos (1)`,
`+0xC TXD*` (salida), **`+0x10 índice del TXD en el .one (2)`**, `+0x14 búfer TXD (0x300000)`.
Registro de modelo 0x68 (data+0xDF4): **`+0 índice del ANM en el .one (3)`**, `+4 nEtiquetas (61)`,
`+8 etiquetas` (data+0xC0C, `{char*, f32}`), `+0xC maestro*`, `+0x10 tiempo`, `+0x14 nPartes`, `+0x18 partes`,
`+0x1C/+0x20 desplazamiento x/y`, `+0x24 búfer ANM (0x300000)`, `+0x28 MTM` (0x40).
Pasos:
1. `ONEFILE` nuevo (`__nw 0x80057644(0x58)` + ctor `0x800BCC84`), `0x800BA7F8(one, datos, tam)`.
2. `malloc 0x80012994(+0x14)`; **`0x800BC580 OneFileLoadTextureDictionay(one, +0x10, búfer)`** → `+0xC`.
3. **`0x801A4C84 RwTexDictionarySetCurrent(txd)`**.
4. Por modelo: `malloc(+0x24)`; **`0x800BBCF4 OneFileLoadMaestro(one, +0, búfer)`** → `+0xC`; free;
   `0x800A8EC4` (encaja escena 640×480) y `0x800A8CB8` (ForAllAnimations → `0x8020139C(props,1)`).
5. Etiquetas: para i < +4: `0x802026B4 FindStringLabel(maestro, 2, nombre, &idx)` → **`f32 = entidad + 1`**.
6. Partes (+0x18, 0xC c/u): busca object strings por texto (`0x80173D74` ForAllChildren, `0x8017361C` IsScene,
   `0x80173630` IsObjectString, `0x80172A1C` GetText, `strcmp 0x801C3C04`).
7. Copia la MTM de la escena (`0x801733F4`) a `+0x28`.
El fichero se lee entero con `fn_8012CB70` (sprintf de la ruta con `lbl_8028A2A0[idioma]`, `0x800426E0`).

### 6.2 `OneFileLoadMaestro 0x800BBCF4(one, idFichero, dst)` **[V]**
1. `RwStreamOpen 0x80198000(MEMORY=3, READ=1, one+0x50)`; `RwStreamFindChunk 0x80192F38(s, idFichero)`;
   `0x80193968` cabecera; **`0x800D52AC Expand2(posición, dst)` → tamaño descomprimido**; cerrar `0x80197ED8`.
2. Si tamaño ≠ 0: `RwStreamOpen(MEMORY, READ, {dst, tamaño})`; `FindChunk(0x1B1)`;
   **`0x80203B74 Rt2dMaestroStreamRead(NULL, s)`**; cerrar; devuelve el maestro.
→ **Punto de inyección ideal**: entre `Expand2` y `Rt2dMaestroStreamRead` (búfer `dst` de 0x300000 B,
MAIN ocupa 0x2AFBB: sobra espacio para crecer).

### 6.3 Tablas del REL para MAIN **[V]**
- Etiquetas data+0xC0C (61 × `{char*, f32}`): 0 main, 1 mained, 2 1p, 3 1ped, 4 apeded, 5 1pent,
  6 1pented, 7 2p … 12 ex … **17 opt, 18 opted, 19 opteded, 20 optent, 21 optented**, 22 1p2 … 60 ex2m.
- Ranuras `{inicio, bucle, fin}` por celda: data+0xF0C, copiadas por `fn_1_4058` a obj+0x350+ranura*0xC
  (ver `menu_principal_extra.md`).
- Texturas de tarjeta por nombre (data+0x1074, 20 punteros): {main_016, main_019} 1P, {main_013, main_064} 2P,
  {main_010, main_068} EXTRA, {main_007, main_092} OPTIONS, luego main_045/048/042/052/039/056/036/060/081/084/078/088.

---

## 7. Flujo por fotograma

`TObject ExecChild` → `EasySelect::Exec 0x800A8290` → `modeExec` del REL (mueve cabezal/claves) →
**`fn_8012CEF0(modelo, cabezal)`** **[V]**:
1. Si hay maestro: escena = `0x802043AC`; `0x801733FC SetMTM(escena, modelo+0x28)`;
   `0x801734F4 Translate(escena, +0x1C, −(+0x20))`; `0x8017442C` UpdateLTM.
2. `0x80204144 ForAllAnimations(maestro, fn_8012C9D4, {1, cabezal})` →
   `0x80200AC4 AnimReset` (fotograma 0 aplicado) + modo 1: `0x80200BAC AddDeltaFrameIndex(n)`
   (aplica los keyframes uno a uno sobre `props`; n = cabezal = fotograma + 1). Modo 0 = `0x80200B6C` por tiempo.
3. `0x802041EC UpdateAnimations` → `0x80200CB0` → `0x80201E58` vuelca `props` a los objetos **[V llamadas, D detalle]**.
4. `0x802033F4` (procesa mensajes **[D]**).

Render: `Disp 0x800A8264` → **`fn_8012CC20`** (guarda estados, `0x8016F488`, `0x8016EAB4`,
**`0x802048CC Rt2dMaestroRender`** → `0x80173A90` render de escena, `0x8016F860`) **[V]**.
Coste: reproducir desde 0 cada tick es O(fotograma); MAIN (841) es trivial.

Descarga: `fn_8012CA94` → `0x80203998 MaestroDestroy` + `0x801A46D0 TexDictionaryDestroy` **[V]**.

---

## 8. Dibujo Im2D (`adv_draw.cpp`) **[V]**
Solo para cajas y ventanas, no para tarjetas: `fn_1_144AC` quad con textura (`RwIm2DRenderPrimitive 0x801942C0`,
tristrip), `fn_1_13E84` marco 9-slice (esquinas 16 px), `fn_1_1397C` rectángulo, `fn_1_146C8` oscurecer
pantalla (alfa 0xA0), `fn_1_13864/137B8` guardar/restaurar render states (obj+0x810..0x834).
`RwRenderStateSet 0x80194234`, `Get 0x80194294`, near-Z `0x8019421C`. Coordenadas 640×480.

## 9. Mando y sonido **[V]**
- `0x800A92E0(self, botones, puerto)` dirección + autorepetición (bits 0x1F00 = crudo);
  `0x800A9398(puerto)`: 1 si `pad & *0x8042CFA4` (atrás), 2 si `& *0x8042CFA0` (decidir), 3 si `& *0x8042CFA8`.
  Filas de mando `lbl_8029BBD0 + map[puerto]*0x4C`, `+0x50` botones.
- SE: `0x800B52E8(*0x8042C388, se, 0, 0)`; 0xE007/0xE008/0xE009 (mover/decidir/atrás).

## 10. Texto
Tres vías nativas: (a) **palabras en textura** por idioma (MAIN: tarjetas `main_0xx` del TXD de `E/`);
(b) **object strings Rt2d** (tipo 4, fuente Rt2d `adv_num24`; números de file select/stage select);
(c) mensajes `.utx` con la fuente NEC vía `MESSAGE::DisplayMessage 0x800CE5F0` (ventanas; ver
`ventanas_listas_texto.md`). Para una tarjeta nueva lo nativo es (a).

---

## 11. RECETA: añadir un objeto 100 % nativo (5.ª tarjeta clonando OPTIONS)

### 11.1 Datos de partida en MAIN.ANM **[V]**
Hijos de la escena raíz (35): 0 barra superior, **1 tarjeta OPTIONS (main_007)**, 2 EXTRA (010), 3 2P (013),
4 1P (016), 5 1P iluminada (019), **6 marco del cursor (022)**, botones 7/15/17/19/21/23/25/30/32/**34**,
**8 destello (027)**, 9–14, 16, 18, 20, 22 (2P iluminada, 064), 24 (EXTRA iluminada, 068), 26–29, 31,
**33 OPTIONS iluminada (092)**. Reps: 29 (rep con main_007 = la que usa el hijo 1).
Posiciones finales (y hacia arriba; el juego traslada por −y): 1P (134.8, −162.8), 2P (134.8, −312.9),
EXTRA (432.8, −162.9), OPTIONS (432.8, −312.9).
Segmento OPTIONS 776–840: 776 `opt` muestra todo y lanza el zoom del marco o6 (0.1 → 1.2 → 1.0 hasta 785);
785 `opted` muestra o34 a prof. 19; 786–825 bucle de alfa de o6 (0.9 → 0 → 1); 826 `optent` destello o8;
827–840 o6/o8 escala 1.05 → 1.1 → 1.0, flash de offset de color en o33; 840 `optented`.

### 11.2 Textura nueva (antes de parsear MAIN.ANM)
El brush resuelve la textura **por nombre en el diccionario actual** al leer el stream (§5.6). En el momento
de `OneFileLoadMaestro` el diccionario actual ya es `ADV_MAINMENU.TXD` (paso 3 de §6.1) **[V]**.
Opción A (la más nativa): **ampliar el TXD descomprimido** (gancho en `Expand2`/`OneFileLoadTextureDictionay`):
clonar el chunk texture-native de `main_007` con nombre nuevo (`main_200`, misma longitud → mismos tamaños)
y texeles nuevos en el mismo formato GX; subir el contador del struct del TXD y los tamaños de chunk.
El lector nativo del juego crea ráster y textura. Formato GX: el que ya decodifica `sh::disc::TxdTexels` **[D]**.
Opción B (API RW, tras el paso 3): `0x801A4C98 RwTexDictionaryGetCurrent` → `0x801A4BBC FindNamedTexture(d,"main_007")`
como plantilla → `0x801A19D4 RwRasterCreate(w,h,prof,flags)` con los campos del ráster plantilla
(+0xC ancho, +0x10 alto, +0x14 prof, +0x20..+0x23 tipo/flags/formato) → rellenar texeles (`ráster+0x4C`,
como `main_menu_exit.cpp`) → `0x801A4874 RwTextureCreate(ráster)` → `0x801A49E4 RwTextureSetName` →
**`0x801A4B3C RwTexDictionaryAddTexture(dict, tex)`** (desengancha del dict previo y enlaza en dict+8) **[V código, D nombres]**.
Se libera sola con el TXD en `fn_8012CA94`. Imagen generada en tiempo de ejecución (nada de assets empaquetados).

### 11.3 Parche del stream (gancho en `OneFileLoadMaestro`)
Envolver `sub_800BBCF4`: reimplementar sus 2 pasos (§6.2) con las mismas funciones y, entre `Expand2` y
`Rt2dMaestroStreamRead`, ejecutar el reescritor si `idFichero == 3` y el búfer empieza por `B1 01 00 00` y
contiene la etiqueta `optented` (no depender de offsets: los idiomas cambian tamaños). Reescritor = port
C++ de `maestro.py` (parse a estructuras + serializar). Todo **AÑADIENDO AL FINAL** para no desplazar índices:
1. **Rep**: `nReps += 1`; añadir copia de la rep de main_007 con el nombre de textura cambiado
   (string RW con relleno a 4: si el nombre mide lo mismo no cambia ningún tamaño). → rep 29.
2. **Objetos** (hijos de la raíz, índices 35+): `nHijos += k`; añadir copias de: hijo 1 (tarjeta) con su shape
   apuntando a la rep 29 → **o35**; hijo 33 (iluminada) con rep propia (main_201) → **o36**; opcional botón
   34 → o37 (sus shapes son de rep 8 sin textura; prescindible).
3. **Pistas de keyframes de la anim 0**: para cada fotograma k, por cada item de o1/o33 (y o34) añadir un
   item clonado para o35/o36 (o37) con la matriz trasladada al nuevo sitio (p. ej. y −150; recordar y hacia
   arriba). Actualizar `nItems` y el tamaño del chunk 0x1B0. Así la 5.ª tarjeta entra, se oculta y sale
   exactamente igual que OPTIONS en todos los segmentos (main, 1p, ex, opt, 1p2, …).
4. **Segmento nuevo `exit`** (cursor sobre la 5.ª): añadir fotogramas al final (841…905) copiando 776…840 con:
   o6/o8 (marco y destello) trasladados a la posición nueva, o33 → o36, o34 → o37, y o1/o35 según
   corresponda. El primer fotograma copiado (776) fija el estado completo, así que el estado heredado al
   reproducir desde 0 no molesta **[V para 776; D en general]**. Tiempos = k/60.
5. **Cels**: añadir un cel por fotograma nuevo `(−1, k, [], −1)`; los de etiqueta con su índice de etiqueta.
   Sin listas de mensajes (−1) **[D: el REL hace el bucle]**.
6. **Etiquetas FRAME**: `exit` 841, `exited` 850, `exiteded` 890, `exitent` 891, `exitented` 905 (tipo 2) →
   contador de etiquetas += 5.
7. Ajustar el contador de anim raíz (`nFotogramas`) y, por higiene, los tamaños de los chunks 0x1A5/0x1A9.
8. Abrir el stream con el **tamaño nuevo** y seguir con `Rt2dMaestroStreamRead`.

### 11.4 Lado del código (REL)
- **Claves**: el juego resuelve solo las 61 de data+0xC0C. Antes de `sub_8012D080`, apuntar el registro de
  modelo a una tabla propia en RAM del juego (`malloc 0x80012994` o zona reservada): copiar las 61 + 5 nuevas
  y poner data+0xDF8 = 66, data+0xDFC = tabla nueva **[V direcciones; D momento exacto, p. ej. en `fn_1_53D8`/ctor]**.
  Resultado: claves 61..65 = fotograma+1 de `exit…`.
- **Ranuras/cursor**: la rejilla del REL es 2×2 (celdas 0..3, `fn_1_47D8`); para la celda 4 envolver
  `fn_1_47D8` (cursor), `fn_1_4058` (ranuras {inicio, bucle, fin} → claves 61..65) y `fn_1_4D50`
  (decidir / volver), como ya hace `main_menu_exit.cpp` pero **sin pintar nada a mano**: el Maestro dibuja.
- **Mostrar/ocultar por modo**: al ser pistas clonadas, la tarjeta aparece en los mismos segmentos que
  OPTIONS; si en un submenú no debe verse, basta con no clonar esos fotogramas (o forzar `show 0`).
- SE nativos: `0x800B52E8(*0x8042C388, 0xE007/0xE008/0xE009, 0, 0)`.

### 11.5 Alternativa tras el parseo (no recomendada)
Ampliar en memoria: crear objetos con la API (`0x8017306C` alloc, `0x801730A4` init, shape con rep clonada),
insertarlos en `escena+0xAC` y reconstruir la lista por profundidad `+0xB4`, ampliar `props` (una entrada
por objeto, `sub_8020219C`) y añadir items a los `kfList` empaquetados (§4.7) con realloc. Muchos punteros
internos y freelists: más frágil que reescribir el stream.

### 11.6 Riesgos y límites
- **No insertar en medio**: los índices de objeto, rep, etiqueta, mensaje y botón son posicionales. Siempre al final.
- Etiquetas de cel: índice en la lista de etiquetas del Maestro (añadir al final no rompe nada).
- Reproducción por deltas desde 0: todo segmento nuevo debe empezar con un fotograma que fije el estado completo.
- Idiomas: cada carpeta (E/F/G/…) trae su MAIN.ANM/TXD; el reescritor debe ser genérico (por estructura, no offsets).
- Memoria: búfer ANM 0x300000 (sobra); objetos Rt2d de freelist del motor; la tabla de claves nueva en heap del juego.
- Profundidad: usar la de la tarjeta clonada (los items `show` traen la profundidad).
- Validar el reescritor offline: `maestro.py` debe volver a consumir el stream reescrito hasta el final exacto.
- Linux/Windows: todo es código portable del runtime (parches de bytes + llamadas a funciones recompiladas).

---

## 12. Tabla de direcciones (DOL, nombres **[D]** salvo indicación)

| Dirección | Función |
|---|---|
| 80203B74 | Rt2dMaestroStreamRead **[V]** |
| 80203998 | Rt2dMaestroDestroy |
| 80204144 | Rt2dMaestroForAllAnimations |
| 802041EC | Rt2dMaestroUpdateAnimations |
| 802033F4 | Rt2dMaestroProcessMessages |
| 802048CC | Rt2dMaestroRender |
| 802043AC / 80204918 | GetScene / GetBBox |
| 802026B4 | Rt2dMaestroFindStringLabel **[V uso]** |
| 80202464 / 802027F0 / 80203068 / 80203208 / 80203E90 | lectores etiquetas / botones / listas / mensajes / anims **[V]** |
| 80205128 / 80205354 | cels lectura / gestión |
| 8020472C / 8020219C | anim → escena / props init |
| 80200934 | Rt2dAnimStreamRead **[V]** |
| 80200AC4 / 80200B6C / 80200BAC | AnimReset / AddDeltaTime / AddDeltaFrameIndex **[V]** |
| 80200CB0 / 80201E58 / 80201B10 | aplicar anim / aplicar props / copiar kf a props **[V]** |
| 80201ABC / 80201528 | KeyFrameList lectura **[V]** |
| 80174308 | Rt2dSceneStreamRead **[V]** |
| 80173DF0 / 801732C0 / 801731D4 | hijos de escena / datos por tipo / base de objeto **[V]** |
| 8017306C / 801730A4 | ObjectAlloc / ObjectInit |
| 80175720 / 801736F0 / 80172C20 | datos shape / pick region / object string **[V]** |
| 80174EFC / 80174B0C | ShapeRep lectura / geometría |
| 80171620 / 80171D84 | PathCreate / PathStreamRead |
| 80169E28 / 8016A930 | BrushCreate / BrushStreamRead |
| 801733F4 / 801733FC / 8017349C / 801734F4 / 8017442C | Get/SetMTM / Scale / Translate / UpdateLTM |
| 80173A90 | render de escena |
| 8016E924 / 8016E810 / 8016E868 | fuente Rt2d por nombre / lectura / registro |
| 80192F38 / 80193968 / 801979AC / 80193884 / 801937A0 | RwStreamFindChunk / ReadChunkHeaderInfo / Read / ReadInt32 / ReadReal |
| 80198000 / 80197ED8 | RwStreamOpen / RwStreamClose **[V uso]** |
| 80193DA4 | RwMatrixStreamRead |
| 8019ADB4 | RwTextureStreamRead |
| 801A19D4 | RwRasterCreate (guarda w/h/prof en +0xC/+0x10/+0x14) **[V código]** |
| 801A4604 / 801A46D0 | RwTexDictionaryCreate / Destroy |
| 801A4874 / 801A491C | RwTextureCreate (refcount +0x54 = 1) / Destroy **[V código]** |
| 801A49E4 / 801A4A90 | RwTextureSetName / SetMaskName (32 B en +0x10 / +0x30) **[V código]** |
| 801A4B3C / 801A4B8C | RwTexDictionaryAddTexture / RemoveTexture **[V código]** |
| 801A4BBC / 801A4C84 / 801A4C98 | FindNamedTexture / SetCurrent / GetCurrent |
| 801A45A0 | RwTextureSetRaster |
| 801A4778 | RwTexDictionaryForAllTextures |
| 801942C0 / 80194234 / 80194294 | RwIm2DRenderPrimitive / RenderStateSet / Get |
| 80194318 / 8019460C / 8019469C / 8019472C | rwSList create / array / count / entry |
| 800D52AC | Expand2 (PRS) **[V]** |
| 800BBCF4 / 800BC580 / 800BCC84 / 800BA7F8 | OneFileLoadMaestro / LoadTextureDictionay / ONEFILE ctor / set data **[V]** |
| 8012D080 / 8012CB70 / 8012CEF0 / 8012CC20 / 8012CA94 / 8012C9D4 | cargador / leer .one por idioma / aplicar / render / liberar / callback anim **[V]** |
| 800A8290 / 800A8264 / 800A80E0 / 800A8120 / 800A92E0 / 800A9398 | EasySelect Exec / Disp / fijar claves / avance con bucle / dirección / botón **[V]** |
| 800A8EC4 / 800A8D24 / 800A8CB8 | encajar escena / encaje / ForAllAnimations init **[V]** |
| 800B52E8 | reproducir SE **[V uso]** |
| 80012994 / 800126C8 | malloc / free del juego |
