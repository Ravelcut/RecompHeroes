# Menús nativos: ventanas, diálogos, listas y texto (REL advertiseD)

RE 2026-12-12. Leyenda: **[V]** verificado en código/datos (ppc/, decomp, disco); **[D]** deducido.
Direcciones REL: `fn_1_XXXX` = offset .text del decomp; función recompilada `sub_9000YYYY` con
YYYY = XXXX + 0xEC (advertiseD, módulo 1). autosaveD (módulo 2): `sub_902…` = off + 0x2000EC.
movieD (módulo 17): `sub_904…`. Secciones REL en ejecución: `g_rel_sec[1][n]` (2 .text, 5 .rodata,
6 .data, 7 .bss). Scripts: `tools/re_menus/` (utx.py, font.py, prs.py, mem.py).

## 0. Veredicto corto

- **El único elemento de menú que pinta texto de fuente es `ADV_WINDOW`** (diálogos de tarjeta de
  memoria, borrado, Súper difícil, mando 2P) y los créditos (staff roll). [V: solo `Disp__10ADV_WINDOW`
  y fn_1_12DF4 llaman a las funciones de dibujo de fuente en advertiseD]
- **Todas las listas (Sala de audio, Teatro CG, retos/emblemas, selección de archivo, 2P) y la barra de
  ayuda son películas Rt2dMaestro `.ANM` con texturas precocinadas** (mismo motor que MAIN.ANM del
  menú principal). Sus filas son imágenes, no texto. [V: ficheros .one + llamadas fn_8012CC20/CEF0]
- `ADV_WINDOW` es código de dibujo directo (RwIm2D) con 5 texturas pequeñas + fuente NEC; **se puede
  instanciar desde el runtime con nuestro texto**: diálogo "¿Quieres salir del juego?" 100 % nativo = viable.
- Una pantalla de lista nativa propia **no puede reutilizar la lista de la Sala de audio** (filas = texturas de
  una película). Viable: componerla con las primitivas nativas de ADV_WINDOW + fuente (marco, barras
  sel_on/sel_of, texto con sombra, glifos ★☆ como iconos, sonidos y mando del juego).

## 1. Texto

### 1.1 Tabla de mensajes `.utx` [V]

| Qué | Dirección |
|---|---|
| Nombres de fichero `./Text/Text<Idioma>.utx` (cadenas) | 0x8028ADA0 (7 × 0x18) |
| Tabla de punteros a esos nombres, índice = idioma (0 jp 1 en 2 fr 3 es 4 de 5 it 6 ko) | 0x8028AE48 |
| Cargar (refcount; carga solo si 0) `fn_8012ED38()` → lee `0x8028AE48[*(s8*)(*0x8042C180+0x13)]` | 0x8012ED38 |
| Liberar `fn_8012ECE0()` | 0x8012ECE0 |
| refcount / buffer del fichero / tabla de grupos | 0x8042C768 / 0x8042C76C / 0x8042C770 |
| **Obtener texto** `u16* fn_8012ECA8(int grupo, int id)` (grupo fuera de 0..9 o tabla nula → `&0x8042EE28`) | 0x8012ECA8 |
| `swprintf` ancho `fn_8012EC18(u16* dst, u16* fmt, ...)` (usado para "Game Data %02d") | 0x8012EC18 |
| Copia de cadena ancha `fn_8012EBD4(u16* dst, u16* src)` | 0x8012EBD4 |

- Formato (big-endian): `s32 nGrupos; s32 n[nGrupos]; s32 off[Σn]; cadenas`. Al cargar, cada `n[g]`
  se sustituye por un puntero a su primer slot y cada `off` por un puntero absoluto (en sitio).
  `*(u16***)0x8042C770` = `grupos[g][id]`. [V]
- Cadenas **UTF-16BE**, terminadas en 0, salto de línea = 0x000A. [V]
- La carga la hace EasySelect: Init 0x800A9ED4 (dos veces) y Loop 0x800A99F8 (recarga, p. ej. cambio de
  idioma). Válida en los modos de menú 0/1/4. También la carga el cargador de autosave del DOL
  (fn_801306BC). [V]
