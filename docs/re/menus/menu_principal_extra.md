# Menú principal y EXTRA: animación de tarjetas y cursor

Fuente: informe de RE del 2026-12-12 (parseo de advertiseD.rel con relocaciones y de MAIN.ANM dentro de
adv_mainmenu.one, PRS). Scripts: `tools/re_menus/` (one.py, rel.py, kf3.py, an.py).

## El menú es una película Rt2dMaestro, no DAnimClass

- El ctor de DAnimClass (0x800A80DC) es un `blr`: las llamadas de adv_mainmenu.cpp:436-442 no hacen nada.
- Todo el menú principal/EXTRA es una película **Rt2dMaestro** `MAIN.ANM` (841 keyframes, 60 fps) con un
  solo cabezal: `EasySelect::frame` en obj+0x34.
- Cada tick `fn_800A8290` (easySelect.cpp:553-557) → `fn_8012CEF0(anim, frame)` (ppc_recomp.5.cpp:14955):
  salta al keyframe `fctiw(frame)`, update + render. Pasos enteros, sin interpolación.
- `obj+0x38` → data+0xDF4 = {3, 61 claves, claves en data+0xC0C}; clave = {char* etiqueta, f32 frame},
  rellenadas al cargar por `sub_8012D080` (ppc_recomp.5.cpp:15216): frame = keyframe de la etiqueta + 1.
- 35 objetos fijos en el stream de la escena; los keyframes los referencian por índice.

## Canales de cursor ("slots")

| Función | sub_ | Qué hace |
|---|---|---|
| fn_1_4058(obj, slot, item) | sub_90004144 (ppc_recomp.9.cpp:66595) | copia {inicio, bucle, fin} de data+0xF0C[slot][item] a obj+0x350+slot·0xC; obj+0x34 = inicio; obj+0x80+slot·4 = item |
| fn_1_4028(obj, slot) | sub_90004114 (:66575) | cabezal al inicio |
| fn_1_42D8(obj, slot) | sub_900043C4 (:66826) | +1.0 por tick (rodata+0x17C); al fin, salta a la etiqueta de bucle |

Slots: 4 = menú principal (tabla data+0xE94), 2 = EXTRA (data+0xEF4), 0/1 = submenú 1P.

El juego al mover el cursor (0x90004928-0x90004948): `sub_90004144(obj,4,cell)`,
`sub_90004114(obj,4)`, `sub_900117F0()` (paso de color del fondo).

### Etiquetas (keyframes inicio → bucle → fin)

| Celda | Etiquetas | Keyframes |
|---|---|---|
| 1P | "1p" → "1ped" → "apeded" | 34 → 43 → 83 |
| 2P | | 443 → 451 → 491 |
| EXTRA | | 508 → 517 → 557 |
| OPTIONS | | 776 → 785 → 825 |
| CG Theater (EXTRA) | "cg" | 616 → 625 → 665 |
| Audio Room (EXTRA) | "aud" | 681 → 690 → 730 |

## El micro zoom

Es un keyframe de la animación, no código. Escala el **marco del cursor** (objeto 6, textura main_022,
266x116, uno para todas las celdas), no la tarjeta.

- Al entrar en una celda la tarjeta "lit" (p. ej. main_019) aparece de golpe a escala 1.0 sobre la normal
  (profundidad 9); el marco a profundidad 11.
- Escala del marco por frame: 0.1, 0.467, 0.833, **1.2**, 1.167, 1.133, 1.1, 1.067, 1.033, 1.0 (~9 frames,
  0,15 s; baja −1/30 por frame; pivote ≈ centro). EXTRA sube en 4 pasos (0.1, .375, .65, .925, 1.2).
  2P empieza en 1.0 (1.0→1.2→1.0), detalle de autoría.
- Bucle de 40 frames: alfa del marco 1→0→1 en pasos de 0.05.
- Al pulsar A ("Xent"→"Xented", 14 frames; tabla data+0xF70→F20, claves {5,6} {10,11} {15,16} {20,21};
  EXTRA "cgent"/"audent" data+0xF60, claves {51,52} {56,57}): destello main_027 (escala 1→1.1→1, alfa
  0→1→0), flash de color en la tarjeta lit, marco a 1.1 y vuelta a 1.0.
- Reproducir la animación de A: obj+0x64/+0x68 = claves "Xent"/"Xented" de la celda, obj+0x60 = 5 (8 en
  EXTRA), obj+0x2C = 1. EasySelect reproduce los 14 frames y vuelve al modo 5/8 (`fn_1_4A84` reinicia el
  cursor).

## Por qué canta la Fuente HD en las maquetas

- SALIR: si falta una letra 4x, toda la tarjeta cae a 1x (main_menu_exit.cpp:310-321).

## Viabilidad de lo nativo

- Añadir un objeto a la escena Maestro exige parchear MAIN.ANM (stream de escena + keyframes + etiquetas)
  y su TXD: ver motor.md para el formato. Es la vía 100 % nativa.
- Mínimo inmediato con lo que hay: reiniciar el segmento del juego (terna de arriba) al entrar/salir de
  nuestras celdas para que el marco haga su zoom real.
