# Reproductor de vídeo nativo (diseño, dev)

Prioridad: los 22 SFD originales perfectos (imagen, audio, sincronía, subtítulos, créditos, fundidos) también en
equipos modestos, en Windows y Linux. Después: quitar los límites de GameCube. Por último: mods (SFD de Xbox como
prueba de compatibilidad, MP4/MKV/WebM). Ningún mod condiciona la arquitectura.

## Datos medidos (2026-12-14)

- Originales: MPEG-1 + ADX estéreo 32028 Hz. Cinemáticas 320×448 a 2-3 Mbps; intro `S1_Eng_GC.sfd` 640×448 a 4,2 Mbps.
- SFD de Xbox (pack GameBanana 395122): 720×480, ~15,5 Mbps, 4 pistas ADX.
- Tabla `MOVIE_PLAY::MovieLists` @0x8028CC38, 29 entradas × 0x18: +0 nombre, +8/+C 640×448 (no fiable), +0x10 perfil
  de Sofdec (0 = trabajo 512×512, 1 = 1024×512), +0x14 fin de historia. Perfil 1: 25-28 (intro, S1_Jp, TGS).
- Xbox E0300 en su entrada (15, perfil 0): 0 fotogramas, negro. El mismo archivo en la entrada 25 (perfil 1): 30 fps.
  El negro del mod es el límite de reserva de Sofdec.
- En este PC la intro va a 30 fps con los hilos casi ociosos. El 13 fps del issue es su equipo (CPU sin confirmar).

## Frontera juego / Sofdec en movieD (REL 17, código en sub_904xxxxx)

Código del juego: REL 0x0-0x2954. Librería CRI: desde 0x2954 (sfx*, mw*, sfd*). Las llamadas directas del juego a la
librería salen solo de estos envoltorios (objeto película `M`, handle MWPLY en `M+0x1C`):

| REL   | Papel (provisional)                          | Llama a CRI |
|-------|----------------------------------------------|-------------|
| 0x5E8 | crear: dimensiones según perfil, reserva     | 0x552CC, 0x57A0C, vtbl+0x134 |
| 0x7B4 | abrir y arrancar por nombre                  | 0x58480 |
| 0x318 | cada frame: fotograma nuevo → textura RW     | 0x511BC (GetCurFrm), 0x538E4, 0x53EE0 (conversión a ARGB8888 en el raster), 0x505E4 (RelCurFrm), vtbl+0x20 |
| 0x1B8 | igual que 0x318 sin consultar fotograma      | 0x538E4, 0x53EE0 |
| 0x528 | vtbl+0x28                                    | |
| 0x558 | destruir handle (vtbl+0x14) y otros dos      | |
| 0x790 | cerrar librería                              | 0x58214 |
| 0x8E0 | destruir todo                                | vtbl+0x14, 0x58214 |
| 0x9C0 | limpiar M+0..+0x18                           | |

Llamadas por vtable del handle (`LD(LD(M+0x1C)+off)`): +0x14, +0x20, +0x28, +0x2C (estado; desde 0xCF4, 0x1340).
Textura: 0x318 crea con RW un raster de 32 bpp en potencia de 2 (1024×512 / 512×512), RwTexture en `M+0`, raster en
`M+4`; CRI convierte YUV→ARGB en CPU dentro del raster y el render lo vuelve a decodificar (RGBA8 tileado). Doble coste
en CPU por fotograma.

## Arquitectura

1. **Sustituir los envoltorios, no la librería.** HLE de 0x5E8, 0x7B4, 0x318, 0x1B8, 0x528, 0x558, 0x790, 0x8E0 y de
   las entradas de vtable que use el juego. El handle de `M+0x1C` apunta a un objeto nuestro en memoria del juego cuyo
   vtable son solo funciones nuestras: nunca llega una llamada a CRI. Sofdec queda intacto como alternativa (ini).
2. **Decodificación**: FFmpeg 7.1.1 propio, LGPL, solo lo necesario (demuxer mpegps/mpegvideo/adx, decodificadores
   mpeg1video/mpeg2video/adpcm_adx), en DLL/.so cargados en tiempo de ejecución (`runtime/src/movie_source.cpp`,
   `tools/build_ffmpeg.sh`, binarios en `res/ffmpeg`). Sin ellos, Sofdec. ~1,8 MB por plataforma.
   pl_mpeg descartado: desincroniza en los 10 SFD de cuantizador 1 (E0004, E0012, E0017, E0109, E0117, E0200, E0209,
   E0212, E0217, E0309) aunque el flujo demuxado es idéntico. `tools/sfdtest.cpp` comprueba los 22: imagen igual a
   FFmpeg, audio bit a bit, 0,25-0,6 ms por fotograma (intro). Tiempo del SFD = índice / 29,97 (sus marcas se repiten).
   Más adelante, los formatos modernos se añaden al mismo build.
