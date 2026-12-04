# Builds the shareable folder dist\SonicHeroes (+ dist\SonicHeroes-PC.zip).
# Contains only the recomp program and its libraries: no game data, no saves, no settings.
# On first launch SonicHeroes.exe asks for the player's own disc image and exports it to game\.
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$bin = Join-Path $root "build\main\bin"
$out = if ([System.IO.Path]::IsPathRooted($Out)) { $Out } else { Join-Path $root $Out }
$zip = Join-Path (Split-Path -Parent $out) "SonicHeroes-PC.zip"

if (Test-Path $out) {
  # Keep a tester's own game\ / saves\ if this folder was already used; replace only program files.
  Get-ChildItem $out -File | Where-Object { $_.Extension -in ".exe", ".dll", ".txt", ".pak" -or $_.Name -in "initial_pipeline_cache.db", "recomplauncher.json" } | Remove-Item -Force
} else {
  New-Item -ItemType Directory -Force $out | Out-Null
}

$files = "SonicHeroes.exe", "SDL3.dll", "webgpu_dawn.dll", "dxcompiler.dll", "dxil.dll", "libpng16.dll", "zlib1.dll"
foreach ($f in $files) { Copy-Item (Join-Path $bin $f) $out }
# Pipeline seed (GX state configs only): compiled in the background
# at every launch and by the launcher's "--precompile" step, so menus and stages don't wait for shaders.
Copy-Item (Join-Path $root "assets\pipelines\initial_pipeline_cache.db") $out
# RecompLauncher (recomplauncher.com): install, settings and saves of this build, read from the zip's top level.
Copy-Item (Join-Path $root "recomplauncher.json") $out

# Our own default art (PC Settings logo/title, button icons): assets\pak -> SonicHeroes.pak.
$py = "C:\Users\alexa\AppData\Local\Programs\Python\Python311\python.exe"
if (-not (Test-Path $py)) { $py = "python" }
& $py -I (Join-Path $PSScriptRoot "make_pak.py") (Join-Path $out "SonicHeroes.pak")
if ($LASTEXITCODE -ne 0) { throw "make_pak.py failed" }
# Launcher art: assets\launcher -> Launcher.pak.
& $py -I (Join-Path $PSScriptRoot "make_pak.py") (Join-Path $out "Launcher.pak") (Join-Path $root "assets\launcher")
if ($LASTEXITCODE -ne 0) { throw "make_pak.py failed" }

# App-local Visual C++ runtime so testers do not need the redistributable installed.
Copy-Item (Join-Path $root "assets\pak\fonts\OFL-Nunito.txt") $out  # license of Nunito (SonicHeroes.pak)
Copy-Item (Join-Path $root "assets\pak\fonts\OFL-LiberationSans.txt") $out  # license of Liberation Sans (SonicHeroes.pak, Linux HD font)
$crt = Get-ChildItem "C:\Program Files\Microsoft Visual Studio\2022\*\VC\Redist\MSVC\*\x64\Microsoft.VC143.CRT" -Directory |
  Sort-Object FullName -Descending | Select-Object -First 1
foreach ($f in "msvcp140.dll", "msvcp140_atomic_wait.dll", "vcruntime140.dll", "vcruntime140_1.dll") {
  Copy-Item (Join-Path $crt.FullName $f) $out
}

@"
Sonic Heroes - recompilacion nativa para PC (G9SE8P, GameCube USA)

Requisitos: Windows 10/11 de 64 bits, GPU con DirectX 12.
No incluye el juego. Necesitas tu propia copia del disco (ISO, RVZ, CISO, GCM, GCZ, WIA o nkit.iso).

Uso:
1. Ejecuta SonicHeroes.exe.
2. La primera vez pide la imagen del disco y la exporta a la carpeta game\ (junto al exe).
3. Despues arranca directamente.

Controles: mando (SDL) o teclado: WASD = stick, J = A, K = B, U = X, I = Y, Enter = Start, Q/E/R = Z/L/R.
Opciones PC (resolucion, graficos, interfaz, volumenes, idioma): en el menu Options del juego,
hexagono de las llaves (arriba a la derecha), o en la pausa de una fase: Opciones.
F11 o Alt+Enter = pantalla completa.

Archivos que se crean junto al exe:
- SonicHeroes.ini: opciones (se puede editar o usar Opciones PC > Guardar).
- saves\MemoryCardA.raw: tarjeta de memoria.

Partidas de Dolphin: si la tarjeta no tiene partida de Sonic Heroes, al arrancar se importa sola la
de Dolphin (Documentos\Dolphin Emulator\GC). Tambien: copia los .gci o la tarjeta MemoryCardA.USA.raw
de Dolphin a una carpeta import\ junto al exe y arranca (la tarjeta actual se guarda antes como
saves\MemoryCardA.raw.bak-fecha; lo importado se renombra a .importado).