- Grupos (inglés; los 7 idiomas tienen 10 grupos `[95,3,6,93,5,8,8,13,4,3]`) [V]:

| Grupo | Contenido | Ids útiles |
|---|---|---|
| 0 | Tarjeta de memoria (GC/PS2/Xbox mezclados) + botones | 0x50 Retry · 0x51 Continue without saving · 0x52 Create · 0x53 Do not create · 0x54 Format · 0x55 Do not format · 0x56 Delete · 0x57 Do not delete · **0x58 Yes ("Sí") · 0x59 No** · 0x5C Start · 0x5D Delete · 0x5E Cancel |
| 1 | 0 "Continue to the main menu without save. OK?" · 1 "Back to Menu" · 2 "Cancel" | (es: "Volver al Menú", "Cancelar") |
| 2 | Mensajes de final ("Try Other Team Story!"…), sin traducir | |
| 3 | 93 textos de ayuda con Chao **solo en japonés**; en los demás idiomas son cadenas vacías | slots libres en no-JP [D: nadie los pide con id constante] |
| 4 | Errores de disco | |
| 5 | 60 Hz / progresivo | |
| 6 | Conectar mando (6/2 lo usa el menú principal) | |
| 7 | Desbloqueos por emblemas (autosaveD fn_2_211C) | |
| 8 | 0 "Start the Super Hard Mode?" · 1 Start · 2 Resume · 3 Cancel | |
| 9 | 0 "Restart the game from the starting point. OK?" · **1 "Quit the game and go back to the menu screen?"** · 2 "Quit the game and continue with Story mode. OK?" | es: "¿Abandonar partida y volver a la pantalla de menú?". **Sin usar en GC** [V: ningún `fn_8012ECA8(9,·)` en DOL/RELs] |

### 1.2 Fuente NEC ("FONT CREATER by NEOS") [V]

- Objeto fuente global **0x803E8150** (.bss, 0x2338 B):

| Offset | Campo |
|---|---|
| +0x0000 | buffer con el fichero de fuente descomprimido (cabecera 0x100) |
| +0x0004 | primera entrada de glifo (= +0 + 0x100) |
| +0x0008 | tamaño de entrada = w·h·bpp/8 + 0x10 (0xA0) |
| +0x000C | nº de glifos |
| +0x0010 | caché de 441 celdas (21×21) × 0x14: `{u16 código; u16 avance; u16 usos; u16 ?; u16 x; u16 y; f32 u; f32 v}` |
| +0x2284 | RwRaster* del atlas 512×512 (celdas 24×24, UV 0.046875) |
| +0x2288 | píxeles bloqueados del raster |
| +0x228C..+0x22B0 | guardado de 10 render states (Begin/End) |
| +0x22B4 | nombre del fichero cargado |

- Ficheros: `advertise/sega.prs` (menús: 8176 glifos, Unicode completo: latín-1, griego, cirílico,
  kana/kanji, coreano, **★☆●○■□▲▼←→↑↓♪…**) y `advertise/sonic_e.prs` (autosaveD/partida: 219 glifos,
  solo latín-1 + comillas/€/…). Ambos 24×24, 2 bpp; entrada `{u16 código LE; …; +9 avance px; +0x10 bitmap}`.
  Las letras del español (ñ á é í ó ú ü ¿ ¡) están en los dos. No hay glifos de botones (Ⓐ/Ⓑ). [V]
- `fn_8012FFD4(font, nombre|0)` carga la fuente (0 → "./advertise/sega.prs" en 0x8028AE8C); la llaman
  EasySelect Init/Loop con 0; autosaveD con "./advertise/sonic_e.prs". `fn_801301C8(font)` registra
  (crea raster, vacía caché): lo llama la Initialize de ADV_WINDOW. `fn_8012FF6C(font)` libera. [V]
