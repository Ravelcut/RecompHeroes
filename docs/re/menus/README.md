# Menús nativos de Sonic Heroes: cómo funcionan y cómo crear los nuestros

Guía de entrada (2026-12-12). Regla del proyecto: la UI que añadimos al juego (SALIR, hexágono PC…)
se hace **con el propio motor de menús del juego**, no con maquetas (clones de draws en gxcore, ImGui
encima, pantallas sobre captura congelada). Detalle y direcciones en los documentos de esta carpeta;
marcas [V] verificado / [D] deducido. Scripts de lectura (solo leen el disco del jugador) en
`tools/re_menus/` (`maestro.py` parsea las 60 .ANM byte a byte).

| Documento | Qué cubre |
|---|---|
| [botones.md](botones.md) | **Receta corta: añadir una tarjeta a un menú** con `native_menu.h` (ejemplo SALIR) |
| [motor.md](motor.md) | Capas, ciclo de vida de objetos, formato Rt2dMaestro completo, carga, render, receta para añadir un objeto nativo (§11), tabla de direcciones (§12) |
| [menu_principal_extra.md](menu_principal_extra.md) | MAIN.ANM: canales de cursor, etiquetas de cada tarjeta, el micro zoom (keyframes del marco), pulsar A |
| [submenus_transiciones.md](submenus_transiciones.md) | Anfitrión de pantallas y registro de ids, modos de ADV_MAINMENU, fondo TAdvBg, recetas de pantalla propia desde EXTRA (modo 15) y SALIR |
| [opciones_hexagonos.md](opciones_hexagonos.md) | OPTION.ANM: escena de los 5 hexágonos, segmentos, rejilla, objeto ADV_OPTION, receta del 6.º hexágono (§6) |
| [ventanas_listas_texto.md](ventanas_listas_texto.md) | ADV_WINDOW (diálogos Sí/No nativos), fuente NEC del juego, tablas .utx, listas (todas Maestro), barra de ayuda |

## Cómo funcionan (resumen)

1. **Anfitrión** `EasySelect` global `0x80303EC8`: una sola pantalla viva a la vez. Cada pantalla tiene un
   id en el registro (REL data+0x2A68, entradas {id, 4, 1, Load, Create, Release}): 4 menú principal,
   7 Opciones, 9 Sala de audio, 10 Teatro CG, 11 2P, 15 salir al juego… Salir de una pantalla:
   `+0x48 = 1, +0x40 = id siguiente`, modo 2; el anfitrión libera, carga y crea la siguiente.
2. **Cada pantalla es una película** RenderWare **Rt2dMaestro** (Flash convertido): `.ANM` dentro de un
   `.one` por idioma + su `.TXD`. Escena fija de objetos (shapes con textura por nombre) y keyframes
   (matriz, color sumado/multiplicado, visible+profundidad, morph) a 60 fps. Todo lo que se ve en el menú
   (tarjetas, marcos, títulos, palabras) son objetos de esa escena con texturas precocinadas por idioma.
3. **El código del REL solo mueve el cabezal** (`obj+0x34`) entre etiquetas FRAME (`opt`, `opted`…) y lee
   el mando. Cada tick `fn_8012CEF0` reinicia la película y reaplica los keyframes desde el 0 hasta el
   cabezal; render `fn_8012CC20` → `0x802048CC`. Cursor = segmentos {inicio, bucle, fin} por celda
   (`fn_1_4058/4028/42D8`); pulsar A = segmento `Xent`→`Xented` (+0x64/+0x68/+0x60/+0x2C).
4. **El micro zoom** al seleccionar es un keyframe del **marco del cursor** (objeto único, 0.1 → 1.2 → 1.0
   en ~9 frames, luego bucle de alfa de 40 frames); la tarjeta "lit" aparece encima.
5. **Modos internos**: 1P y EXTRA son modos de ADV_MAINMENU (5 principal, 6 1P, 8 EXTRA, 10/11/12
   transiciones, 13 Súper difícil, 14 aviso de mandos); modos ≥ 15 libres.
6. **Fondo** `TAdvBg`: singleton vivo durante todo el REL (color y música por `fn_1_11750`). Audio/CG no lo
   tocan: por eso esas pantallas tienen el fondo en movimiento.
