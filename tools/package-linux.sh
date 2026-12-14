#!/usr/bin/env bash
# Linux package: dist-linux/SonicHeroes (+ dist-linux/SonicHeroes-Linux.tar.gz) from the build in
# SH_BUILD_DIR (default ~/shbuild). Only our files: binary, own art (.pak), pipeline seed list, licenses.
# The game data comes from the player's own disc (installer on first run).
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${SH_BUILD_DIR:-$HOME/shbuild}"
OUT="$ROOT/dist-linux/SonicHeroes"
mkdir -p "$OUT"
# Refresh only our files; game/, saves/, mods/, custom/ in an existing folder are the player's.
rm -f "$OUT/SonicHeroes" "$OUT/SonicHeroes.pak" "$OUT/Launcher.pak" "$OUT"/HDMenus_*.pak "$OUT/initial_pipeline_cache.db" "$OUT"/*.txt \
    "$OUT/recomplauncher.json"
cp "$BUILD/bin/SonicHeroes" "$OUT/"
strip --strip-debug "$OUT/SonicHeroes" 2>/dev/null || true
cp "$ROOT/assets/pipelines/initial_pipeline_cache.db" "$OUT/"
cp "$ROOT/recomplauncher.json" "$OUT/"  # RecompLauncher (recomplauncher.com) metadata
# Native movie player: minimal LGPL FFmpeg, dlopen'd next to the binary (rpath $ORIGIN); without it, Sofdec.
cp "$ROOT"/res/ffmpeg/linux/*.so.* "$OUT/"
cp "$ROOT/res/ffmpeg/COPYING.LGPLv2.1" "$OUT/LGPL-FFmpeg.txt"
python3 -I "$ROOT/tools/make_pak.py" "$OUT/SonicHeroes.pak" "$ROOT/assets/pak" --skip menu_words
HDPAKS=""
for d in "$ROOT"/assets/pak/menu_words/*/; do  # HD menu words, one pak per language (read on demand)
    l=$(basename "$d"); python3 -I "$ROOT/tools/make_pak.py" "$OUT/HDMenus_$l.pak" "$ROOT/assets/pak" --only "menu_words/$l"
    HDPAKS="$HDPAKS ./HDMenus_$l.pak"
done
python3 -I "$ROOT/tools/make_pak.py" "$OUT/Launcher.pak" "$ROOT/assets/launcher"  # installer + update window art and font
cp "$ROOT/assets/pak/fonts/OFL-Nunito.txt" "$ROOT/assets/pak/fonts/OFL-LiberationSans.txt" "$OUT/"
cat > "$OUT/LEEME.txt" <<'EOF'
Sonic Heroes (recompilación nativa) - Linux x86-64

Primera vez: ejecuta ./SonicHeroes y elige tu imagen de disco de Sonic Heroes USA (G9SE8P)
(también vale SH_DISC=/ruta/al/disco.iso ./SonicHeroes o dejar la imagen junto al ejecutable).
Los datos se copian a game/ junto al ejecutable. No se incluye nada del juego.

Requisitos: CPU con AVX2, GPU con Vulkan (Mesa o driver propietario), SDL usa X11 o Wayland.
Ajustes: SonicHeroes.ini (se crea al arrancar) u Opciones PC (menu Options del juego o pausa > Opciones).
Partidas: saves/. Caché de shaders: ~/.local/share/Sonic Heroes/.
Con RecompLauncher es igual: ajustes, partidas, mods y caché en la carpeta del juego (recompdata/ es del launcher).
Partidas de Dolphin: si la tarjeta no tiene partida de Sonic Heroes se importa sola la de Dolphin
(~/.local/share/dolphin-emu/GC o ~/.dolphin-emu/GC). También: copia los .gci o MemoryCardA.USA.raw a una
carpeta import/ junto al ejecutable (en la carpeta del juego con el launcher) y arranca.
Dos jugadores: con dos mandos, cada uno es un jugador; teclado + mando: Opciones PC > Interfaz > Teclado = Jugador 2.
EOF
# Flat like the Windows zip (RecompLauncher), every entry under ./: the in-game updater (0.9.3 on,
# updater.cpp) extracts with --strip-components=1, which only drops that ./.
tar -C "$OUT" -czf "$ROOT/dist-linux/SonicHeroes-Linux.tar.gz" \
    ./SonicHeroes ./SonicHeroes.pak ./Launcher.pak $HDPAKS ./initial_pipeline_cache.db \
    ./OFL-Nunito.txt ./OFL-LiberationSans.txt ./LEEME.txt ./recomplauncher.json \
    ./libavcodec.so.61 ./libavformat.so.61 ./libavutil.so.59 ./LGPL-FFmpeg.txt
ls -la "$ROOT/dist-linux/SonicHeroes-Linux.tar.gz"

# Release checksums: upload dist-linux/SHA256SUMS.txt as a release asset next to the tar.gz and
# paste the hashes in the release body. If possible, also sign it, e.g.
#   cosign sign-blob --output-signature SHA256SUMS.txt.sig SHA256SUMS.txt
# package-appimage.sh appends the AppImage hash to the same file: run it before publishing.
(cd "$ROOT/dist-linux" && sha256sum SonicHeroes-Linux.tar.gz > SHA256SUMS.txt)
echo "checksums: $ROOT/dist-linux/SHA256SUMS.txt"