- Caché dinámica: `fn_8012F3D0(font, str)` mete en el atlas los glifos que falten (desaloja el de menos
  usos). Glifo ausente del fichero → hueco de 24 px. El atlas es el C8 512×512 que ya reconoce
  `runtime/src/hd_font.cpp` (HD automático para texto nuestro). [V/D]

### 1.3 Dibujo de texto (coordenadas virtuales 640×480, RwIm2D) [V]

| Función | Firma | Notas |
|---|---|---|
| `fn_8012F858` | `(font, u16* s, f32 x, f32 y, int sombra)` | Autónoma (guarda/restaura estados, prepara glifos). Blanco; si `sombra≠0` primero una pasada negra (0,0,0,255) en +2,+2. Escala 1: celda 24 px, avance = byte +9 del glifo, `\n` = x inicial / y += 24, `\r` ignorado. Sin alineación (centrar con el ancho). |
| `fn_8012F728` | `(font)` | Begin: guarda 10 render states y pone el raster del atlas. |
| `fn_8012F3D0` | `(font, u16* s)` | Prepara glifos (obligatorio antes de F1F8). |
| `fn_8012F1F8` | `(font, u16* s, f32 x, f32 y, f32 sx, f32 sy, RwRGBA* col)` | Escala y color (col nulo = blanco). Sin sombra. Usado por créditos (fn_1_12DF4), autosaveD (fn_2_16C0), movieD. |
| `fn_8012F14C` | `(font)` | End: restaura estados. |
| `fn_8012EF3C` | `int (font, u16* s)` | Ancho en px de una línea (no trata `\n`). |
| `fn_8012F03C` | `(font, celda, x, y, z, 1/zcam, sx, sy, RwRGBA*)` | Un glifo (interno). |

Secuencia con color: `F728 → F3D0 → F1F8 (n veces) → F14C`. Constantes en SDA2 (r2 = 0x80434FA0):
0x8042EE38 color sombra, 0x8042EE40 24.0, 0x8042EE44 1/512·24, 0x8042EE50 desplazamiento sombra 2.0.

### 1.4 ¿Texto propio pintado por el juego? Sí [V]

Las funciones aceptan cualquier `u16*` en RAM guest: basta escribir la cadena UTF-16BE en memoria del
juego y pasar el puntero. Opciones de memoria:
1. **Pila guest temporal** durante la llamada (ADV_WINDOW copia el texto en su propio objeto, ver §2.3).
2. Montón del juego: `fn_80012994(size)` / `fn_800126C8(p)` o `Malloc__9THeapCtrlFUi` 0x80018A34
   (r3 = *0x8042C148, r4 = tamaño) / `Free` 0x800189A4.
3. Reapuntar `grupos[g][id]` (p. ej. grupo 3 en no-JP) si un código nativo lee ese id; se pierde al
   recargar la tabla (cambio de idioma). [D] No hace falta para nuestros menús.
No tocar los .utx del disco (solo lectura, sin assets propios).

## 2. ADV_WINDOW (ventana/diálogo)

### 2.1 Copias y direcciones [V]

Tres copias casi idénticas: advertiseD (menús), autosaveD (autoguardado tras meta), movieD (variante).

| advertiseD | ppc | Qué |
|---|---|---|
| fn_1_150AC | sub_90015198 | **Create(parent, const sADV_WINDOW_PARAM*)** → Malloc 0x838 (THeapCtrl) + ctor |
| fn_1_14DA4 | sub_90014E90 | ctor |
| 0x14728 | sub_90014814 | Disp (vtable +2) |
| fn_1_14BB0 | sub_90014C9C | Exec (vtable +1) |
| fn_1_14D2C | sub_90014E18 | dtor |
| fn_1_152C0 | sub_900153AC | valores por defecto del parámetro |
| fn_1_146C0 | sub_900147AC | GetResult → `*(s32*)(win+0x6C)` |
| fn_1_15294 / fn_1_15268 | sub_90015380 / sub_90015354 | Initialize (carga adv_window.one + `fn_801301C8(font)`) / Finalize |
| fn_1_145B4 | sub_900146A0 | marco (textura `corner`) `(win, RwV3d* pos, RwV2d* size)` |
| fn_1_14624 | sub_90014710 | barra de opción `(win, pos, size, encendida)` → `sel_on` / `sel_of` |
| fn_1_146C8 | sub_900147B4 | velo negro alfa 0xA0 a pantalla completa (sin llamadas; disponible) |
| fn_1_1397C | sub_90013A68 | rectángulo de color `(win, RwRect*, RwRGBA*)` |
| fn_1_144AC | sub_90014598 | quad texturizado `(win, pos, size, RwUV* {u0,v0,u1,v1}, 1/z)` con el raster actual |
| fn_1_13864 / fn_1_137B8 | sub_90013950 / sub_900138A4 | guardar/restaurar estados en `win+0x810..0x834` |
| fn_1_13744 | sub_90013830 | entrada: `fn_800A9398(0x80303EC8, pad)` (1→pad 0, 2→pad 1, 0→cualquiera) |