7. **Texto de fuente**: solo `ADV_WINDOW` (y créditos). Fuente NEC "FONT CREATER" (atlas C8 512², caché de
   glifos, la misma que trata `hd_font.cpp`); cadenas UTF-16BE de `Text<Idioma>.utx` vía
   `fn_8012ECA8(grupo, id)`; dibujo `fn_8012F858` / `fn_8012F1F8` (640×480). Acepta cualquier u16* en RAM guest.
8. **Diálogo Sí/No nativo**: `ADV_WINDOW` Create `sub_90015198(padre, sADV_WINDOW_PARAM 0x44 B)`; copia
   los textos dentro; resultado en +0x6C; "Sí"/"No" traducidos en utx 0/0x58, 0/0x59.

## Cómo crear algo nativo (recetas)

| Quiero… | Vía nativa | Dónde |
|---|---|---|
| Un elemento nuevo en un menú (tarjeta, botón, hexágono) | Reescribir el `.ANM` en memoria entre `Expand2` y `Rt2dMaestroStreamRead` (gancho en `OneFileLoadMaestro 0x800BBCF4`), **siempre añadiendo al final**: rep/objeto clonado, pistas de keyframes clonadas y trasladadas, segmento nuevo con etiquetas; textura nueva en el TXD (clonar chunk) o con `RwTexDictionaryAddTexture`; tabla de claves ampliada en heap del juego; wraps del cursor | motor §11, opciones §6 |
| Un diálogo Sí/No | `ADV_WINDOW` del juego con nuestra pregunta (u16* por idioma) y "Sí"/"No" de la utx | ventanas §5a |
| Una pantalla nueva con el fondo vivo | Modo propio (15+) de ADV_MAINMENU: entrada con el segmento de salida de EXTRA (`ex3`→`ex3ed`), vuelta con `ex2m`→`cg`; o pantalla registrada con id propio (más riesgo) | submenús §recetas |
| Texto nuevo | Palabra como textura nueva del TXD (como el resto del menú; con capa HD 4x registrada para la Fuente HD) o texto de fuente en una ADV_WINDOW | ventanas, menu_words |

Reglas: nunca insertar en medio (índices posicionales); cada segmento nuevo empieza con un fotograma que
fija el estado completo; parche genérico por estructura (cada idioma cambia tamaños); validar offline con
`maestro.py` (debe consumir el stream reescrito hasta el final exacto); las imágenes se generan en tiempo de
ejecución desde el disco del jugador (nada de assets del juego en el repo); Windows y Linux.

## Plan de implementación

**Fase 0 · Herramienta común.** Reescritor Maestro en C++ del runtime (parse → estructuras → serializar),
primero prototipo en Python sobre `maestro.py` que genere el ANM parcheado y se valide releyéndolo.
Inyector de texturas en TXD (formato GX que ya lee `sh::disc::TxdTexels`). Gancho de `OneFileLoadMaestro`.
Capa HD: registrar la versión 4x de cada textura nueva en `menu_words` por su hash, para que la Fuente HD la
trate igual que las del juego.

**Fase 1 · SALIR.** Objetos o35/o36 (tarjeta y lit clonadas de OPTIONS) bajo la rejilla en todos los
segmentos; segmento `exit…` (841–905) clonado de OPTIONS con marco y destello movidos; claves 61..65; wrap de
cursor sin dibujar nada; A → segmento `exitent` → `ADV_WINDOW` Sí/No nativo ("¿Quieres salir del juego?"
por idioma, "No" por defecto) → Sí cierra, No vuelve a modo 5; B como el juego (título). Se borra la maqueta:
`main_menu_exit.cpp` (arte/cursor fingido) y rol `kMainCard` de gxcore.

**Fase 2 · Hexágono PC.** Parche de `OPTION.ANM`/`ADV_OPTION.TXD` (opciones §6): 3 objetos nuevos,
desplazamiento −32 px de los hexágonos, segmento `pc`/`pced`, rejilla del juego (3,3) con ids
[0,1,5,2,3,4], wrap de SetMode caso 6. Se borra la maqueta `kOpt*` de gxcore y el cursor fingido de
`options_hex.cpp`.

Cada fase: compilar Windows + Linux, pruebas ocultas con ráfagas (`SH_BURST`) comparando fotograma a
fotograma la animación de la tarjeta nueva con la de OPTIONS, con Fuente HD sí/no y en los 5 idiomas;
capturas al usuario; entrada en `fuente_menus/revision_arreglos`.