3. **Imagen**: textura propia en la GPU a la resolución real del vídeo, YUV→RGB en shader. En el juego queda un
   raster RW pequeño que identifica la textura; el render la sustituye (como las texturas HD). Sin decodificar RGBA8
   tileado cada fotograma. Aspecto: el del vídeo original (320×448 se ve como 4:3), bandas según ajustes.
4. **Audio**: PCM del clip a un stream SDL propio con el volumen de voz/música del juego. Reloj maestro = audio
   reproducido; sin audio, reloj monótono que se para en pausa. El juego sigue moviendo subtítulos y fundidos con el
   tiempo que le damos (vtbl de tiempo), así que la sincronía sale del mismo reloj.
5. **Archivos**: abrir por nombre lógico. Primero mods (precedencia de ModsEnabled, cualquier extensión, 64 bits,
   fuera de la FST), si no el disco. Fallo al abrir → registrar y volver a Sofdec con el original.

## RE de Astra (ENTREGA_AGENTE/08_auditoria_astra/fmv/01-03)

- vtable de H: +14 destruir, +18 StartFname(H,nombre), +1C parar, +20 GetStat (3 fin, 4 error → 0318 devuelve 0),
  +24 GetTime(H,&cuenta,&escala), +28 pausa(H,on), +2C volumen(H,int, -960 en créditos).
- Subtítulos y música: M+0x94 = número del fotograma presentado (F+20); 0318 lo copia con F (0x4C bytes a M+74).
  Música por cruce de umbral (id 4: 720, 9: 1130, 14: 790, 19: 1250, 24: 1700). Créditos: contador propio por tick.

## Fases

1. RE exacto de cada envoltorio y de las entradas de vtable (argumentos, retornos, estados, tiempo en unidades del
   juego). Contadores de Sofdec en el log para comparar.
2. FFmpeg mínimo en Windows y Linux (build propio, solo lo necesario), reproductor nativo de SFD con audio.
3. Los 22 originales: teatro, finales, créditos, subtítulos es/en/jp, saltar, pausa, D3D12/Vulkan. Medir en equipo
   modesto (CPU limitada) y comparar con Sofdec.
4. Límites fuera: cualquier resolución, tasa y fps; >2 GiB.
5. Mods: SFD de Xbox, MP4/MKV/WebM, 1080p/4K/60 fps.
6. Tamaño de FFmpeg, aceleración por hardware si compensa, pruebas de regresión.

## Enganche, fase 1 (rama video-nativo, desde main 0.9.6)

Objetivo: los originales sin Sofdec ni límites de CPU, con el mismo render que hoy. Fase 2: textura propia sin
límite de resolución.

- `config/recomp.ini` [wrap] de movieD (nombre = fn_17_<vaddr - 0x904000FC>): fn_17_4EC (005E8 crear),
  fn_17_21C (00318 cada tick), fn_17_7E4 (008E0 destruir). 007B4 (fn_17_6B8) se queda original (init de CRI,
  equilibrado con 90458214 en 008E0).
- Crear nativo (`wrap_fn_17_4EC`): abre el archivo con `movie::Source` (mods primero, luego disco). Si falla, la ruta
  original. Si va: limpia M+40..6F, M+54=1, reserva un bloque pequeño con el asignador del juego
  (r3 = tamaño, r4 = *0x8042C9A4, llamada a *(r4+0x134); liberar: r3 = puntero, *(r4+0x138)) y lo guarda en
  M+58/M+C0, así el 008E0 original lo libera. Dentro del bloque: H falso (H+0 = vtable, H+8 = estado) y la vtable,
  con entradas a direcciones registradas en `g_func_extra` (funciones nativas): +14 destruir, +18 start (1),
  +1C parar, +20 estado (1 sigue, 3 fin, 4 error), +24 tiempo (cuenta, escala), +28 pausa, +2C volumen
  (unidades de 0,1 dB; -960 silencio). M+1C = H. M+14 como el original.
- Cada tick (`wrap_fn_17_21C`): si M no es nativo, original. Si lo es: fotograma que toca según el reloj de audio.
  Si hay uno nuevo: raster/textura RW como el original (sub_801A19D4(w2, h2, 0x20, 4) → M+4, sub_801A4874(raster)
  → M+0, potencia de 2 de las medidas), bloquear (sub_801A1AC8(raster, 0, 9) → píxeles), escribir RGBA8 en
  teselas GX 4×4 (bloque de 64 bytes: AR×16 y GB×16), desbloquear (sub_801A16A0). Copiar F falso a M+74..BF:
  F+8/C medidas (M+7C/80), F+1C 29970 (M+90), F+20 = índice del fotograma (M+94, subtítulos y música).
  Devolver 0 solo con estado 3/4, tras mostrar el último fotograma.
- Audio: SDL_AudioStream propio en el dispositivo del juego, volumen del juego × volumen +2C. Reloj = muestras ya
  sonadas (encoladas − SDL_GetAudioStreamQueued) / frecuencia; sin audio, reloj monótono. Pausa: parar el stream.
- Hilo de decodificación: cola de 3-4 fotogramas ya convertidos a teselas GX; el tick solo copia.