autosaveD: Disp sub_90203558, Exec fn_2_38F4, dtor fn_2_3A70, ctor fn_2_3AE8, Create **fn_2_3DF0
(sub_90203EDC)**, Initialize fn_2_3FD8, defaults fn_2_4004. movieD: ctor fn_17_8134 (más grande; no analizado).
autosaveD solo está cargado en la fase de autoguardado de ACTION (fn_801306BC/80130484/8013057C desde
0x8001C318…) [D], y con la fuente latina sonic_e.prs: **no hay ADV_WINDOW durante la partida**.

Recursos [V]: `./advertise/adv_window.one` → `ADV_WINDOW.TXD` (16×16 `corner`, `line`, `win_in`,
`sel_ok`; 32×32 `sel_on`, `sel_of`). Tabla de nombres .data 0x8528 → bss 0x834[5]:
[0] sel_on [1] sel_of [2] sel_ok [3] win_in [4] corner; TXD en bss 0x830. Vtable .data 0x854C,
nombre "ADV_WINDOW" .data 0x853C. Se carga en la Initialize global del módulo (fn_1_D638 → fn_1_15294),
así que está disponible en todo advertiseD. **Sin animación de apertura/cierre** (aparece y desaparece
en un frame). [V]

### 2.2 `sADV_WINDOW_PARAM` (0x44 B; copia en win+0x28) [V]

| Off | Tipo | Campo | Defecto |
|---|---|---|---|
| 0x00 | u16* | pregunta / mensaje | 0 |
| 0x04 | u16* | opción 1 | 0 |
| 0x08 | u16* | opción 2 | 0 |
| 0x0C | u16* | opción 3 | 0 |
| 0x10 | s32 | tipo: 0/2 = elección; 1 = solo mensaje (resultado = 1 al instante) | 0 |
| 0x14 | f32 x,y | esquina sup. izq. de la caja de la pregunta | 0 |
| 0x1C | f32 | z | 0 |
| 0x20 | f32 w,h | ancho (común a todo) y alto de la caja de la pregunta | 0 |
| 0x28 | s32 x,y | rect. de "fondo" (Disp lo pinta con color 0,0,0,0 = invisible) | 0 |
| 0x30 | s32 w,h | ídem | RsGlobal+4 (pantalla) |
| 0x38 | s32 | al aceptar llama fn_80014154 (stub `blr`) | 0 |
| 0x3C | s32 | mando: 1 pad 0, 2 pad 1, 0 cualquiera | 1 |
| 0x40 | s32 | sonido 0xE008 al aceptar | 1 |

### 2.3 Objeto ADV_WINDOW (0x838 B, TObject) [V]

