# Sonic Heroes – recompilación estática nativa para PC: informe de estado

Fecha: 2026-11-27 · Objetivo: G9SE8P (GameCube, USA)

## Qué funciona

**Recompilación estática a C++**
- `heroesrecomp` traduce `main.dol` y los 18 REL de niveles, menús y vídeo a C++. Genera 64 unidades en `ppc/`.
- Los REL se recompilan con reubicaciones resueltas en tiempo de ejecución, enlazadas con el hook de `OSLink`.
- Nada del juego se incluye en el ejecutable. Todo se lee de la carpeta `game/`, exportada desde el disco del usuario.

**Instalador integrado**
- Si falta `game/`, `SonicHeroes.exe` pide la imagen (ISO, RVZ, CISO, GCM, GCZ, WIA o nkit.iso).
- Comprueba que sea G9SE8P y la exporta a `game/` con barra de progreso y opción de cancelar.

**Arranque completo**
- Funcionan los subsistemas de arranque: SO, DVD, VI, GX, ARAM, AI/AX, DSP, CARD y PAD.
- El juego llega al título, los menús, la selección de equipo, el vídeo de introducción y el gameplay del primer nivel. Este último renderiza correctamente con HUD.

**Render (WebGPU, vía Aurora)**
- `aspect = 4:3`: imagen original con bandas laterales.
- `aspect = 16:9` o `auto`: panorámico real con campo de visión horizontal ampliado (hor+). El HUD conserva su proporción 4:3 en el centro. Vídeos (`pillarbox_2d`) y menús (`menus_4_3`) en 4:3 con bandas, cada uno por separado; logos de arranque siempre 4:3.
- Los samplers respetan el wrap (clamp, repeat o mirror) y el filtro de cada textura.
- `internal_resolution`: `native` (píxeles de la ventana) o un múltiplo de 640×480 (1, 2, 3, 4…).
- También se configuran `msaa`, `fullscreen`, tamaño de ventana y `vsync`.
- La presentación por defecto es sin bloqueo y sin tearing (modo mailbox). El ritmo lo marca el VI emulado a 60 Hz.
- La configuración está en `SonicHeroes.ini`, junto al exe. Se crea con valores por defecto y comentarios en español.

**Tarjeta de memoria**
- Emulada en hardware: EXI, ranura A, 59 bloques, guardada en `saves/MemoryCardA.raw`.
- El juego la formatea y crea su partida normalmente.

**Audio (HLE del microcódigo AX)**
- Procesa la lista de comandos del DSP y los bloques de parámetros de las voces.
- Decodifica ADPCM, PCM16 y PCM8 desde ARAM, con remuestreo, envolvente, volúmenes, rampas, bucles y actualizaciones por milisegundo.
- Mezcla en estéreo hacia el AI.

**Entrada**
- Teclado: WASD = stick, J = A, K = B, U = X, I = Y, Enter = Start, Q/E/R = Z/L/R.
- Mandos vía SDL.

**Eficiencia**
- Cuando no hay hilos ejecutables, el bucle ocioso del SO duerme hasta el siguiente evento. Uso de CPU en menús: de ~1,0 a ~0,6 núcleos.

**Launcher (primer arranque, `runtime/src/installer.cpp`)**
- Sale si falta `game/sys/main.dol`. Es una ventana Win32 con GDI+, sin bordes y escalada por DPI.
- Izquierda: título y tres personajes flotando. Usa `launcher/background.png`, `title.png` y `character1-3.png` junto al exe; si faltan, los escribe ahi como PNG editables (cajas PLACEHOLDER a 2x; fondo = degradado por defecto) y los carga. Si `background.png` sigue identico al generado (comparacion de pixeles), se pinta el fondo animado. Acepta `.png`, `.jpg` o `.jpeg` por nombre (`_old` y otros se ignoran). Layout: logo arriba (`kTitleBox`), character1 izquierda, character2 centro delante, character3 derecha (`kCharBox`). Fondo propio = estatico (cubre la ventana). Logo fijo; personajes flotan solo en vertical, Sonic encima. Arte reescalado una vez al tamano en pixeles (CachedBitmap); mientras solo se mueven los personajes se repinta solo la zona izquierda (~12% de un nucleo a 60 fps). `SonicHeroes.exe --launcher` abre el launcher aunque el juego este instalado; al cerrarlo arranca el juego. No se incluye arte del juego.
- Derecha:
  - Idioma: en, de, fr, es o it. Por defecto el de Windows.
  - Imagen del disco: ISO, RVZ, CISO, GCM, GCZ, WIA o nkit.iso. Se comprueba que sea G9SE8P.
  - Flechas de idioma y ✕ sin caja (icono, brillo al pasar). Examinar = icono carpeta.
  - Pantalla completa: boton junto a la ✕ (o F11; Esc sale). Layout escalado al monitor y centrado, fondo cubre toda la pantalla.
  - Botón "Empezar" (rectangulo redondeado, margen 28 como el resto): exporta en un hilo con barra de progreso y botón Cancelar.
  - Verificación SHA-1 de `main.dol` y de los 18 REL. Si todo cuadra, renombra `game.partial` a `game/` y arranca el juego.
- Exporta y verifica en unos 22 s.

**Idioma**
- `language` en el ini (o `auto`) y en el menú F1 (sección Idioma). Se aplica al reiniciar.
- Se guarda en el byte 0x12 de la SRAM del IPL, que es lo que lee el juego.

**Tarjeta de memoria**
- Antes, cada borrado o escritura de página reescribía los 512 KB del `.raw` en el hilo del juego. Al formatear el juego se atascaba y sonaba un petardazo.
- Ahora solo se marca como modificada. El archivo se escribe en segundo plano tras 0,25 s sin actividad (escritura atómica `.tmp` + rename) y se fuerza al salir o reiniciar.

**Tamaño del exe**
- El 97 % del exe es el código traducido del juego (sección `.text`).
- Los accesos `d(r1)`, `d(r2)` y `d(r13)` (pila y datos pequeños, siempre en RAM) usan `ppc_ldN_ram`/`ppc_stN_ram`, sin la comprobación MMIO en línea. Es un ~30 % de los accesos.
- Resultado: exe de 117,2 a 103,8 MB, con CPU igual o algo menor (team select 1,00 núcleos, gameplay 0,89).
- Probado y descartado `/O1`: −8 % de tamaño a cambio de +50 % de CPU.

**HUD 16:9 en los bordes**
- Solo actúa mientras hay un REL `stageNND` cargado (dentro de un nivel).
- Los menús (team select, etc.) usan la misma técnica de HUD plano y se descolocaban.

## Pendiente o con fallos conocidos

1. **Rendimiento: resuelto.** El gameplay iba a 30 fps.
   - El perfilador (`SH_PROFILE=inicio:duración`) mostró que la mayor parte del tiempo se iba en hashear paletas CI con su tamaño de región completo.
   - Se corrigió y se añadió un memo por frame del hash de texels.
   - Ahora va a 60 fps estables, con ~2200 draws por frame. Hilo de render separado: hecho (punto 7).
2. **Vídeos Sofdec: resuelto.** Se ven con color y brillo correctos. El oscurecimiento venía del hash de texturas, ya corregido.
3. **Marco de los diálogos: resuelto.**
   - El sampler ignoraba `TX_SETMODE0` y usaba siempre repeat/linear.
   - Ahora aplica, por cada texmap, el wrap (clamp, repeat o mirror) y el filtro (nearest o linear) del juego.
   - Para inspeccionar la configuración TEV: `SH_TEV_DUMP=1` escribe `tevdump.txt`.
4. **16:9 en pantallas 2D: resuelto.**
   - Los fotogramas sin mundo 3D (sin draws en perspectiva a ancho completo que escriban Z) se muestran en 4:3 con barras: vídeos, título y menús.
   - El gameplay sigue en panorámico hor+. El cambio usa histéresis para no parpadear.
   - Se controla con `pillarbox_2d = true/false` en `SonicHeroes.ini`.
5. **Fidelidad gráfica (sesión 3).** Resuelto:
   - Brillo de los modelos y los anillos: los texgens con origen en normal, binormal o tangente estaban sin implementar. Se activa y desactiva con `model_shine`.
   - Límite de texgens: subido de 4 a 8. El resaltado de los menús usaba 7.
   - Mipmaps completos con LOD (`TX_SETMODE1`): el agua y la hierba lejanas ya no muestran moiré.
   - Filtrado: `texture_filter = smooth` (por defecto, bilineal o trilineal más `anisotropy`) u `original`.
   - Contador de FPS arriba a la izquierda (`show_fps`).
   - Ventana centrada y dentro del escritorio, ya arrastrable.
   - Mando: círculo = X (cambiar de líder) y cuadrado = B (acción), como en el mando de GameCube.
   - Crash al salir de un nivel: un REL descargado se llamaba después de `OSUnlink`. Su código sigue invocable hasta que otro módulo lo sobrescribe.

   - Texturizado indirecto: comandos IND por etapa, matrices estáticas y dinámicas, escalas, IREF, wrap y addprev. El agua ya ondula.

   - Menú de la recomp (F1), un overlay sobre el juego:
     - Opciones: aspecto, resolución interna, pantalla completa, escenas 2D en 4:3, brillo de modelos, filtrado suave, anisotropía y FPS.
     - Los cambios se aplican en vivo.
     - "Guardar" reescribe `SonicHeroes.ini` conservando los comentarios.

   - Sombra estirada al infinito desde los pies: resuelto.
     - El viewport usaba un offset de 340 en vez de 342 (GX), así que toda la imagen se desplazaba 2 px.
     - El mapa de sombra de 128×128 (dibujado en 2,2 con 124×124 y borde negro) tocaba el borde, y el clamp lo estiraba.
     - Además se implementó el scissor de GX (BP 0x20/0x21/0x59), antes ignorado.
     - Los 2 px sin dibujar a la izquierda y arriba también desaparecen; probablemente eran las bandas rosas.
   - HUD 16:9 (`hud_16_9`, también en el menú F1): en panorámico, los elementos del HUD de los tercios izquierdo y derecho se anclan a los bordes de la ventana.
     - El HUD del juego se reconoce como draws en perspectiva sobre un plano fijo (z = -3, z-func ALWAYS).
     - Los overlays de pantalla completa, como los fundidos, cubren toda la ventana.
     - Subtítulos y pistas se dibujan glifo a glifo, y los glifos laterales se iban a los bordes. Ahora se agrupan.
       - Fila = mismo formato de textura y mismo rango y, con extensión x y número de draws del frame anterior.
       - Si una fila tiene ≥ 3 draws y llega al tercio central, la línea entera queda centrada.
       - Contador de frames: `g_hud_frame` (en `GxCoreSink::flush_frame`).
       - Sin verificar en captura: la prueba automática no llega a ningún subtítulo.
   - Facilidades de uso:
     - Al arrancar aparece durante 10 s el aviso "Opciones PC: menú de pausa > Opciones   F11: pantalla completa" (en el idioma del juego).
     - F11 o Alt+Enter alternan la pantalla completa.
     - El menú F1 añade vsync, volumen (0–100, `volume` en el ini) y una sección "Controles" con el mapeo de teclado y mando.
   - Logos SEGA y Sonic Team en negro: resuelto.
     - Los registros de dirección de textura y TLUT traían bits altos que no forman parte de la dirección (el campo es de 21 bits).
     - La paleta no se resolvía y las texturas C4/C8 salían sin color. Ahora se enmascara igual que en el hardware.
     - Además, al escribir el registro TLUT se vuelve a resolver la textura, porque GXLoadTexObj lo escribe después de IMAGE3.
   - Línea blanca de 1 px arriba y a la izquierda (logos e intro): resuelta.
     - Causa real: el 2D del juego empieza medio píxel lógico hacia dentro. A 1x cubre el píxel 0, pero a resolución interna mayor la primera fila/columna quedaba sin dibujar y mostraba el color de clear del EFB (blanco).
     - Arreglo (`gxcore_draw.cpp`, `submit_draw_plan`): los viewports pegados al borde izquierdo/superior se estiran `0,5 − 0,5·lógico/render` píxeles lógicos hacia fuera. El borde derecho/inferior no se mueve. A 640×480 nativo no cambia nada.
     - Verificado con 49 capturas entre 1 y 13 s a 1280×960: ningún borde difiere de su vecino interior más que el propio contenido.
     - Antes ya se había añadido: clamp si las UV del draw están en [0,1] con filtrado suave, y clamp siempre en texturas que no son potencia de 2 (como GX).
