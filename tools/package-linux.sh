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
rm -f "$OUT/SonicHeroes" "$OUT/SonicHeroes.pak" "$OUT/Launcher.pak" "$OUT/initial_pipeline_cache.db" "$OUT"/*.txt \
    "$OUT/recomplauncher.json"
cp "$BUILD/bin/SonicHeroes" "$OUT/"
strip --strip-debug "$OUT/SonicHeroes" 2>/dev/null || true
cp "$ROOT/assets/pipelines/initial_pipeline_cache.db" "$OUT/"
cp "$ROOT/recomplauncher.json" "$OUT/"  # RecompLauncher (recomplauncher.com) metadata
python3 -I "$ROOT/tools/make_pak.py" "$OUT/SonicHeroes.pak"
python3 -I "$ROOT/tools/make_pak.py" "$OUT/Launcher.pak" "$ROOT/assets/launcher"  # installer + update window art and font
cp "$ROOT/assets/pak/fonts/OFL-Nunito.txt" "$ROOT/assets/pak/fonts/OFL-LiberationSans.txt" "$OUT/"
cat > "$OUT/LEEME.txt" <<'EOF'
Sonic Heroes (recompilación nativa) - Linux x86-64

Primera vez: ejecuta ./SonicHeroes y elige tu imagen de disco de Sonic Heroes USA (G9SE8P)
(también vale SH_DISC=/ruta/al/disco.iso ./SonicHeroes o dejar la imagen junto al ejecutable).
Los datos se copian a game/ junto al ejecutable. No se incluye nada del juego.

Requisitos: CPU con AVX2, GPU con Vulkan (Mesa o driver propietario), SDL usa X11 o Wayland.
Ajustes: SonicHeroes.ini (se crea al arrancar) o F1 dentro del juego.
Partidas: saves/. Caché de shaders: ~/.local/share/Sonic Heroes/.
EOF
tar -C "$ROOT/dist-linux" -czf "$ROOT/dist-linux/SonicHeroes-Linux.tar.gz" \
    SonicHeroes/SonicHeroes SonicHeroes/SonicHeroes.pak SonicHeroes/Launcher.pak SonicHeroes/initial_pipeline_cache.db \
    SonicHeroes/OFL-Nunito.txt SonicHeroes/OFL-LiberationSans.txt SonicHeroes/LEEME.txt
ls -la "$ROOT/dist-linux/SonicHeroes-Linux.tar.gz"