Dos jugadores: con dos mandos, cada uno es un jugador. Teclado + mando: Opciones PC > Interfaz > Teclado =
Jugador 2. Pausa en 2 jugadores: tambien tiene Opciones.
- SonicHeroes.log: registro. Si algo falla, envia este archivo y di en que nivel y momento paso.
- renderer_errors.log: errores graficos (solo aparece si los hay). Si existe, envialo tambien junto al SonicHeroes.log.
Con RecompLauncher es igual: todo en la carpeta del juego (la carpeta recompdata\ es del launcher; el juego no la usa).

Partidas de Dolphin: si la tarjeta no tiene partida de Sonic Heroes, en el primer arranque se importa sola
la de Dolphin (Documentos\Dolphin Emulator\GC; solo una vez). Tambien: copia los .gci o la tarjeta
MemoryCardA.USA.raw de Dolphin a una carpeta import\ junto al exe y arranca (la tarjeta actual se guarda
antes como saves\MemoryCardA.raw.bak-fecha; lo importado se renombra a .importado).

Dos jugadores: con dos mandos, cada uno es un jugador. Teclado + mando: Opciones PC > Interfaz > Teclado =
Jugador 2 (sin mando conectado el teclado sigue siendo el jugador 1). La pausa de 2 jugadores tambien
tiene Opciones.

Mods (carpeta mods\ junto al exe, una subcarpeta por mod, tal cual se descomprime de GameBanana):
- Packs de texturas de Dolphin (archivos tex1_...dds/png, p. ej. Load\Textures\G9SE8P\...): se cargan solos.
  Los iconos de botones Xbox/PlayStation de los packs se ignoran (se usan los del recomp).
- Mods de archivos del disco (carpeta files\ o rutas como las del disco): sustituyen esos archivos.
  El codigo del juego (main.dol, *.rel) esta recompilado: los mods que lo cambian no aplican.
- Codigos Gecko en un .ini de Dolphin ([Gecko], [Gecko_Enabled]): funcionan los que escriben datos;
  los que parchean codigo o insertan ensamblador se desactivan (aparece en SonicHeroes.log).
- Activar / desactivar: Opciones PC > Mods (sin borrar nada). Los packs de texturas cambian al momento; los que
  cambian archivos del disco o codigos Gecko piden reiniciar el juego (sale un aviso).
  Tambien vale poner "_" delante del nombre de su carpeta. "Usar mods" = No los apaga todos.
- Si dos mods tocan lo mismo, gana el que va despues por orden alfabetico.

Arte propio: el del recomp va en SonicHeroes.pak (junto al exe, no lo borres) y se actualiza con el juego.
La carpeta custom\ de versiones anteriores ya no se usa (se ignora): puedes borrarla.
Lo que el juego genera desde tu disco va a cache\ y se rehace solo al actualizar.

Arte del launcher (carpeta launcher\ junto al exe):
- Por defecto van en Launcher.pak (junto al exe, no lo borres). Un archivo en launcher\ manda sobre el .pak.
- background.png (fondo 2240x1280), title.png (titulo 1000x300), character1-3.png (personajes 320x600).
- Edita o sustituye los PNG (se ajustan a su caja manteniendo proporcion; usa transparencia). Tambien vale .jpg.
- character1 = izquierda, character2 = centro (delante), character3 = derecha; title = logo arriba.
- Los archivos *_old.png u otros nombres se ignoran.
- Mientras background.png siga sin tocar, el fondo animado se mantiene.
- Para verlo con el juego ya instalado: SonicHeroes.exe --launcher (cerrar la ventana arranca el juego).
"@ | Set-Content -Encoding utf8 (Join-Path $out "LEEME.txt")

if (Test-Path $zip) { Remove-Item $zip -Force }
$items = Get-ChildItem $out -File | Where-Object { $_.Extension -in ".exe", ".dll", ".txt", ".pak" -or $_.Name -in "initial_pipeline_cache.db", "recomplauncher.json" }
Compress-Archive -Path $items.FullName -DestinationPath $zip -CompressionLevel Optimal
# RecompLauncher picks a release's files by OS and CPU words in the name: the same zip, named for it
# (the game's own updater keeps downloading SonicHeroes-PC.zip).
$ver = [regex]::Match((Get-Content (Join-Path $root "CMakeLists.txt") -Raw), 'SH_VERSION="([0-9.]+)"').Groups[1].Value
$rlzip = Join-Path (Split-Path $zip) "RecompHeroes-$ver-windows-x64.zip"
Copy-Item $zip $rlzip -Force
"carpeta: $out"
"zip:     $zip ({0:N0} MB)" -f ((Get-Item $zip).Length / 1MB)
"zip RL:  $rlzip"