7. **Optimización y consumo: resuelto (selección de equipo a 60 fps).**
   - Esa pantalla tiene 12 modelos y unos 6440 draws por frame (~44 000 vértices).
   - **Hilo GX separado** (`lib/GXRuntime/backends/aurora/aurora_gx_thread.cpp`):
     - El hilo del juego solo encola bytes FIFO en bloques (publica cada 48 KB y en cada `GXCopyDisp`).
     - El hilo principal (ventana, SDL, WebGPU) parsea frontend → gxcore → Aurora y presenta.
     - Como máximo 1 frame en vuelo. `SH_GX_SINGLE_THREAD=1` vuelve al modo de un hilo.
     - `GXDrawDone`/`GXSetDrawSync` son vallas asíncronas: se completan cuando el render consume todo lo anterior, y la interrupción PE se entrega en el hilo del juego. Sin retardos artificiales ni modelo de coste GPU.
     - El frontend admite como máximo 32768 eventos por flush, así que la FIFO se le pasa en trozos de 1 KB. Antes se perdían draws, que salían como personajes ausentes.
   - **Microoptimizaciones del render:**
     - Caché del layout de vértices y de pipelines listos.
     - Samplers memoizados.
     - Arrays indexados resueltos una vez por draw y no por vértice; escala de punto fijo precalculada.
     - Las 63 filas de matrices XF se copian en 2 bloques.
     - `ConsumedDraw` (struct grande) se rellena en su sitio, sin copia temporal.
     - GXRuntime se compila con `/arch:AVX2`.
     - Ojo: el buffer de uniforms es memoria GPU mapeada (write-combined). Leerla con `memcmp` hundía la selección a 7 fps, así que se compara contra una copia en CPU.
   - **Consumo medido** (RTX 3070, ventana 1280×960, resolución nativa, msaa 1):

     | Escena | CPU (núcleos) | GPU 3D | RAM |
     |---|---|---|---|
     | Logos | 0,2 | 3 % | 567 MB |
     | Selección de equipo (60 fps) | 1,0 | 14 % | 574 MB |
     | Gameplay nivel 1 (60 fps) | 1,0 | 10 % | 593 MB |

     - En la selección, el CPU se reparte en 3 hilos: render ~0,45, juego ~0,3 (ocioso ~70 %) y un tercero ~0,2 (trabajador de Dawn o driver).
   - Siguiente paso posible para bajar más: decodificar los vértices directamente al buffer de subida. Hoy son 152 B por vértice y 3 copias. También compactar el formato de vértice.
   - Herramientas:
     - `tools\auto-test.ps1 -Pad "13:S;15:S;19:A" -Shots "30,40" [-TracePc] [-Profile ini:dur]`: mando interno (`SH_AUTOINPUT`) y capturas con PrintWindow.
     - `tools\measure-cpu.ps1 -Pad ... -Windows "40:46,125:135"`: núcleos, GPU 3D y RAM por ventana de tiempo.
     - `SH_PROFILE=ini:dur` con `SH_PROFILE_THREAD=game|render`: perfil por hilo; `build/prof.sh` lo simboliza.
