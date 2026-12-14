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
2. **Decodificación**, detrás de una interfaz `VideoSource` (abrir, info, siguiente fotograma YUV con PTS, PCM, buscar):
   - Base, siempre incluida: demuxer MPEG-PS + MPEG-1 de pl_mpeg (un .h, MIT, rápido, Windows y Linux iguales) y
     decodificador ADX propio. Cubre los 22 originales y los SFD de Xbox sin dependencias pesadas.
   - Opcional (fase 5): FFmpeg en DLL LGPL para MP4/MKV/WebM y códecs modernos. Si no está, los originales siguen.
   - Hilo propio: demux → colas acotadas por tiempo y memoria (vídeo YUV, audio PCM).
3. **Imagen**: textura propia en la GPU a la resolución real del vídeo, YUV→RGB en shader. En el juego queda un
   raster RW pequeño que identifica la textura; el render la sustituye (como las texturas HD). Sin decodificar RGBA8
   tileado cada fotograma. Aspecto: el del vídeo original (320×448 se ve como 4:3), bandas según ajustes.
4. **Audio**: PCM del clip a un stream SDL propio con el volumen de voz/música del juego. Reloj maestro = audio
   reproducido; sin audio, reloj monótono que se para en pausa. El juego sigue moviendo subtítulos y fundidos con el
   tiempo que le damos (vtbl de tiempo), así que la sincronía sale del mismo reloj.
5. **Archivos**: abrir por nombre lógico. Primero mods (precedencia de ModsEnabled, cualquier extensión, 64 bits,
   fuera de la FST), si no el disco. Fallo al abrir → registrar y volver a Sofdec con el original.

## Fases

1. RE exacto de cada envoltorio y de las entradas de vtable (argumentos, retornos, estados, tiempo en unidades del
   juego). Contadores de Sofdec en el log para comparar.
2. FFmpeg mínimo en Windows y Linux (build propio, solo lo necesario), reproductor nativo de SFD con audio.
3. Los 22 originales: teatro, finales, créditos, subtítulos es/en/jp, saltar, pausa, D3D12/Vulkan. Medir en equipo
   modesto (CPU limitada) y comparar con Sofdec.
4. Límites fuera: cualquier resolución, tasa y fps; >2 GiB.
5. Mods: SFD de Xbox, MP4/MKV/WebM, 1080p/4K/60 fps.
6. Tamaño de FFmpeg, aceleración por hardware si compensa, pruebas de regresión.