| Off | Campo |
|---|---|
| +0x00 / +0x04 / +0x10 / +0x18 | nombre / u16 flags TObject (bit0 = matar: el padre lo borra) / padre / vtable |
| +0x28 | parámetro (0x44) |
| +0x6C | **resultado**: 0 pendiente; 1..3 opción aceptada con A |
| +0x70 | frames de retardo de entrada (Exec lo decrementa; ctor = 0) |
| +0x74 | cursor (0x8C): `arr[32]` ids, +0x80 count, +0x84 index, +0x88 wrap |
| +0x100 | opción iluminada 1..3 (ctor = 1; si opción 1 == texto 0/0x54 "Format" o 0/0x56 "Delete", por defecto la última) |
| +0x104/+0x108/+0x10C | ancho en px de opción 1/2/3 |
| +0x110 | copia del texto de la pregunta (0x400 B → 511 caracteres) **dibujada cada frame desde aquí** |
| +0x510 / +0x610 / +0x710 | copias opción 1/2/3 (0x100 B → 127 caracteres) |
| +0x810..+0x834 | guardado de render states (¡solapa el final del búfer de la opción 3 si pasa de 127 caracteres!) |

Disp (geometría exacta) [V]: caja de pregunta = marco en (x,y) tamaño (w,h); texto en (x+16, y+16)
con sombra, alineado a la izquierda, `\n` manual (sin ajuste automático). Caja de opciones en
(x, y+h), tamaño (w, 16+32·n) solo si hay 2 o 3 opciones. Barra k (k=1..n) en (x+8, y+h+8+32(k−1)),
tamaño (w−16, 32), `sel_on` si `+0x100 == k`. Texto de la opción centrado: x = x+8 + (w−16)/2 − ancho/2,
y = y+h+16+32(k−1), con sombra.

Exec [V]: si +0x70 > 0, lo decrementa y sale. Tipo 0/2: `fn_800A9398` (0 nada, **1 = B/cancelar**,
2 = A/aceptar). Con 0: arriba/abajo vía cursor (`fn_800A92E0(0x80303EC8, 8 arriba | 4 abajo, pad)`),
cambio → sonido **0xE007**. Con 2: +0x6C = +0x100 y sonido **0xE008** (si +0x40). **B no hace nada**:
lo gestiona el dueño. Sonidos: `fn_800B52E8(*(u32*)0x8042C388, id, 0, 0)`; 0xE009 = cancelar.

Ciclo de vida (patrón del menú principal, modos 13/14) [V]: `p = defaults; …; win = Create(this, &p)`;
el dueño cambia a un modo de espera que solo lee `GetResult(win)`; al acabar `flags |= 1`
(advE3Rom_setFlag, .text 0xAD8) y borra su puntero. Tras el ctor los punteros p04..p0c solo se usan como
"¿hay opción?" (≠ 0), así que **las cadenas pueden ser temporales**.

### 2.4 Diálogos nativos existentes [V salvo marca]

| Dónde (función) | Texto (grupo/id) | Opciones |
|---|---|---|
| Menú principal fn_1_4A84 modo 13 | 8/0 "¿Iniciar el modo Súper difícil?" | 8/1 Inicio · 8/2 Reanudar · 8/3 Cancelar; tipo 2; pos (93,100) z 0 tam (454,160); resultado en fn_1_416C (1/2 → arranca, 3 → vuelve) |
| Menú principal fn_1_4A84 modo 14 | 6/2 "conecta el 2.º mando" | ninguna; tipo 0; pos (93,140) tam (454,160) |
| Título/arranque fn_1_18E0, 1E2C, 1F70, 2234…2F40 | errores de tarjeta 0/0x15,0x19,0x21,0x24,0x26,0x28,0x2B,0x2E,0x30,0x40…; 0/0x03 "¿Crear datos 01?"; 0/0x0C "¿Borrar datos %02d?" | Reintentar/Continuar sin guardar, Formatear/No, Borrar/No, Crear/No |
| Selección de archivo fn_1_3130 | creando/cargando/borrando…; menú de ranura | 0/0x5C Inicio · 0/0x5D Eliminar · 0/0x5E Cancelar |
| Opciones (guardar) fn_1_C1F0 | 0/0x39 "Guardando", 1/1 "Volver al Menú", 0/0x50… | |
| fn_1_AB00…B734 (rango adv_challenge del decomp) [D: flujo de guardado] | mismos de tarjeta + 0/0x3C "Guardado correcto" | |
| autosaveD fn_2_6E8, CC8, E88, 1014, 211C | tarjeta, autoguardado, desbloqueos (grupo 7) | |

