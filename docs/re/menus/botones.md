# Cómo añadir un botón (tarjeta) a un menú nativo

Herramientas en `runtime/src/native_menu.h`. Ejemplo completo: SALIR del menú principal
(`runtime/src/main_menu_exit.cpp`). Formato y direcciones: [motor.md](motor.md).

## Idea

El menú es una película Rt2dMaestro. No dibujamos nada: **reescribimos la película** antes de que el juego
la lea (clonando una tarjeta que ya existe) y **movemos el cabezal** con el código del propio juego. El
juego la dibuja, anima e ilumina como las suyas.

## Pasos

1. **Elegir la tarjeta fuente** (`CardSpec`): objeto normal y objeto iluminado, objetos que siguen al
   cursor (marco, destello) y las 5 etiquetas de su segmento (`X`, `Xed`, `Xeded`, `Xent`, `Xented`).
   Sacarlos con `tools/re_menus/maestro.py` sobre la `.ANM` (en MAIN.ANM: OPCIONES = o1 / o33,
   marco o6, destello o8).
2. **Texturas**: en el gancho de Expand2 (`hle.cpp` → `MainMenuAfterExpand`) el diccionario del menú es
   el actual. `CurrentTexDict` + `AddTexture` (RGBA 32 bits; filtrado copiado de una textura del menú).
   Nombre no más largo que el de la textura fuente. Arte sacado del disco del jugador
   (`disc_assets.h`), nunca incluido en el repo.
3. **Película**: `AddCard(buf, size, cap, spec, &err)` sobre el flujo recién descomprimido. Devuelve el
   tamaño nuevo (0 = no tocado). Comprobar antes que el flujo es el del menú (cabecera 0x1B1 y una
   etiqueta que solo tenga él).
4. **Etiquetas**: la tabla del modelo `{3, n, claves}` del REL se copia a `g_guest_scratch` con las 5
   nuevas (`ExtendLabels`). El cargador del juego las resuelve justo después. Si el REL sigue cargado al
   volver al menú, `RestoreLabels` antes de volver a parchear.
5. **Cursor**: envolver la función de cursor del menú (`config/recomp.ini [wrap]`; añadir uno obliga a
   regenerar ppc). Con la tarjeta elegida:
   - `SetSlotKeys(obj, ranura, X, Xed, Xeded)` la ilumina; `SetSlotCell` vuelve a una celda del juego;
   - `TickSlot` cada fotograma mientras esté elegida;
   - `PlayDecide(obj, Xent, Xented, modo)` = pulsar A como el juego; actuar cuando acabe;
   - `PadDir` / `PadButton` / `PlaySe` = mando y sonidos del juego.
   Si la rejilla del juego indexa tablas con la celda (+0x90), dejarla en una celda válida y guardar la
   selección propia aparte (`g_sel`).
6. **HD**: el gancho de texturas (`button_icons.cpp`) puede cambiar los texels por un arte 4x.
7. **Probar**: `maestro_exit_test.cpp` contra `maestro_exit.py` (mismos bytes) y en el juego: entrar,
   salir a submenús y volver, A, B, idiomas, HD sí/no.

## Límites

- `g_guest_scratch` = 4 KB. SALIR usa 0x000–0x290.
- Una tarjeta = 2 objetos, 2 reps, 2 anims anidadas y un segmento al final de la animación raíz.
- Cada menú tiene su objeto y offsets: los de `SetSlot*`/`PlayDecide` son de EasySelect (advertiseD).