10. **Tirones, cargas y shaders (en curso).**
   - `perf.log` (junto al exe): cada frame >25 ms del hilo del juego y del render con desglose (pipelines
     compilados y en cola, texturas nuevas con decode/reemplazo/subida, parse, present, menú PC, REL
     cargado), resumen por segundo bajo 58 fps, ráfagas de pipelines ("N listos, media, peor", "cola
     vaciada: pico N, X ms") y, si el juego no dibuja en 30 ms, la lista de hilos del juego que esperan.
   - **Compilación de pipelines en paralelo**: el hilo de pipelines usa `CreateRenderPipelineAsync` de Dawn
     (DXC y PSO en su pool de trabajo), hasta 4 a la vez (`SH_PIPE_PARALLEL=N`, 0 = el método viejo de uno en
     uno). Los de fondo (semilla, caché) usan la mitad para no quitar CPU al juego. Device con
     `ImplicitDeviceSynchronization` (`SH_NO_DEVICE_SYNC=1` lo quita, solo para comparar). Medido en la
     selección de equipo en frío (28 pipelines): 1 hilo 595 ms, 2 = 547, 4 = 296, 12 = 311.
   - **Semilla de pipelines** `initial_pipeline_cache.db` (junto al exe; solo configuraciones de estado GX, nada
     del juego): Aurora la fusiona en `%APPDATA%\Sonic Heroes\pipeline_cache.db` y la compila de fondo en cada
     arranque, en orden de uso (menús primero). Con MSAA activo compila también la variante multimuestra.
     Se genera con `tools\pipeline_seed_sweep.ps1` (menús con los 4 equipos + cada fase con debugHeroes,
     stick adelante y saltos, salida a resultados; escritorio oculto) y `tools\pipeline_seed_merge.py`.
     Prueba: `SH_AUTOSTICK="desde:hasta:x:y;..."` mantiene el stick del mando 1.
   - **Launcher**: tras exportar y verificar el disco, fase "Preparando shaders": lanza oculto
     `SonicHeroes.exe --precompile` (abre solo el renderer, compila la semilla en la caché de shaders de Dawn,
     progreso por stdout, log en `precompile.log`, máximo 5 min, Cancelar lo salta). Probado: 435 pipelines
     (semilla + ubers) en 1,8 s.
   - **Ubershader (modo híbrido, como Dolphin)**: un shader WGSL único que interpreta la configuración TEV,
     texgen e iluminación desde un uniform (`gxcore_uber.cpp`), un pipeline por estado fijo (blend, depth,
     cull; ~40 en total, 2 variantes: con y sin `discard`). Si el pipeline específico de un draw aún compila,
     el draw se dibuja con el uber en vez de saltarse; el específico sigue compilando y lo sustituye sin
     cambio visible. Los ubers se piden al cargar la semilla (delante de la cola) y entran en `--precompile`.
     Medido en la selección de equipo en frío: antes ~30 frames congelados (0,5 s) al aparecer los
     personajes; ahora 0, ~22900 draws uber, mismo fps, capturas idénticas. `SH_NO_UBER=1` lo desactiva;
     `SH_PIPE_FORCE_UBER=1` dibuja todo con el uber (validación; 60 fps en Seaside Hill, ~2x GPU).
     perf.log: "uber N draws" en cada ráfaga de pipelines.
   - **Arranque (~460 ms en el logo, sin arreglar)**: medido con el perfilador de pilas y lecturas DVD con hora.
     No es E/S (414 lecturas en 4 ms, aperturas de 0,1-0,3 ms) ni el render: el servidor de archivos de CRI
     (`adxm_fs_proc` -> `SVM_ExecSvrFs` -> `ADXSTM_ExecServer`) lee la tabla de `SH_VOICE_E.afs` en 19 sectores
     de 2 KB, uno por vsync (~320 ms), mientras `main` sondea `GetDvdreadingStatus`. La lectura y su interrupción
     DI terminan al instante, pero pasadas extra del servidor en el mismo vsync (probado en la entrada de
     `VIWaitForRetrace` y de `OSSuspendThread` con interrupciones activas, y dentro de `OSSleepThread`) no piden
     el sector siguiente: la cadena ADXSTM/ADXF solo avanza en el vsync siguiente. Queda a ritmo de consola.
   - Herramientas: `SH_TEX_CHURN=1` (`tex_churn.txt`: cada textura decodificada/subida con dirección, hash y
     coste) para ver texturas que se rehacen cada frame. perf.log: en cada tirón del juego, tiempo ocioso del SO
     guest ("ocioso", todos los hilos dormidos) y lecturas de disco del frame ("dvd N lect X ms"); aperturas o
     lecturas >10 ms ("dvd abrir/leer"); si todos los hilos duermen, "parada N ms" con la pila de cada hilo
     (cada 100 ms, máx. 5). `SH_DVD_LOG=1` aperturas, `=2` cada lectura con hora, `=3` además la pila guest.
     Perfilador: `SH_PROFILE=@ini:dur` (reloj de perf.log), `SH_PROFILE_STACKS=1` -> `prof_stacks.txt`,
     `python tools\prof_stacks.py prof_stacks.txt [exe]` lo simboliza; `bash tools/prof_top.sh [exe]` da las funciones
     más calientes. Simbolizar siempre con el exe de `build\main\bin` (el .pdb de dist puede estar viejo).
     `SH_PROFILE_THREAD=game|render|<nombre>` (hilos con nombre: `render-worker`, `pipeline`, `timer`);
     `python tools\prof_inline.py prof_samples.txt <exe>` reparte por funcion/linea inline. Ojo: el CPU por hilo
     de Windows (ticks) y el perfilador van alineados al timer de 1 ms y se sesgan; para CPU real por hilo usar
     `QueryThreadCycleTime` (seleccion de equipo: render ~1,05 Gciclos/s, juego ~0,5, render-worker ~0,5).
     `SH_PERF_FENCES=1`: cada 60 frames, vallas GX y su latencia.
   - **Carga de nivel** (medido, sin arreglar): frames de 30-94 ms; el disco no pesa (<=7 ms por frame). El
     trabajo es la descompresión PRS (`Expand2`) y la espera activa del juego en `GXReadDrawSync` hasta que el
     hilo render parsea la FIFO anterior al token (ver PENDIENTES 35d).
   - **PRS nativo (hecho):** `Expand2__FPvPv` (0x800D52AC) reemplazado por decodificador nativo en `hle.cpp`
     (`[hle]` en recomp.ini; chequea interrupciones cada 16 KB). Verificado contra la rutina del juego: 701
     llamadas en carga de Seaside Hill, 0 diferencias (`SH_PRS_VERIFY`). Peor frame de carga de fase 42-46 → 31-36 ms.
   - **Espera de tokens GX en juego (arreglado):** RenderWare (`fn_801ADE4C` -> `fn_801B2894`) pide
     `GXSetDrawSync` y gira en `GXReadDrawSync` hasta que la GPU pasa el token, ~3 veces por frame. Cada espera
     duraba lo que el hilo render tardaba en parsear lo no publicado (publicacion cada 48 KB): 1,27 ms de media,
     3,8 ms/frame de giro en Seaside Hill (~30 % del hilo juego). Publicando cada 8 KB el render parsea en
     paralelo: 0,10 ms por espera (0,31 ms/frame, peor 6,1 -> 0,5 ms) y menos CPU total (0,87 -> 0,73 nucleos).
     Seleccion de equipo: valla de fin de frame 7,7 -> 6,4 ms. `SH_GX_PUBLISH_KB` para afinar (4 KB apenas mejora).
     Ademas el bucle ocioso del SO guest despierta en cuanto el render completa una valla (`WakeIdle`, evento
     junto al timer) en vez de dormir hasta 2 ms.
   - **Gama baja GPU:** `internal_resolution = 75%` / `50%` (menu: Nativa 75 % / 50 %) dibuja con esa fraccion
     de los pixeles de la ventana (56 % / 25 % del trabajo de pixel) y reescala con enfoque adaptativo al
     contraste (estilo AMD CAS) en la pasada de presentacion. Ademas se quito una pasada a pantalla completa que
     se hacia siempre (re-muestreo bilineal a textura intermedia + copia): con filtro bilineal la copia ya escala
     sola. Imagen nativa identica bit a bit; menos ancho de banda en todas las GPU (sobre todo integradas).

11. **Renderizador seleccionable (2026-11-29).** F1 > Gráficos > Renderizador, o `renderer = auto|d3d12|d3d11|vulkan`
   en `SonicHeroes.ini` (se aplica al reiniciar). Auto = Direct3D 12 en Windows. Direct3D 11 y Vulkan van como
   experimentales; si el pedido falla, Dawn prueba el orden normal (D3D12 -> Vulkan -> D3D11). `SonicHeroes.log`
   dice `renderer: <usado> (pedido <pedido>)`. Probados los tres en Seaside Hill (RTX 3070): misma imagen.
   Vulkan no arrancaba: Dawn abre `vulkan-1.dll` con flags de búsqueda restringidos y el nombre suelto falla
   (error 87); se le pasa `%SystemRoot%\System32\` como ruta extra. `SH_GFX_INFO=1` vuelca el log info de
   aurora/Dawn también a `renderer_errors.log`. En Linux el menú solo ofrece Auto/Vulkan.
12. **Port nativo Linux (en curso, 2026-11-29).** `tools/build-linux.sh` (clang, Ninja, Dawn/nod Linux
   descargados). Capa `runtime/src/platform.h` con `platform_win.cpp` (mismo comportamiento que antes) y
   `platform_posix.cpp` (mmap, fibras ucontext, reloj monotónico, espera ociosa con condvar, rutas UTF-8,
   nombres Shift-JIS por iconv). Instalador Linux mínimo (`installer_posix.cpp`, SHA-1 propio). En WSL
   (Xvfb + Mesa por software) compila, arranca y llega a jugar una fase. Faltan fuente HD e iconos de
   botones PC en Linux, empaquetado y prueba con GPU real. Plan y estado: `docs/linux_port.md`.
13. **Opciones PC ordenadas, sin fotos; brillo solo en los personajes (2026-11-29).** Pantalla: aspecto,
   pantalla completa, vsync, vídeos/menús 4:3, contador FPS. Gráficos: resolución interna, filtrado,
   anisotrópico, brillo, renderizador. Interfaz / HUD: modo HUD 4:3/16:9, fuente HD, filtro HUD, iconos.
   El panel derecho muestra nombre y descripción (fuera las fotos de ejemplo de `custom/`).
   Brillo de los modelos: el generador admite `[wrap]` (`wrap_<fn>` llama a `<sub>_orig`, código antes y
   después). Las tres funciones de dibujo de los personajes jugables (tipo velocidad, vuelo y fuerza:
   fn_8006B908, fn_80076560, fn_800813F4; llaman a CLIGHT::SetLightCurrentPlayer antes de cada modelo)
   van envueltas: `GxTagPlayer` escribe 1/0 en XF 0x104F (reservado, dentro de la ventana XF que el
   render guarda por dibujo). Con brillo desactivado, solo en esos dibujos la etapa TEV del mapa de
   entorno (aditivo: env x luz -> registro, otra etapa suma registro x konst) lee negro. Antes se movían
   las coordenadas: muestra dependiente de la cámara (destellos blancos) y anillos/entorno sin brillo.
14. **Fuente HD: letras cortadas y sombra (2026-11-29).** Las hojas `font/a_euascii_*` (subtítulos y pistas)
   se ven por quads que solo muestran las filas 2 a 23,5 de cada banda de 26 (medido en juego). Las letras
   Nunito se encajan ahí: lo que sobresale por arriba (tildes de mayúsculas) encoge la letra sobre la línea
   base, como la fuente original; lo que baja (j, g, ¡) se comprime solo bajo la línea base. La sombra es
   otra pasada (blend dst x (1 - src)) con la misma hoja pero filtro con mipmaps: la caché pedía 9 niveles
   y el gancho HD exigía 1, así que la sombra salía de la hoja original. Ahora el gancho acepta cualquier
   número de niveles y sube la HD con uno.
15. **Selección de equipo: Rouge sin párpados ni alas 2 frames; opciones Nitpicks (2026-11-29).** Lógica
   del juego, no del render: el Disp de cada personaje del menú (`advertiseD` adv_player, `fn_1_5CBC`) solo
   dibuja los clumps extra (párpados y pestañas en +0xEC, alas en +0xC4/+0xD8) cuando el contador +0x194 (0 al
   crearse, +1 por Exec) pasa de 2, porque en las primeras actualizaciones salen mal puestos (alas de Rouge abiertas, lejos
   de la espalda). Así, al elegir equipo, los 2 primeros frames faltan (hueco transparente en los ojos).
   Medido: 1616 dibujos en esos frames frente a 1719 después; las 10 listas que faltan las llama ese Disp.
   Es el juego original: se queda así por defecto. Nueva categoría de opciones **Nitpicks** (detalles del
   juego original que se pueden pulir, todos desactivados = como en la consola). Primera:
   `nitpick_team_select` ("Personajes completos al elegir equipo"): `[wrap]` del Exec (`fn_1_5E8C`), la
   primera vez se ejecuta tres veces y el primer frame dibujado ya es el estable, con todas las partes.
16. **Fuente HD, título PC Settings, línea blanca 1x, menú principal 16:9, brillo en Grand Metropolis
   (2026-11-29).**
   - Fuente HD ("Qancelar", "êxito"): el reconocimiento de cada celda (media 12x16 contra Arial) suma dos
     pistas: lado derecho abierto a media altura (con zona muerta: C no es Q) y la marca de encima de la
     letra (tras una fila vacía) muestreada aparte y clasificada por forma: agudo, grave, circunflejo,
     caron, diéresis, tilde, anillo o punto. El agudo grueso del juego empataba con el circunflejo fino de
     Arial. `SH_CARD=<fichero>`: otra imagen de tarjeta (una vacía saca los diálogos de formateo, con ú, á, ñ).
   - Espaciado: las letras Nunito más estrechas que las del juego se ensanchan hacia su tinta (hasta x1,12)
     y las anchas (w) se encajan sin margen, porque el quad del juego acaba donde su tinta (lados cortados).
   - Título "PC Settings" bajo res: `pc_settings_title.png` del pak (209x32, reducido del HD). El recorte
     viejo del disco guardado en `custom/` sin editar se sustituye (`PakLoad` + `CustomReplace`).
   - Línea blanca a 1x (logos, vídeos): 16:9 a 1x es 853x480, solo más ancho; el ajuste de medio píxel del
     viewport se aplica ya por eje. Vídeo 4:3 con barras: 1 px lógico más ancho por lado bajo las barras.
   - Menú principal 16:9: la rama del arte grande de personajes (título) cogía el fondo (estirado, hueco
     negro hasta sus baldosas) y el emblema giratorio (escala distinta según el giro). Solo vale ya en la
     pantalla de título, reconocida por su fondo 1024x512 CMPR más ancho que la pantalla.
   - Brillo "No" en Grand Metropolis: el mismo modelo se dibuja también fuera de las tres funciones
     envueltas (sin marca). Las texturas de mapa de entorno vistas en dibujos marcados marcan también los
     dibujos sin marca que las usan; los demás objetos (otro mapa de entorno) no cambian.
     Solo donde el mapa de entorno va sobre una textura con UV: el traje de Rouge es solo mapas de
     entorno (su color) y se queda como está.
17. **Fondo de subtítulos y carga de la fuente HD (2026-11-29).**
   - Opción "Fondo de subtítulos" (No / Translúcido / Negro, por defecto No; ini `subtitle_bg`). Los subtítulos
     salen de la hoja de fuente 256x256 C8 en dos pasadas: sombra (blend dst x (1 - color de la letra)) y letras
     (src x alfa + dst x (1 - color)), un draw por letra con su matriz y proyección. Con la opción, el sink
     retiene la tanda de pasadas (`DrawPlan::sub_pass`, `GxCoreSink::flush_held_sub`) y dibuja antes una
     banda: rectángulos por línea en NDC con los quads de las letras (de tope de mayúscula a fin de
     descendente), margen 0,4 de la mayúscula, líneas unidas; una línea en otra tanda del mismo frame
     empieza donde acaba la anterior (sin solape en Translúcido). Banda: negro con alfa konst (1 o 5/8),
     matriz y proyección identidad. `SH_TEV_DUMP=sub` vuelca los dibujos 256x256; `SH_SUB_LOG=1` las tandas.
   - Opción "Tamaño de subtítulos" (50-100 %, ini `subtitle_size`): en cada pase retenido se pliega
     ndc' = a + s (ndc - a) en las filas x / y de su proyección (clip x' = s x + (1 - s) a w), con a = centro
     de la pantalla en x y tope de la primera línea del frame en y. La banda se calcula después (escalada).
   - Tirón de la fuente HD: las letras de referencia (1592 con GDI+) y las hojas de subtítulos se preparan en un
     hilo aparte al arrancar (`HdFontPreload`). El atlas de texto ya no se suaviza entero a 2048x2048: el hook
     rellena todo el 4x, letras de Nunito y solo las celdas que no son letras suavizadas (con 2 texeles de
     vecinos, mismo resultado). Primer texto 736 → 53 ms; cada pantalla de texto 80-195 → ~30 ms.
9. **Giro de los anillos (acelera, frena y cambia de sentido): comportamiento original, no es un fallo.**
   - El Exec de cada anillo (`stage01D` `fn_3_8FF0`, recompilado como `sub_908090E4`) hace en cada frame `angX += 0x40` y `spin += 7.0 · sin(angX)`. Solo el tipo 4 usa `spin += 1.0`.
   - La velocidad oscila entre +7° y −7° por frame, con un periodo de 65536/64 = 1024 frames (~17 s).
   - Se instrumentó en tiempo de ejecución: velocidad 0 → 6,97 → 0 → −3,7 °/frame, un Exec por frame presentado, periodo idéntico.
   - Tiempo de juego verificado: el reloj del HUD avanza 2 s cada 2 s reales, a 60 frames de lógica por segundo.
   - `tools\auto-test.ps1` admite ráfagas (`-BurstAt s -BurstCount n -BurstMs ms`) para ver movimiento rápido.
8. **120/144/180 Hz: pendiente (opcional, aplazado por prioridad del usuario).**
   - Objetivo del usuario: 120 Hz NATIVO sin que el juego se acelere.
   - Plan: lógica a 60 Hz (VI intacto) y render a la frecuencia del monitor, interpolando matrices de modelo/cámara entre los dos últimos frames del juego (render thread repitiendo la lista de draws con transformaciones interpoladas). Alternativa: parchear el delta de tiempo del juego por escena.
   - La lógica del juego va ligada al retrace de 60 Hz. Subirlo aceleraría el juego.
   - A 120 y 180 Hz, cada frame se repite 2 o 3 veces de forma uniforme: con `vsync = true` se ve fluido.
   - A 144 Hz hay judder (144/60 = 2,4) salvo con VRR (G-Sync/FreeSync).
   - Más de 60 fps reales requerirían interpolar frames o parchear la lógica del juego por escena. Es trabajo futuro.
6. **Audio auxiliar.**
   - Buses aux A/B implementados: envíos por voz con rampas y comandos MIX_AUXA/B, que suben el bus al callback del juego y mezclan el retorno.
   - En el primer nivel el juego no registra callbacks aux, así que no hay reverb que procesar.
   - El filtro paso bajo de voz sigue sin emular.
6. Falta verificar el resto de niveles, los guardados al reabrir, el modo de 2 jugadores y la ranura B.

**Iconos de botones (hecho):** `buttons = auto|gamecube|xbox|playstation` en `SonicHeroes.ini` o en el menú F1 > Mando.
En `auto` se usa el tipo de mando del puerto 1. Los iconos se generan en tiempo de ejecución (GDI+, a 4x de resolución) y
sustituyen por hash de texels a las texturas de los prompts (`runtime/src/button_icons.cpp`). No se distribuye ningún asset.
Z del Team Blast (`sfa_011` en `game_disp.one/GAME_DISP.TXD`) se muestra como RB (Xbox) o R1 (PS).
Mapeo físico: Z de GameCube = RB / R1 (teclado: Q).
Falta: mapear más prompts (menús de pausa y tutoriales).
- Team Blast (Z = R1/RB): arte por defecto embebido en el exe (`button_art_default.inc`, PNG del autor), sobrescribible
  con `custom/buttons/<estilo>_21a880eda0fe8354.png`. Las pills de brillo/sombra detrás (hash de texels 3b7e3de870fe60f2 y
  6af5870b36c742a3) se rehacen con la silueta de ese arte (`ShoulderBack`).

Ayudas de prueba: `SH_FULL_BLAST=1` mantiene llena la barra de Team Blast (float en `0x80303D94`,
+1.0 por anillo). `SH_MEMDUMP_DIR=<dir>` y `SH_MEMDUMP="s1,s2"` vuelcan MEM1 (24 MB) en esos segundos.

### 16:9 sin bandas
- Menús, partidas guardadas y selección de equipo: el 2D se mapea por draw. Lo que toca un borde del área 4:3 se
  extiende hasta el borde de la ventana (fondos, barras); el resto conserva sus proporciones, centrado (texto, botones).
- Lo que sobresale de un borde (tarjetas de guardado) mantiene proporción, y la ventana ancha muestra más.
- Draws con piezas separadas (huecos entre triángulos) mantienen la disposición 4:3, centrada.
- Arte 640x480 (título) y vídeos FMV (textura 512x512 RGBA8): zoom para llenar 16:9 sin deformar (recorte arriba/abajo).
  No se puede detectar un vídeo con fiabilidad: los menús también suben un fondo animado 512x512 a 30 fps.
- Niveles y su pantalla de carga (con HUD 16:9): lo lateral se ancla al borde sin estirar.
- Pantalla de carga de nivel: sin anclajes, todo 4:3 centrado (emblemas animados sin saltos). Paneles que tocan un
  borde se continúan hasta el borde de la ventana con su última columna de texels (tira extra de 2 triángulos), sin
  estirar dientes. Se detecta por: etapa activa + sin draws de mundo 300 ms; texturas vistas ahí mantienen el modo
  mientras el nivel se revela detrás.
- Elementos que se mueven más allá de un borde (texto "SONIC HEROES" del menú) quedan proporcionales 3 s: sin saltos.
- Culling 16:9: hook `fn_80199E98` (tras construir frustum RW en `fn_8019C9DC`) ensancha planos izquierdo/derecho
  (cámara+0x94, índices 2/4) y esquinas (cámara+0x124) por 1/xs. Objetos en los laterales ya no desaparecen.
  `SH_CULL_LOG=1` registra la detección.

### Filtro de HUD y menús (`hud_filter`, por defecto `bilinear`)
- `hud_filter = bilinear | scale2x | original`; combo "Filtro de HUD y menus" en el menú F1. La antigua clave
  `hud_smooth` se sigue leyendo (`true` pasa a `bilinear`).
- `bilinear`: draws 2D (`DrawPlan::ui_2d`) con sampler lineal aunque el juego pida nearest e independiente de
  `texture_filter`. Los iconos de equipo ya pedían lineal (64x64 CI8, mode0 0x95). El escalón venía de la paleta:
  los texels transparentes son negros y el bilineal los mezclaba en el borde (halo oscuro escalonado).
  - Arreglo: `bleed_transparent` (texture_decode.cpp) copia el color de los vecinos opacos a los texels con alfa 0
    (2 anillos, alfa intacto). Solo en draws `ui_2d` con una textura de 1 nivel (≤ 512x512).
  - Usa entrada de caché aparte (`content_hash ^ 0x0b1eed…`, `addr_slot | 2`).
  - Comprobado en captura: borde naranja limpio, sin halo.
- `original`: el muestreo que pide el juego (nearest, pixelado).
- `scale2x`: modo anterior, abajo; deja escalones en arte redondo.
- Selección del sampler: `lin` en `gxcore_draw.cpp` (bit 26 de la clave del memo); `gxc::g_ui_filter`.
- Detalle del modo `scale2x`: texturas pequeñas (16-256 px, sin mipmaps, de color) usadas en draws 2D (ortográficos o el plano HUD en
  perspectiva) se escalan 4x al subirlas: Scale2x tolerante dos veces, color extendido a los texels transparentes
  y borde alfa suavizado solo hacia dentro. Quita los dientes de sierra de iconos, anillos de equipo y números a 2K.
- Mismo texel en draws 3D: entrada de caché aparte, sin escalar. Se calcula una vez por textura (caché).
- Código: `upscale_ui_4x` en `lib/GXRuntime/graphics/gxcore/src/texture_decode.cpp`; flag `DrawPlan::ui_2d`.

### Sonido por categorías
- `music_volume`, `sfx_volume`, `voice_volume` (0-100, sobre `volume`) en ini y menú de opciones.
- Clasificación por voz AX: PCM16 en bucle con anillo ARAM de 4 KB = flujo ADX; estéreo con paneo duro L/R = música,
  centrado = voces (`SH_VOICE_E.afs`); resto (ADPCM, PCM16 sin bucle) = efectos. `SH_AX_VLOG=1` registra voces.

### Iconos de botones: tamaño
- Cápsula de menú (61x38): interior oscuro en filas 3-33; glifo GC Y en x24-35, y5-32.
  - Fallo anterior: el brillo azul claro del borde (filas 1/35 y extremos) pasaba el test de "texel claro". El
    recuadro del glifo cubría toda la cápsula, se pintaba de gris ("se comía" la barra) y el botón crecía.
  - Ahora el glifo es la mayor componente conexa (4-vecinos) compacta de texels claros: ≥ 4x4 y ≥ 30 % de su
    recuadro.
  - El recuadro (+1 texel) se repinta fila a fila con el texel de esa fila a la izquierda. El borde queda intacto.
  - El interior es el tramo oscuro en esa columna. Botón centrado en él, diámetro mín(62 % glifo, 66 % interior).
  - Verificado en captura: barra azul continua, sin restos del glifo. `SH_BTN_DUMP=<archivo>` vuelca el RGBA.
- Cambio de equipo en partida (16x32): quad escalado 1.25x sobre su centro real (x_shift sumado, no restado)
  (`g_texture_draw_scale` → `set_ui_draw_scale` por dirección de textura).

### Icono del .exe
- `runtime/res/icon.ico` (imagen aportada por el usuario) vía `runtime/res/app.rc`.

### Herramientas de prueba
- `tools/auto-test.ps1 -Hidden` y `tools/measure-cpu.ps1 -Hidden` lanzan el juego en un escritorio Win32 oculto
  (`tools/hidden-desktop.ps1`), en silencio (`SH_MUTE=1`).
- `SH_BURST_DIR=<dir>` y `SH_BURST="inicio_s:n[:cada],..."` capturan fotogramas sin coste apreciable;
  se convierten con `python tools/burst2png.py <dir> --png`.
- `SH_TEX_DUMP=<dir>` vuelca las texturas decodificadas (TGA, con hash de contenido y de texels).
- Capturas a 2K en `capturas/`.

### Opciones PC dentro de la pantalla Options del juego (hecho)
- **Hexágono nativo:** la pantalla Options pasa de 2+3 a 3+3 hexágonos. El 6.º (arriba a la derecha) es "PC Settings".
  - Se elige con el cursor del juego: derecha desde Rumble, o arriba desde Anti Flicker (la TV).
  - Abajo vuelve a Anti Flicker; izquierda vuelve a Rumble.
  - A abre el menú Opciones PC; B sale como siempre.
  - Usa el sonido y el estilo del juego.
- **Lógica:** `fn_1_BF80` (REL 1, 0x9000C06C) es la selección por fotograma de Options. Está en `config/recomp.ini [hle]` y
  se sustituye por `hle_fn_1_BF80` (`runtime/src/options_hex.cpp`), la misma lógica con rejilla 3+3.
  - El cursor del juego se queda en Rumble mientras el hexágono PC está elegido.
    Para que Rumble no se anime, cada icono de ese hexágono (rayas + mano) se dibuja con la geometría, matrices y
    proyección guardadas de un fotograma sin selección (`OptFrame::rest_icon[]`, `gxcore.cpp`).
  - Títulos de hexágono de 36 texels de alto (p. ej. "Configurar vibración") se suben 1 texel: el juego los coloca por
    arriba y llevan un texel más de margen bajo las letras que los de 34.
  - Objeto: +0x94 id de opción, +0x2CC rejilla (+0x84 celda, +0x80 n.º).
  - Ids: 0 Audio, 1 Rumble, 2 Game Data, 3 Language, 4 Anti Flicker.
- **Dibujo** (`gxcore.cpp`, `opt_emit`):
  - Hexágonos e iconos se desplazan −0.10 NDC.
  - El hexágono PC es una copia del draw del hexágono del juego (arte normal o iluminado del propio disco).
  - El icono (dos llaves) se dibuja con GDI+ al arrancar y se codifica en RGBA8 GX (`set_opt_texture`).
  - Si `custom/pc_settings_icon.png` es cuadrado (logo del jugador, centrado en su archivo) se usa tal cual: gira sobre
    el centro del archivo y se rellena a 5:4 (quad 80x64 del juego) para no estirarse (`PadToQuad`). Con mods,
    `custom/settings_logo_hd.png` (cuadrado, mayor) va con cadena de mipmaps premultiplicada (`set_opt_texture_mipped`,
    filtro trilineal forzado en `opt_set_custom`). Arte no cuadrado: recentrado por bordes (`CentreArt`) como antes.
  - El título "PC Settings" usa la fuente de los títulos del juego: al arrancar se leen del disco del jugador
    `advertise/{E,F,S}/adv_option.one` (archivo ONE → PRS → TXD GameCube C4 + paleta RGB5A3) y se recortan P
    ("Paramètres"), C ("Configurar"), "Setting" ("Audio Setting") y s ("Datos"). Cada letra lleva su parte del contorno
    (cada píxel del contorno va al relleno más cercano); se pegan contornos y luego rellenos, como en los títulos del
    juego. Se dibuja con la misma escala de texel que el título original. Si el disco no cuadra, cae a Arial sin cursiva.
- El `ppc/ppc_recomp.9.cpp` actual está parcheado a mano igual que lo generaría el recompilador con la entrada `[hle]`.
- El menú Opciones PC (overlay con el estilo del juego) ya no se abre con F1 / SELECT (siguen cerrándolo, como B / Esc):
  solo desde los menús del juego (hexágono PC de Options y línea Opciones del menú de pausa).
  - El aviso "[SELECT] Opciones PC" en la pantalla Options se quitó.
  - Sin pie de controles ni nota "Los cambios se aplican...", y sin subtítulo "Sonic Heroes Recomp" en la cabecera.
  - Al abrir con A, esa pulsación no cambia ningún valor.
- **Fotos de ejemplo** por opción: capturas reales del juego del jugador en `custom/options_screenshots/<clave>.jpg|png`
  (fuera del paquete, editables). `runtime/src/pc_previews.cpp` solo las carga; ya no se hacen fotos mientras se juega.
  - Claves: `aspect_0/1`, `res_0..6`, `fullscreen_0/1`, `vsync_0/1`, `pillar_0/1`, `fps_0/1`, `tex_0/1`, `aniso_0..4`,
    `shine_0/1`, `hud_0/1`, `hudf_0..2`, `buttons_0..3`, `sound` (volúmenes), `language`. Sin foto: aviso, sin dibujos.
- **Vídeos y menús en 4:3** (`pillarbox_2d`): los FMV (textura 1024x512 RGBA8) se ven 4:3 con bandas negras (overlay);
  desactivado, zoom para llenar la ventana. Antes la opción no tenía efecto.
- **HUD 16:9 al entrar al nivel**: el arte del overlay de carga ya no cuenta como panel de resultados (centraba el HUD
  unos frames: parpadeo 4:3/16:9).
- **Título 16:9**: arte grande que toca un solo lado y se sale por arriba/abajo nunca se estira. Estrecho que solo
  llega al borde derecho (Tails): sitio 4:3. Cortado por la izquierda (Sonic): anclado, x1,08. Ancho cortado por la
  derecha (Knuckles): 0,6 del camino al borde. `GxCoreSink` retiene el draw de Sonic y lo emite tras el de Knuckles
  (queda delante); cualquier otro draw o copia EFB lo suelta antes.
- **Texto HD en otros idiomas**: atlas de letras de diálogo (512x512 C8, celdas 24x24, paleta 6cdbb1c20b948e8b) que el
  pack no trae pero sí sus hermanos: `find_replacement_raw` avisa (`familyMiss`), `gxcore_draw` lo escala 4x y
  `runtime/src/hd_text.cpp` pega las letras HD de `custom/hd_font_glyphs.png` (generado del pack del jugador con
  `tools/make_hd_font.py`; no se empaqueta). Tildes: letra base HD + acento bilineal con contraste; cada letra con tilde montada se guarda en
  `custom/hd_font_accents.png` (`CustomReplace`) y se carga al arrancar. Log: `SH_PACK_LOG`
  (`hd_text_log.txt`, "famy" en pack_log2).
- **Fotos del menú F1 y Dawn**: `imgui::add_texture` sube los píxeles en el render worker (`Queue::WriteTexture`);
  mapear un buffer en el hilo principal chocaba con el worker (crash en `Buffer::Unmap`).
- **Depuración:**
  - `SH_SETAT="t:clave=v,...;t:..."` cambia ajustes en el segundo t (reloj de SH_BURST): aspect, scale, fs, vsync, hud,
    hudf, tex, aniso, shine, fps, pillar, btn.
  - `SH_PACK_LOG=1` (búsquedas del pack HD), `SH_ORTHO_LOG=<t>`, `SH_FLAG_LOG=<t>` (flags del mapeo HUD).
  - `SH_PCMENU="t:cat:fila"` abre el menú.
  - `SH_BURST_UI=1`: el burst captura la superficie final con overlay.
  - `SH_WATCH=<dir hex>[,len]`: punto de parada hardware de escritura; registra la función recompilada y la línea que escribe.
  - `SH_MEMDUMP_DIR`/`SH_MEMDUMP`: volcados de MEM1.

### Arreglos de menús en 16:9 y filtro bilineal (lista `PENDIENTES.md`)
- **Líneas blancas entre letras con filtro bilineal:** las UV de cada rectángulo de glifo se meten medio texel hacia dentro
  (draws GX_QUADS de 4 vértices por letra y GX_TRIANGLES de 6), solo en ejes que no cubren la textura entera.
- **Barras de título de menús tardaban ~3 s en extenderse:** la regla de textura en movimiento se libera tras 3 fotogramas quietos.
- **Píxel negro arriba a la izquierda:** draw 4x4 aparcado fuera del área 4:3; los draws diminutos fuera de [-1,1] se quedan fuera.
- **Audio Room, banda al reproducir:** la última casilla de la fila ya no se estira hasta el borde (piezas estrechas <0.25 NDC
  solo cuentan como "toca el borde" si llegan a 0.999), y la banda azul (relleno sólido 4x4) sale extendida desde el principio.
- **Ojo de Espio negro (selección de equipo):** `draw.texture` era la última textura cargada (brillo 64x64), no la del texmap
  que lee el TEV. Si el draw usa un solo texmap, ahora se toma `draw.textures[slot]` (atlas del ojo, iris amarillo).
- **Logos del inicio (SEGA, Sonic Team, Sofdec/ADX) ampliados:** las imágenes 640x480 a pantalla completa ya no se
  amplían: quedan a tamaño 4:3 centradas y sus columnas del borde se prolongan hasta el borde de la ventana
  (`edge_fill = 2`, tira por cada lado); así no asoma el clear blanco del EFB.
- **Pantalla de resultados con HUD 16:9:** con paneles grandes (>=0.6 de ancho, >=0.4 de alto) en ambas mitades
  en el fotograma actual o el anterior, todo el HUD se dibuja 4:3 centrado (sin anclar al borde), como en los menús.

**Pendiente:** caída a ~50 fps en pantalla completa 2K visible (en el escritorio oculto va a 60 fps).

### Mods de GameCube (carpeta `mods\`)
- **Lista en Opciones PC (pestaña Mods):** `mods.cpp` escanea cada carpeta (texturas tex1_, otros archivos,
  .ini con [Gecko]). Apagar/encender guarda `mods_disabled = a|b` en el .ini (sin tocar la carpeta; una con "_" se
  renombra al encenderla). Packs de texturas: `load_replacement_directory` / `unregister_replacements` en vivo.
  Archivos del disco y Gecko: aviso de reinicio (`ModsNeedRestart`). `ModsEnabled()` lo usan dvd.cpp y Gecko.
- **SonicHeroes.pak:** arte propio del recomp (logo ajustes + HD, título PC Settings HD, botones). Formato SHPK v1,
  PNG con XOR xorshift32 por nombre; `tools/make_pak.py` desde `assets/pak/`, lo crea `package.ps1`. `CustomLoad`
  lee custom\ y si no existe el pak. `SH_NO_CUSTOM=1` (tests) ignora custom\.
- **Launcher.pak:** arte del launcher (mismo formato, desde `assets/launcher/`). Orden: launcher\<archivo> >
  Launcher.pak > placeholder escrito en launcher\. `LauncherPakFile` en custom_assets.cpp.
- **Pipelines en frío:** draws saltados mientras compila su pipeline (`bind_pipeline` falso) se cuentan; ese frame
  no se presenta y queda la imagen anterior (máx. 120 frames). Quita el flash blanco del team select y personajes
  a trozos la primera vez.
- Una subcarpeta por mod junto al exe, tal cual se descomprime (GameBanana). `_` delante del nombre la desactiva;
  `mods = false` en el .ini apaga todo. Orden alfabético: el último gana.
- **Packs de texturas de Dolphin** (`tex1_WxH[_m]_hash[_tlut]_fmt.dds/.png`, cualquier estructura de carpetas):
  `runtime/src/mods.cpp` registra cada pack con el registro de reemplazos de aurora (`load_replacement_directory`).
  En la ruta gxcore (`gxcore_draw.cpp`, al decodificar una textura nueva) se calcula la clave de Dolphin: XXH64 del
  nivel 0 y, en C4/C8/C14X2, XXH64 del tramo de paleta que usan los texeles (`find_replacement_raw`). Carga perezosa
  de DDS (BC1/BC3/BC7 con mips) o PNG, caché LRU. Se ignoran carpetas de otros juegos (ID distinto de G9SE8P/G9S)
  y las de botones Xbox/PlayStation; nuestros iconos de botones tienen prioridad sobre cualquier pack.
- **Archivos del disco**: cualquier archivo del mod cuya ruta acabe como una del disco (`files\...`, `xiles\...` o
  la ruta pelada) lo sustituye con cualquier tamaño: `DvdPrepare` (dvd.cpp) parchea la FST que ve el juego con un
  offset nuevo tras el final del disco y `DvdRead` lee el archivo del mod. Probado con `adv_option.one` francés.
  `main.dol` y `*.rel` son código recompilado: no se sustituyen (aviso en el log).
- **Códigos Gecko** en .ini de Dolphin (`[Gecko]`, `[Gecko_Enabled]`; sin esa sección, todos): se ejecutan en cada
  retrace en el hilo del juego. Soportados 00/02/04/06 (escrituras), 20-2E (condiciones), E0/E2, F0. Los que
  escriben en el código del DOL o insertan ensamblador (C0/C2) se desactivan con aviso en el log.

### Arte propio editable (carpeta `custom\`)
- `runtime/src/custom_assets.cpp`: `CustomLoad`/`CustomSave` (PNG con GDI+). Si el PNG existe se usa (cualquier
  tamaño); si no, se genera y se guarda ahí sin sobrescribir nunca. Título e icono PC (`options_hex.cpp`) e iconos
  de botones por estilo y hash (`button_icons.cpp`, `ReplaceEditable`). Probado: título editado sale en el juego.
  No va en el zip (el título se recorta del disco del jugador).

## Cómo compilar y probar

- `tools\configure.cmd`, luego `tools\build.cmd heroesrecomp SonicHeroes`.
- Recompilar: `build\main\bin\heroesrecomp.exe game\sys\main.dol config\G9SE8P.map ppc config\recomp.ini`.
- Ejecutar: `build\main\bin\SonicHeroes.exe`. Si no existe `game/`, abre el instalador.
- Pruebas automáticas:
  - `tools\drive-test.ps1 -Timeline "13:ENTER;15:ENTER;19:J;...;170:shot" [-TracePc]` pulsa teclas y hace capturas.
  - Con `-TracePc`, el log incluye cada segundo el PC, los fps, los draws, el porcentaje ocioso y la pila de los hilos del SO.
  - Variables de entorno: `SH_AX_LOG`, `SH_UNTEXTURED`, `SH_GFX_LOG`.

### Entorno de pruebas (debugHeroes.exe)
- Se compila junto a SonicHeroes.exe (`cmake --build build/main --target SonicHeroes debugHeroes`); copiar
  `debugHeroes.exe` a `dist\SonicHeroes`. Nunca se empaqueta: `package.ps1` borra los .exe viejos, copia solo
  SonicHeroes.exe y falla si este contiene las herramientas.
- Arranque: ventana equipo + mapa (recuerda la última elección en `debugHeroes.ini`), o `--team 0-3 --stage N`
  (`--lang 0-4` opcional). Monta el arranque como el selector de fases de depuración del juego (fn_800C7E34):
  InitStageAndTeamInfo, SetStageConnect, SetTeam, SetPlayMode y sale del menú (EasySelect+4 = 5).
- En fase: F5 victoria (ACTION::SetGoalAction 0x80019898), F6/F7/F8 líneas de pista (fn_8011137C).
  `SH_DBG_HINTS=all` + `SH_DBG_SHOTS=<dir>` recorre toda la tabla de pistas de la fase con capturas.
- Datos de ingeniería inversa: `docs/re/INDEX.md`.

## Menú de pausa con "Opciones" (2026-11-29)
- Menú de pausa de 1 jugador: Continuar / Volver a empezar / Opciones / Abandonar. Opciones (START, sonido de
  confirmar) abre el menú Opciones PC con el juego en pausa; al cerrarlo se vuelve al menú de pausa.
- `runtime/src/pause_options.cpp`: `[wrap] fn_80019BFC` (cursor de la pausa) con 4 líneas; el cursor del juego
  (+0x24C) queda en su 3.ª línea (Abandonar) para Opciones y Abandonar, y el START sobre Opciones se borra del
  estado del mando (+0x50) antes de que el juego lo vea. Regla del juego de saltar "Volver a empezar" igual.
  Tras cerrar el menú PC se ignora START 20 frames (que no se vuelva a abrir).
- Arte: al arrancar se leen `game_disp{E,F,G,I,S}.one` del disco del jugador; la palabra se monta con letras
  recortadas de Continue/Restart/Quit de los 5 idiomas (O y p hechas desde la o, c desde la C; fuente ancha en
  inglés, estrecha en el resto) y la caja (pause_001) se estira 29 filas dentro de su parte recta.
- gxcore (roles kPause*): caja con la textura alta (slot 3), "Opciones" (slot 2) en la línea de Abandonar y
  Abandonar + la barra (si está seleccionada) una línea más abajo. Identificación por dirección de téxeles.
- Sin cambios: pausa de 2 jugadores (diccionario con texturas *2p*). Con un pack HD que cambie esas texturas, la caja
  y "Opciones" salen en baja resolución. `SH_PAUSE_DUMP=1` vuelca el arte; `SH_PCMENU_CLOSE=<s>` cierra el menú PC.
- Otros > "Anillos lejanos con modelo completo" (`nitpick_ring_lod`, OFF por defecto): `ApplyRingLod()` (machine.cpp)
  pone `ringLargeRange` (.rodata del stage REL, 22500.0 = 150²) a FLT_MAX, así los anillos nunca usan OBJ_RINGL.DFF.

## Fuente HD en diálogos y cuelgues en cargas (2026-11-30)
- Fuente HD: `HdFontAtlas` (runtime/src/hd_font.cpp) ya no descarta el atlas de texto entero por una celda con color o con tinta bajo las 21 filas. Esas celdas se suavizan y el resto de letras sale en Nunito.
- Ventana durante cargas: el hilo de render (aurora_gx_thread.cpp) también atiende eventos entre chunks sin present tras 200 ms. Antes, una carga larga podía hacer que Windows cerrara el juego como "no responde".
- Watchdog (main.cpp): si el bucle de render no avanza en 4 s, escribe `cuelgue: …` en el log, con la fase del render y la función del juego (lr). También avisa al reanudarse.

## v0.8.2 (2026-11-30)
- 60 FPS: 2 frames en cola como en 0.7 (3 solo interpolando); sin vsync, presentación a ritmo fijo tras el retrace (pace_present).
- >60 FPS: draws sin pareja toman matrices de un draw emparejado con mismas matrices; emparejado con compensación de cámara.

## v0.8.3 (2026-11-30)
- AppImage Linux: `tools/package-appimage.sh` (patchelf + appimagetool; libpng/freetype/bzip2/brotli dentro con rpath). `plat::ExeDir()` = carpeta del .AppImage (`$APPIMAGE`), `plat::ResourceDir()` = carpeta del binario (paks, semilla de pipelines via `AuroraBackendConfig::resources_path`).
- Interpolación >60 (#70): FIFO forzado mientras se interpola (`aurora_force_vsync`); cadencia por FIFO: a múltiplos de 60 (120/180/240) k = rate/60 presents por frame con alpha j/k; a 144/165 (no múltiplos) cadencia fraccionaria (cada present avanza la mezcla 60/rate frames de juego, el present de fin de frame fija alpha 1 y arrastra el sobrante al siguiente), evitando el reloj con jitter. `SH_INTERP_CADENCE=0` vuelve al reloj. Línea timeline retrace + latencia p95; `blend_static` (piezas sin pareja movidas con la cámara). Log present mode en `SH_GFX_INFO`.

## Linux real: tope de FPS, cámara lenta y menús (2026-11-30)
- Bazzite (Fedora 42), KDE Wayland, RTX 3070, monitor principal 180 Hz. Con 240 la interpolación (FIFO) daba k=4 a 180 presents/s: frames de 22 ms y 1 de cada 4 cortado = imagen a 3/4 de velocidad (la "cámara lenta" con contador a 180). Linux limita la tasa al refresco de la pantalla (`aurora_display_refresh_hz` + `interp::update_rate`); 240 en 180 Hz va a 180 con k=3, juego a 60 ticks/s en 60/120/180/240. Windows sin cambios.
- Selección de historia: render 7,6→6,6 ms/frame (snapshot construido en sitio), pace_present con tope 14 ms en Linux: presents fuera de ritmo 28,7→1,2 por segundo.
- Nueva opción Otros > "Saltar logos y pantalla de inicio" (`skip_intro`, `SH_SKIP_INTRO=1`): menú principal a 6,5 s, carga la partida como a mano y nunca crea archivo nuevo. debugHeroes también en Linux (`--team/--stage`, `SH_DBG_STAGE`).

## Geometría que salta a >60 FPS (2026-12-01)
- Visto de primera mano: debugHeroes directo a fase, interpolación a 144, `SH_BURST` (cada present, también intermedios). Hang Castle: en las imágenes intermedias el cuenco dorado de los pebeteros se separaba del poste y volaba hasta 280 unidades.
- Detector `SH_INTERP_JLOG=1` (`interp_jumps.log`): grietas (piezas con la misma matriz final y origen distinto) y emparejados con la copia equivocada; índice de captura burst en cada línea (`aurora_burst_frame`).
- Arreglo en `aurora_interp.cpp`: emparejado en 2 pasadas (exactas primero), consenso por objeto (`Entry::mfix`, origen que mejor encaja con la cámara), piezas sin pareja unidas a su objeto aunque la matriz normal difiera. 14 fases: grietas 0 (antes hasta 4000 por pasada en Casino Park / Bingo Highway). `SH_INTERP_NOFIX=1` para comparar.
- Pruebas: `SH_WINDOW_RECT=x,y,w,h` crea la ventana directamente en esa posición (pantalla derecha, sin pasar por la principal). En pantalla de 60 Hz la interpolación no muestra intermedias (tope al refresco); `SH_INTERP_JLOG` sigue contando grietas.
- Bajadas de presents/s (100-135 a 144) vistas en el barrido eran por compilar Linux a la vez: medido solo, Lost Jungle y Egg Fleet a 144 fijos (solo baja la primera muestra, la carga).
- Arranque con mando Bluetooth roto (#85): SDL arranca sin DirectInput; sonda DirectInput en hilo con límite de 3 s y reinicio de mandos solo si ve mandos que SDL no tiene. Ini `directinput = auto/on/off`. Ventana 42 s → 1,9 s con el DualSense del usuario.
- Saltos de geometría: barrido extra con Dark, Rose y Chaotix (8 fases): 0 grietas.

## Fuente HD en atlas con memoria vieja (#90, 2026-12-01)

- Al salir de una fase, "Continuar sin guardar" se veía con la letra original.
- Causa: el juego llena el atlas de texto 512x512 en orden de lectura solo con las letras que usa; el resto del
  buffer queda con lo que hubiera (ruido de la fase). 11 letras de 483 celdas: no pasaba la regla de 1/3.
- Arreglo: se acepta también una racha inicial de >= 3 letras; el ruido detrás se copia 4x sin suavizar (barato).
- Prueba: debugHeroes `--team 0 --stage 2` + `SH_DBG_EXIT_FRAMES=300`, captura ~10 s.

## v0.9.0 (2026-12-01, publicada)
- Candidata a 1.0. Junta 0.8.4 local (fuente HD/iconos Linux, saltar intro, perf) + interpolación por objeto,
  sonda DirectInput 3 s, accesos directos Linux, fuente HD con memoria vieja (#90).
- Paquetes: zip PC (`dist/pkg090`, script de staging para no tocar dist del usuario), tar.gz y AppImage Linux.
- Probado antes de publicar: Windows testdist arranca hasta diálogos de tarjeta en HD; Linux Xvfb hasta título.

## v0.9.0 resubida (2026-12-01)
- Mismo número de versión, assets de la release v0.9.0 sustituidos y tag movido (pedido usuario: nada de 0.9.1).
- #92: la regla de racha de #90 dejaba "Save successful" con letras perdidas. Ahora la racha debe empezar en la celda (0,0)
  y contener todas las letras reconocidas. Verificado en inglés y español.
- #93: pupilas blancas al correr a >60 FPS. El consenso por objeto elegía el origen de menos movimiento; ahora voto
  mayoritario por vértices. Barrido de grietas sigue a 0.
- #91 (equipo personalizado, en curso): `wrap_fn_8009319C` evita el crash del Team Blast con equipo mixto (no cambia
  nada en equipos normales). debugHeroes `SH_DBG_TEAMKINDS=a,b,c` cambia los 3 personajes del equipo elegido.

## Equipo personalizado: caras del HUD (#91, 2026-12-01)
- `custom_team.cpp` + wrap `fn_800C731C` (carga del HUD): las caras de formación, el retrato de vidas y las caras del HUD de jefes
  de cada hueco con personaje de otro equipo se sobrescriben en memoria guest con las de su equipo (texturas leídas de los .one).
  La caché de texturas va por contenido: se ve desde el siguiente dibujo. Probado en Seaside Hill y Egg Hawk.
- Batallas contra equipo (17/20): dos veces el mismo personaje crasheaba la carga. El personaje que entra deja en su equipo
  el miembro sustituido; el HUD del rival también cambia de caras.
- debugHeroes: selector inicio / F9 con Speed / Fly / Power (debugHeroes.ini).
- Opciones PC > Otros > "Custom Team": panel con SPEED / FLY / POWER, cara de cada personaje en el aro con ala del HUD
  (texturas del disco). Ajuste `custom_team_speed/_fly/_power` en SonicHeroes.ini. Se aplica en el ctor de equipo
  (`fn_8009DFE0`), tabla restaurada después; debugHeroes tiene prioridad. Fases 22/23/24 (jefes finales: el personaje ajeno no se crea, crash) quedan sin cambios.

## 0.9.1: reportes de Steam Deck (2026-12-01)
- Subtítulos revueltos a >60 FPS (#96). Las letras de subtítulos de escenas y pistas son quads planos a z=-3 con
  z LEQUAL: no entraban en el detector HUD (pide ALWAYS) y la interpolación las mezclaba como 3D, emparejando letras
  distintas. Ahora gxcore marca `DrawPlan::flat_text` (hoja de texto C4/C8 256/512, todos los vértices a la misma z
  de vista, cerca de la cámara) y la banda de fondo; nunca se mezclan. Además el frame grabado se dibuja hasta un
  frame después: las hojas de texto se copian al grabar (`snap_textures`) para no leer la frase siguiente.
- Escenas desfasadas de la voz a >60 FPS con GPU lenta (#96): con interpolación, el hilo de render retenía al
  juego (llvmpipe, 120 pedidos: juego ~30 fps, la voz a tiempo real). Guardia de ritmo (`pace_guard`,
  aurora_interp.cpp): juego <54 fps 3 s seguidos sin tirones = interpolación desactivada hasta la siguiente fase;
  presents <90 % de lo que pide la cadencia 2 s = tope al ritmo medido (pantallas cuyo refresco no se detecta).
  Decisiones al log ("interpolacion ..."). `SH_INTERP_NOGUARD=1` la apaga para pruebas.
- Fondo de subtítulos (translúcido/negro): la banda era copia del draw de la primera letra, con su textura y
  paleta; resolverla así estropeaba la sombra de algunas letras (cajas oscuras tras "Destrucci", "¡") y las frases
  de Omega salían revueltas, también a 60. Ahora la banda va sin textura ni profundidad. Matriz Linux (120 forzado,
  cada present): es/en/de/fr/it, translúcido/negro, fuente normal/HD, limpia.
- Pruebas con audio silencioso: los drivers `disk`/`dummy` de SDL consumen más lento que tiempo real y la espera
  de `aurora_backend_audio_push` (cola >250 ms) frenaba todo el juego (vídeos a 10-20 fps). Con dispositivo real
  (volumen 0): 30 fps estables, 0 esperas. `DOL_AUDIO_NOTHROTTLE=1` (solo pruebas) vacía la cola en vez de esperar.
- Pipelines fallidos: antes quedaban nulos para siempre (draws saltados hasta reiniciar: posible vídeo negro con
  sonido); ahora se reintentan hasta 3 veces.
- Vídeos prerenderizados (#95): nunca interpolados (`MovieLoaded()`), dos formatos: 4:3 GameCube con bandas
  (opción "Vídeos y menús en 4:3") o estirado a la ventana (antes: zoom con recorte). Log "video: ..." avisa de
  segundos sin fotogramas nuevos y resume cada vídeo.
- debugHeroes: reproductor de vídeos `--movie all|N|a,b` o `SH_DBG_MOVIE` (+ `SH_DBG_MOVIE_LOOPS`): sale del menú,
  convierte cada cambio de modo (wrap `SetModeSwitch`) en modo 5 con el vídeo siguiente (`0x803EC344`), y cierra
  al acabar. "all" = los 22 .sfd del disco (índices de `MOVIE_PLAY::MovieLists`).
- Pruebas: tarjeta limpia `build/testdist/saves_clean`, historia de Shadow (Team Dark), Linux Xvfb (`dark.sh`),
  cada present capturado y escaneado (`subscan.py`: máscara de texto blanco con sombra, transiciones).

## 0.9.1: vídeos, finales, ojos y release estable a 60 (2026-12-01)
- **Release estable solo a 60 FPS y sin Equipo personalizado** (decisión del usuario): `SonicHeroes.exe` fija 60
  (`ApplyFrameRate`) y el menú no muestra FPS ni Custom Team (punteros nulos); `custom_team.cpp` ignora
  `custom_team_*`. Todo con `#ifdef SH_DEBUG_TOOLS`: debugHeroes conserva >60 y equipos. El ini guarda los valores.
- **Vídeos negros / bandas blancas / texturas viejas (#108-#112)**: `g_texHashHold` (reutilizar hashes entre
  presents de un mismo frame) quedaba activo al apagar la interpolación; las texturas reescritas en el sitio
  (vídeos, CGI del final) no se volvían a decodificar. Se limpia en `interp::set_active`.
- **Cuelgue al final de historia en cadena de eventos (#108)**: malloc del búfer de vídeo fallaba por
  fragmentación (solo en orden artificial de pruebas); el reproductor de eventos sale del modo historia al acabar.
- **Imagen fija "Try another story!" estirada (#113)**: 1024x512 C8 orto en 4:3 con bandas; contador
  `g_still_draw_count` mantiene las bandas negras. Bandas también en la cola de créditos (#115) y desde el arranque
  (logo SEGA, #124).
- **Velocidad de créditos** medida correcta (tabla del juego); el vídeo de créditos no lleva nombres (normal).
- **>60 FPS (solo debugHeroes)**: pupila gemela comparte pareja (ojos blancos al correr, mispairs 15 -> 0),
  desempate por vértices entre copias en el mismo sitio, `reshaped` (3/4 de vértices saltando) para rayos, luz del
  walkie (`rsnap`), y la guardia de ritmo reintenta tras 10-160 s (antes quedaba a 60 todo el nivel tras un tirón).
- debugHeroes Windows lee `SH_DBG_TEAM`/`SH_DBG_STAGE` del entorno además de `--team/--stage`.
- **Ritmo a 60 más estable** (aurora_gx_thread.cpp `pace_wait`): un retrace perdido suelto ya no apaga el pacing 1 s (solo 2 frames); 3 en 60 frames sí (carga). PC cargado: frames con pacing 38 -> mayoría; con 18 procesos quemando CPU: 0 -> 364 de 1079, desviación 7,2 -> 4,7 ms. Medido con `SH_PACE_LOG` (paceana.py).

- **Vídeos y menús en 4:3 por separado**: opción `pillarbox_2d` ("Vídeos en 4:3") y nueva `menus_4_3` ("Menús en 4:3"), las dos sí por defecto.
  - Menús 4:3 (sin nivel cargado): todo el 2D uniforme y centrado, 3D hor+ tapado por bandas negras; niveles, carga y cinemáticas siguen 16:9.
  - Logos de arranque (640x480) siempre 4:3 con bandas; vídeos y "Try another story!" siguen la opción.
  - Con vídeos estirados y menús 4:3 no hay bandas sobre el vídeo; el logo Dolby (no es imagen fija) conserva las suyas (antes salían blancas).
  - Bandas de logos dibujadas por aurora en el mismo fotograma que el logo (`aurora_set_logo_counter`), sin retención: volver a los logos desde el menú (B) ya no enseña bordes blancos y Press Start ya no arranca con bandas.
  - Quitados los 30 fotogramas de bandas forzadas al arrancar (arreglo antiguo #124): con skip_intro tapaban el primer segundo de PRESS START.
- **Saltar logos** (`skip_intro`): la opción solo salta los logos y se queda en PULSA START. Ya no pulsa START ni carga la partida; eso queda solo para pruebas con `SH_SKIP_INTRO`.
- **Ritmo 60 FPS**: revertida la pausa corta (2 fotogramas) tras un retrace perdido; medía mejor con el PC cargado pero en juego se notaba peor. Vuelve la pausa de 1 s.
- **Análisis de latencia a 60 (Seaside Hill, equipo por defecto)**: fotogramas 16,67 ms ±0,2, ninguno >20 ms. Ciclo del juego: retrace → 2-3,3 ms de trabajo → GXCopyDisp (presentación) → tokens de dibujo → ~7 ms espera al siguiente retrace. Render listo 0,15 ms tras la entrega; en pantalla ~5 ms tras el retrace. Hilo del juego ~6,5 ms ocupado por fotograma (18 % bucle ocioso SelectThread, ~25 % girando en tokens de RenderWare, ~8 % audio DSP). Trazas nuevas: `SH_FRAME_TRACE=<s>` (frametrace.log) y columna `handed` en pace.log. Adelantar tokens tras la presentación (`SH_EARLY_FENCES=1`) no mejora nada medible: desactivado por defecto.
- **CPU para PCs flojos (1)**: el hilo del juego ya no gira esperando los tokens de dibujo de RenderWare (`fn_801B2894` envuelta, `sh::IdleForGpu`): duerme hasta que el render completa la valla (máx. 0,25 ms, nunca pasado el siguiente evento de dispositivo). El bucle ocioso cede la CPU cuando el siguiente evento está a <0,2 ms. Seaside Hill, equipo por defecto: hilo del juego 6,9 → 4,2 ms por fotograma (−39 %); presentación 5,3 → 4,9 ms tras el retrace. `SH_GPU_SPIN=1` vuelve a girar.
- **CPU para PCs flojos (2)**: el hilo de render decodificaba los vértices GX vértice a vértice, con un `switch` de tipo y formato por cada componente (30-37 % del hilo de render). Ahora decodifica atributo a atributo: cada atributo está en el mismo sitio de cada vértice, así que se recorre una vez por todos los vértices con el formato fijado en compilación (`decode_fixed<F>`, `dispatch_format`). Resultado idéntico bit a bit (`SH_VERTEX_DECODE=2` compara ambos: 5 M draws, 0 diferencias). En Seaside Hill: muestras de decodificación −46 %, muestras del hilo de render −20 %. `SH_VERTEX_DECODE=1` vuelve al decodificador antiguo.
- Descartado: dormir también en los huecos cortos antes de un bloque de audio. Los temporizadores de alta resolución de Windows despiertan ~0,4 ms tarde (máx. 1,3 ms), así que no se nota ganancia. Bajar el umbral de sueño para todo atrasa el retrace y empeora la regularidad (sd 0,15 → 0,9 ms).
- perf.log (`SH_PERF_AVG=1`) añade la CPU real del hilo del juego y del proceso por segundo (`cpu hilo X% proceso Y%`).

- **Cargas**: `memcpy` y `memset` del juego (MSL) van nativos (`[wrap]`, `hle.cpp`) cuando ambos rangos están en MEM1; si no, la rutina original. Eran ~7 % del hilo del juego al cargar una fase. Story → Seaside Hill: suma de tirones de la carga 182 → 151 ms (media de 3). El tirón que queda (~85 ms) es el fotograma en que se enlaza el módulo de la fase, con la pantalla aún en negro tras el vídeo; la pantalla de carga va a 58-60 fps. `SH_GUEST_MEMCPY=1` usa las rutinas del juego.

- **Fuente HD en "Save successful" y selección de partida**: con memoria vieja en el atlas (28 letras de 483 celdas), la regla exigía que todas las letras estuvieran en la racha inicial, así que el atlas entero se quedaba con la letra original aunque `hd_font = true`. Ahora basta con que empiece por >= 3 letras. Las celdas no reconocidas hasta la última letra se suavizan; las de detrás (memoria vieja que el juego no muestrea) se copian 4x.

- Linux (WSL, Xvfb, Vulkan por software lavapipe: no hay ICD de GPU en WSL): Seaside Hill funciona con los cambios; decodificador nuevo vs viejo: hilo del juego 4,17 → 3,97 ms, 40,5 → 42,1 fps (limitado por el render por software, 1 pasada). No representa Linux real con GPU.

- Linux en WSL2 con GPU real: Mesa 24.3.4 compilado solo con dzn (Vulkan sobre D3D12, `/opt/mesa-dzn`, x11+wayland). Parche local: `fullDrawIndexUint32 = true` y `maxDrawIndexedIndexValue = UINT32_MAX` (Dawn exige índices de 32 bits completos; D3D12 los tiene). Arranque: `VK_ICD_FILENAMES=/opt/mesa-dzn/share/vulkan/icd.d/dzn_icd.x86_64.json LD_LIBRARY_PATH=/usr/lib/wsl/lib SDL_VIDEO_DRIVER=wayland`. Con X11 (XWayland) presentar cuesta mucho (20-36 fps); con Wayland 53-58 fps en ventana 1280x960 en WSLg. Sin pantalla (Xvfb) el juego da 60 estables: hilo del juego 3,2 ms, render 6 ms.

## v0.9.1 (2026-12-02, publicada)
- CPU para PCs flojos (espera a GPU sin girar, decodificación de vértices, memcpy/memset nativos), vídeos y menús 4:3 por separado, logos siempre 4:3, "Saltar logos" solo logos, sin bordes blancos/negros al volver a la intro, ritmo 60 FPS de 0.9.0, fuente HD en "Save successful" y selección de partida. Commit a82f4a0, tag v0.9.1, paquetes en dist\pkg091 y dist-linux.

- Instalaciones limpias al actualizar (override 0.9.1): el juego ya no escribe en custom\ (solo del jugador). Lo generado desde el disco (menu_text, acentos HD, botones/iconos) va a cache\ junto al exe; cache\version.txt guarda la versión y si no coincide cache\ se borra entera y se rehace. Orden de carga: custom\ -> pak -> cache\. Lo que versiones anteriores generaron en custom\ (hd_font_accents.png, menu_text\) se mueve una vez a custom\_generado_antiguo\ (se renombra, nada se borra). Paks y programa los reemplaza el actualizador.

## v0.9.3 (2026-12-03, publicada)
- Issue #2: pantalla negra para siempre tras ~30-60 min de juego. La secuencia de paquetes del renderer (uint32) daba la vuelta y el sink de streaming, que nunca se resetea, rechazaba todos los frames. Comparación circular en `render_sink.cpp`. Commit 2c23947, tag v0.9.3, paquetes en dist\pkg093 y dist-linux. Construida sin los cambios de Super Sonic en curso (stash + ppc regenerado).

## v0.9.2 (2026-12-02, publicada)
- Issue #1 (crash special stages por buffer de staging lleno) arreglado, caché de geometría persistente en GPU (subida por frame 6-9 MB -> 0,2-1 MB en special stages), vértice 88 B (binormal/tangente half). Tag v0.9.2, paquetes en dist\pkg092 y dist-linux.

## Caché de geometría persistente (2026-12-02, publicada en 0.9.2)

El buffer de vértices podía llenarse porque el renderer subía a la GPU, cada frame, todos los vértices decodificados (96 B cada uno) aunque fueran geometría estática. Ahora cada draw cuyos bytes finales (vértices + índices) se repiten frame a frame se sube una sola vez a un buffer persistente y se dibuja desde ahí.

- Clave: hash XXH3 del contenido exacto: un acierto dibuja exactamente lo mismo que una subida. El movimiento va en las matrices (uniforms), que se siguen subiendo cada frame.
- ~90 % de los draws se repiten. Special stage: de 6-9 MB subidos por frame a 0,2-1 MB. Etapa 10: de 3 MB a 0,14-1 MB.
- Copias a la caché al final del frame en el hilo del render worker; dos generaciones en dos mitades (48 MB vértices + 12 MB índices de VRAM).
- `SH_GEOM_CACHE=0` la desactiva para comparar. `SH_DECODE_PROF=1` escribe decodeprof.txt (tiempos del hilo de render) y cacheprof.txt (aciertos, MB subidos/evitados).
- Probado Windows y Linux, a 60 y con interp 180, etapas normales y special stages: imagen igual, 0 avisos, 0 crash.

## Issue #1: special stages, buffers de staging (2026-12-02, publicada en 0.9.2)

- Crash del jugador (Linux, 0.9.0 con interpolación a 180): `abort()` en `ByteBuffer::resize` (buffer de staging mapeado, no crece) desde `gfx::push` ← `submit_draw_plan` ← `interp::pump`. Simbolizado con `addr2line` sobre el binario de la release 0.9.0 (`strip --strip-debug` deja la tabla de símbolos). 0.9.1 a 60 lo confirma el jugador como arreglado.
- Medido (perf.log `buf v% u% i% s%`, pico por segundo): vértices 35-66 % de 12 MB en etapas de acción, 85-100 % en special stages (stage40D, ~100k vértices/frame); uniforms <= 4 % de 24 MB, índices <= 6 % de 8 MB.
- Cambios: `push()`/`map()` sin abort (descartan el draw, `g_pushOverflow`); `gfx::frame_open()` en copia EFB y `submit_draw_plan` (crash al cerrar con null+0x48); textura/copia no resoluble ya no rechaza el frame entero ("BP register handler rejected"); vértice gxcore 120 -> 96 B (colores RGBA8 empaquetados, atributo `Unorm8x4`, sin pérdida: GX da 8 bits por canal); buffers: vértices 12 -> 24 MB, uniforms 24 -> 12 MB (misma RAM de staging).
- Verificado: imagen idéntica antes/después (Seaside Hill, special stage 30), sin crash al cerrar ni en special stages 30/33 con y sin interpolación (Linux lavapipe y dzn).

## Super Sonic en vivo con L1 (#129, 2026-12-01)

- debugHeroes: L1 / F2 en fase transforman Sonic <-> Super Sonic sin recargar.
- Super se construye una vez en segundo plano con el constructor del juego (fase 24 fingida) desde el disco del jugador; nada empaquetado.
- Cada cambio intercambia modelo, texturas, clump, jerarquías, huesos, aura y tabla de animaciones; los clumps se sacan/meten del RpWorld (`sub_8003CB38`/`sub_8003CB98`).
- Al volver a Sonic se mata el efecto Super `+0xA90`.
- Verificado con capturas contra equipo Super real: malla, pose, vuelo con Tails, power, 28 cambios sin crash. Windows + Linux.
- Arreglado cuelgue al transformarse (truco aéreo tras homing, o tras ~60 cambios): la caché de animaciones se libera bien y las mezclas se reinician.
- Super usa las piruetas de anillo arcoíris de Sonic (`sn_jump_tric_a/b/c`) adaptada a su esqueleto en tiempo real; claves en ARAM solo-host. Nada empaquetado.