## 3. Listas desplazables nativas = películas Maestro [V]

| Pantalla | Fichero | Películas | Lógica |
|---|---|---|---|
| Sala de audio (ADV_AUDIO, EasySelect 0x1E4) | `advertise/E/adv_audio.one` + `adv_audio.one` | AUDIO_B, AUDIO_B_WAKU, AUDIO_Y, AUDIO_PLAY(_BGM), MUSIC, AUDIO_J | cursores en +0x80 (páginas) y +0x10C (pistas, `lbl_1_data_5944[pág]` filas); cada movimiento lanza un segmento de keyframes (`fn_1_7B24(+0x64, &tabla[pág][fila])`); Disp fn_1_CF38/CC08/CBA8/CA80/C9F4 |
| Teatro CG | `E/adv_cg.one` | CG, CGTEAM_S/D/R/C/L/OP, IMAGE | idem |
| Retos/emblemas | `E/adv_challenge.one` | S_STG_SEL, ARROW, EMB_LEFT/RIGHT, EME, TITLE | idem |
| Selección de archivo, 2P | adv_fileselect.one, adv_2p.one | | idem; diálogos con ADV_WINDOW |

Filas, flechas, barra de desplazamiento e iconos van dentro de las películas (texturas precocinadas
por idioma). Ninguna de estas pantallas llama a funciones de fuente. Añadir filas con texto nuestro
exige editar la película (escena + keyframes + etiquetas) o reescribir texturas: no es "nativo" en el
sentido pedido. Entrada común: `fn_800A9398` (A/B), cursor de 0x8C (§2.3, fn_1_11FFC navegar
sub_900120E8, fn_1_120C4 añadir sub_900121B0, fn_1_12124 iniciar sub_90012210, fn_1_119E0 elegir por
valor sub_90011ACC, fn_1_119BC fijar índice 1..2 sub_90011AA8, fn_1_119D4 activar vuelta).

## 4. Barra de ayuda [V]

`TAdvBar` (vtable .data 0x7D6C, `./advertise/%s/adv_bar.one` → `ADV_BAR.TXD` + `BAR.ANM`) y
`TAdvHelp` (vtable 0x7D98, `adv_help.one`): película Maestro (`fn_8012CC20` avanzar,
`fn_8012CEF0` dibujar en un frame). Iconos de botón y textos "A Aceptar / B Atrás" están en las
texturas por idioma; no se compone con texto. Se puede reproducir en el frame de otra pantalla
(p. ej. la de la Sala de audio) para reutilizar su leyenda [D].

## 5. Recetas

Comunes: requieren advertiseD cargado (`g_rel_sec[1][2] != 0`) y EasySelect en modo 0/1/4 (fuente
sega.prs y tabla de texto cargadas). Llamadas con `CallGuest(ctx, addr)` y ganchos `_orig` como en
`main_menu_exit.cpp`.

### (a) "¿Quieres salir del juego?" nativo — VIABLE

1. Cadenas: pregunta propia UTF-16BE por idioma (`"¿Quieres salir del juego?"` etc.); opciones
   **nativas ya traducidas**: `fn_8012ECA8(0,0x58)` "Sí" y `fn_8012ECA8(0,0x59)` "No".
2. Reservar ~0x100 B en la pila guest (`ctx.r[1] -= 0x140`), escribir ahí la pregunta y el parámetro
   (0x44 B): llamar `sub_900153AC(&p)` (defaults) y poner `p00 = pregunta`, `p04 = Sí`, `p08 = No`,
   `i10 = 0`, `x = 93`, `y ≈ 168`, `w = 454`, `h = 56` (1 línea: 16+24+16), `i3c = 0` (cualquier mando).
   Caja total = 56 + 80 = 136 px → centrada en 480.
3. `r3 = dueño` (tarea viva: ADV_TITLE en PRESS START, ADV_MAINMENU en el menú), `r4 = &p`,
   `CallGuest(sub_90015198)` → `win` en r3. Restaurar r1 (el texto ya está copiado en win+0x110/+0x510/+0x610).
