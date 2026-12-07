# Port nativo a Linux (en curso)

Objetivo: `SonicHeroes` nativo en Linux x86-64 (Xubuntu/Ubuntu 24.04), render Dawn + Vulkan, SDL3 para
ventana/mando/audio. Mismo código recompilado (`ppc/`). Build de pruebas: WSL Ubuntu-24.04 (clang 18,
cmake, ninja y devs instalados con apt; Mesa Vulkan). WSLg no está activo en esta máquina: las pruebas
de arranque van con Xvfb + lavapipe (Vulkan por software).

## Compilar
```
tools/build-linux.sh            # build en ~/shbuild (SH_BUILD_DIR), -j2 (SH_JOBS), ppc/ del repo (SH_PPC_DIR)
```
Paquetes (Ubuntu): `clang cmake ninja-build pkg-config libvulkan-dev libx11-dev libxext-dev libxrandr-dev
libxcursor-dev libxi-dev libxss-dev libxkbcommon-dev libwayland-dev wayland-protocols libasound2-dev
libpulse-dev libudev-dev libdbus-1-dev`. Dawn y nod Linux se descargan solos (paquetes de aurora).
Resultado: `~/shbuild/bin/SonicHeroes` (Dawn enlazado estático). Junto al binario: `game/`,
`SonicHeroes.pak`, `initial_pipeline_cache.db`.

## Hecho
- CMake: rama Clang/GCC (`-mavx2 -mfma`, solo tablas de línea; sh_ppc `-w`), libs Windows solo en WIN32,
  Linux `Threads` + `dl`, rpath `$ORIGIN`, sin `app.rc`.
- GXRuntime/aurora compilan en Linux (arreglos: `gx_fseek` en dvd.c, `<cmath>` en gxcore.cpp; hilo del
  juego con pila 16 MB por pthread en `aurora_gx_thread.cpp`).
- Capa `runtime/src/platform.h` (+ `platform_win.cpp` / `platform_posix.cpp`): espacio guest (mmap),
  fibras (ucontext sobre pila mmap con guarda), reloj (`CLOCK_MONOTONIC`), espera ociosa (condvar,
  `WakeIdle`), hilos con nombre, rutas (`/proc/self/exe`, `~/.local/share/Sonic Heroes` = la de SDL),
  `Fopen` UTF-8, nombres Shift-JIS del disco (iconv CP932), argumentos, caja de error (SDL), salida.
  memory/threads/machine/main/dvd/devices/pc_previews/settings usan la capa; Windows sigue igual.
- Crash en Linux: SIGSEGV/SIGBUS/SIGILL/SIGFPE -> log con dirección guest + `backtrace()`.
- PNG de `custom/` y del `.pak`: stb_image (copia de SDL) + `SDL_SavePNG`. Icono PC Settings:
  rasterizador mínimo propio (`raster.h`).
- Instalador Linux (`installer_posix.cpp`, dibujo en `ui_posix.cpp`): calco del launcher de Windows; diálogo SDL (sin diálogo: `SH_DISC` o imagen junto al binario);
  exporta con nod, comprueba SHA-1 (propio) de main.dol y RELs, precompila shaders (`--precompile`).
- Menú Renderizador en Linux: Auto / Vulkan.

## Pendiente
- Fuente HD y iconos de botones PC (GDI+ en Windows): en Linux faltan (stb_truetype); el juego usa su
  fuente e iconos GC. Título "PC Settings" sale del disco (el respaldo con fuente del sistema no existe).
- Perfilador (`SH_PROFILE`) y `SH_WATCH`: solo Windows (en Linux usar `perf`).
- AppImage (el tar.gz ya sale con `tools/package-linux.sh` -> `dist-linux/SonicHeroes-Linux.tar.gz`, ~40 MB;
  depende de libpng16, libfreetype, zlib, bz2 y brotli del sistema, presentes en escritorios normales).
- Probar en Linux real con GPU (WSL solo da lavapipe).

## Probado (2026-11-29, WSL + Xvfb, GLES por software)
Compila y enlaza entero (sh_ppc ~10 min con -j2). Arranca, vídeo de intro, menús, tarjeta de memoria,
selección de equipo y fase (stage03) con HUD. Aurora descarta lavapipe para Vulkan (adaptador CPU) y cae a
OpenGL ES de Mesa; con GPU real usará Vulkan. Instalador Linux sin probar aún (WSL ya tenía `game/`).

## Estado
- [x] 1 CMake + GXRuntime  - [x] 2 capa plataforma  - [ ] 3 texto sin GDI+ (PNG e icono hechos; fuente HD e
  iconos de botones pendientes)  - [ ] 4 instalador (v1 escrito, sin probar)  - [x] 5 empaquetado tar.gz
  (AppImage pendiente)

## WSL2 / WSLg (GL sobre D3D12, 2026-11-30)
- Dawn usa OpenGL ES sobre Mesa `d3d12` (`GALLIUM_DRIVER=d3d12`); Vulkan en WSL solo da llvmpipe (Dozen de Mesa 26
  no vale: Dawn pide `fullDrawIndexUint32`).
- Texturas equivocadas en frames sueltos = bug del driver d3d12 de Mesa (traza apitrace reproducida en un hilo:
  d3d12 falla, llvmpipe no). Con Mesa 26.3 + toggle `gl_defer` (por defecto en GL): 0 frames malos. Mesa 25.2.8
  (Ubuntu 24.04) sigue fallando: instalar Mesa nuevo (`ppa:kisak/kisak-mesa`).
- Herramientas de prueba (solo Linux): `SH_DAWN_TOGGLES` / `SH_DAWN_TOGGLES_OFF`, `SH_GL_NO_DEFER`, `SH_GL_NOSPLIT`,
  `SH_GL_DESKTOP` (backend GL de escritorio), `SH_GPU_SYNC` (espera a la GPU cada frame), `SH_TEX_DIRECT`
  (WriteTexture directo), `SH_AUDIO_LOG` (audio.log: cola y cortes por segundo).
- Audio: prebuffer 80 ms en Linux y re-prebuffer si la cola se vacía.
