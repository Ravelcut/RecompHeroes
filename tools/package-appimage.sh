#!/usr/bin/env bash
# Linux AppImage: dist-linux/SonicHeroes-x86_64.AppImage from the build in SH_BUILD_DIR (default
# ~/shbuild). Same files as the tar.gz (binary, own art .pak, pipeline seed list, license), plus the
# shared libraries a minimal distro may lack. Nothing from the game: the player's own disc is
# exported on first run to game/ NEXT TO the .AppImage file (the image itself is read-only;
# plat::ExeDir() follows $APPIMAGE).
#
# Needs: patchelf (apt install patchelf) and appimagetool
# (https://github.com/AppImage/appimagetool, continuous release; APPIMAGETOOL=/path/to/it, default
# ~/.local/bin/appimagetool-x86_64.AppImage).
#
# Libraries: bundled only what is not part of every desktop (libpng, freetype and its bzip2 /
# brotli). glibc, libstdc++ / libgcc (a bundled copy older than the system's breaks Mesa), the
# Vulkan loader, GPU drivers, X11 / Wayland and audio come from the system. The binary finds the
# bundled ones through its rpath ($ORIGIN/../lib), not LD_LIBRARY_PATH, so the programs it starts
# (the zenity / kdialog disc picker) keep using the system's.
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${SH_BUILD_DIR:-$HOME/shbuild}"
TOOL="${APPIMAGETOOL:-$HOME/.local/bin/appimagetool-x86_64.AppImage}"
APPDIR="${TMPDIR:-/tmp}/SonicHeroes.AppDir"
OUT="$ROOT/dist-linux/SonicHeroes-x86_64.AppImage"
command -v patchelf >/dev/null || { echo "patchelf missing (apt install patchelf)"; exit 1; }
[ -x "$TOOL" ] || { echo "appimagetool missing: $TOOL"; exit 1; }

rm -rf "$APPDIR"
mkdir -p "$APPDIR/usr/bin" "$APPDIR/usr/lib"
cp "$BUILD/bin/SonicHeroes" "$APPDIR/usr/bin/"
strip --strip-debug "$APPDIR/usr/bin/SonicHeroes" 2>/dev/null || true
# Read-only files beside the binary (plat::ResourceDir()).
cp "$ROOT/assets/pipelines/initial_pipeline_cache.db" "$APPDIR/usr/bin/"
python3 -I "$ROOT/tools/make_pak.py" "$APPDIR/usr/bin/SonicHeroes.pak" "$ROOT/assets/pak" --skip menu_words
for d in "$ROOT"/assets/pak/menu_words/*/; do  # HD menu words, one pak per language
    l=$(basename "$d"); python3 -I "$ROOT/tools/make_pak.py" "$APPDIR/usr/bin/HDMenus_$l.pak" "$ROOT/assets/pak" --only "menu_words/$l"
done
python3 -I "$ROOT/tools/make_pak.py" "$APPDIR/usr/bin/Launcher.pak" "$ROOT/assets/launcher"  # installer + update window art and font
cp "$ROOT/assets/pak/fonts/OFL-Nunito.txt" "$ROOT/assets/pak/fonts/OFL-LiberationSans.txt" "$APPDIR/usr/bin/"
# Native movie player: minimal LGPL FFmpeg in usr/lib (found through the rpath set below).
cp "$ROOT"/res/ffmpeg/linux/*.so.* "$APPDIR/usr/lib/"
cp "$ROOT/res/ffmpeg/COPYING.LGPLv2.1" "$APPDIR/usr/bin/LGPL-FFmpeg.txt"

# Bundled libraries (and theirs).
KEEP='^(libpng16|libfreetype|libbz2|libbrotlidec|libbrotlicommon)\.so'
ldd "$APPDIR/usr/bin/SonicHeroes" | awk '/=> \//{print $1, $3}' | while read -r name path; do
    if echo "$name" | grep -Eq "$KEEP"; then
        cp -L "$path" "$APPDIR/usr/lib/$name"
    fi
done
patchelf --set-rpath '$ORIGIN/../lib' "$APPDIR/usr/bin/SonicHeroes"
for lib in "$APPDIR"/usr/lib/*.so*; do patchelf --set-rpath '$ORIGIN' "$lib"; done

cat > "$APPDIR/AppRun" <<'EOF'
#!/bin/sh
HERE="$(dirname "$(readlink -f "$0")")"
exec "$HERE/usr/bin/SonicHeroes" "$@"
EOF
chmod +x "$APPDIR/AppRun"
cp "$ROOT/tools/linux/sonicheroes.desktop" "$APPDIR/"
cp "$ROOT/tools/linux/sonicheroes.png" "$APPDIR/"
ln -sf sonicheroes.png "$APPDIR/.DirIcon"
# RecompLauncher reads /recomplauncher.json from the image (it unpacks the AppImage and starts AppRun
# with RECOMPLAUNCHER_DATA: the game writes there, not in usr/bin).
cp "$ROOT/recomplauncher.json" "$APPDIR/"

rm -f "$OUT"
# --appimage-extract-and-run: no FUSE needed to run appimagetool itself (WSL, containers).
ARCH=x86_64 "$TOOL" --appimage-extract-and-run --no-appstream "$APPDIR" "$OUT"
ls -la "$OUT"

# Same release checksums file as package-linux.sh (run that first): add the AppImage hash.
(cd "$ROOT/dist-linux" && { grep -v " SonicHeroes-x86_64.AppImage$" SHA256SUMS.txt 2>/dev/null; sha256sum SonicHeroes-x86_64.AppImage; } > SHA256SUMS.tmp && mv SHA256SUMS.tmp SHA256SUMS.txt)