4. "No" por defecto: `Write32(win+0x100, 2)` y `Write32(win+0x74+0x84, 1)`. Evitar que la pulsación de A
   que abrió el diálogo lo conteste: `Write32(win+0x70, ~8)`.
5. Mientras exista, no ejecutar la lógica del dueño (gancho `_orig` saltado, como hace el juego con sus
   modos 13/14) o darle mando neutro. Cada frame: `r = Read32(win+0x6C)`; 1 = Sí → salir (evento SDL
   actual); 2 = No → cerrar. B: si `fn_800A9398(0x80303EC8, -1) == 1` → sonido 0xE009 y cerrar.
6. Cerrar: `Write16(win+4, Read16(win+4) | 1)`; el padre lo destruye en su ExecChild.
   Riesgos: el padre debe seguir ejecutando ExecChild/DispChild (si el gancho anula también eso, la
   ventana no se pinta); orden de dibujo = hijo del dueño, encima de él [D]; no existe en partida
   (autosaveD no cargado) ni en las demos de atracción (modo ACTION): ahí mantener el diálogo actual.
   Texto HD: automático por hd_font.cpp [D].

### (b) Pantalla de lista nativa propia — VIABLE con primitivas, NO reutilizando la lista de audio

- Contenedor: un ADV_WINDOW tipo 1 (solo mensaje) creado como en (a) con `p00` = página; su texto se
  dibuja cada frame desde `win+0x110`, así que al desplazar basta reescribir ese búfer (≤511 caracteres:
  p. ej. 8 filas × ~55 caracteres, alto = 32 + 24·filas).
- Selección, iconos y barra: gancho en `Disp__10ADV_WINDOW` (sub_90014814) solo para nuestra ventana:
  llamar en este orden `sub_900146A0` (marco), `sub_90014710` por fila visible (encendida = la elegida;
  barras de 32 px → filas de 32 px), y el texto con `fn_8012F728/F3D0/F1F8/F14C` (color por estado) o
  `fn_8012F858` (blanco con sombra). `win` sirve de `self` (área de estados +0x810).
- Iconos: glifos de sega.prs ★ (U+2605) desbloqueado en dorado / ☆ (U+2606) bloqueado en gris; flechas
  ▲▼ (U+25B2/25BC) para "hay más". Iconos con textura: `fn_80194234(1, raster)` + `sub_90014598` con
  un TXD del propio disco (patrón ONEFILE de fn_1_1517C) [D].
- Entrada/sonidos nativos: `fn_800A92E0(0x80303EC8, 8|4, 0)` arriba/abajo, `fn_800A9398` A/B,
  `fn_800B52E8(*0x8042C388, 0xE007/0xE008/0xE009)`.
- Leyenda de botones: texto de fuente propio ("A: Aceptar  B: Atrás"; no hay glifos de botones) o
  reproducir BAR.ANM [D].
- Riesgos: ninguna pantalla nativa tiene este aspecto exacto (es una composición con piezas del juego);
  límite de 441 glifos distintos en el atlas (irrelevante en latín); sin ajuste de línea; el gancho de
  Disp debe filtrar por puntero para no tocar los diálogos de tarjeta.

### No viable / descartado
- Filas nuevas en Sala de audio / CG / retos sin editar las películas .ANM.
- ADV_WINDOW durante la partida (pausa): módulo no cargado y fuente latina mínima; la pausa usa texturas.
  Los textos 9/1 ("¿Abandonar partida…?") existen traducidos pero ningún código de GC los muestra.

## 6. Pendiente
- `fn_800A9398` / `fn_800A92E0`: semántica tomada de su uso (A=2, B=1; máscaras 8/4), no del cuerpo.
- Quién lee el grupo 3 en japonés (ayuda con Chao) y la variante de ventana de movieD.
- Momento exacto de carga de autosaveD en ACTION (estados 13–15 del bucle en 0x8001C2xx).
