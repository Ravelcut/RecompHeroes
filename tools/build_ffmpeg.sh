#!/bin/bash
# Minimal LGPL FFmpeg 7.1.1 (source in /root/ffbuild, https://ffmpeg.org/releases/ffmpeg-7.1.1.tar.xz) for the native movie player: MPEG-PS demuxer, MPEG-1/2 video and ADX decoders.
set -e
SRC=/root/ffbuild/ffmpeg-7.1.1
COMMON="--enable-shared --disable-static --disable-everything --disable-programs --disable-doc --disable-network \
 --disable-autodetect --disable-avdevice --disable-swscale --disable-swresample --disable-postproc --disable-avfilter \
 --enable-demuxer=mpegps,mpegvideo,adx --enable-decoder=mpeg1video,mpeg2video,adpcm_adx --enable-parser=mpegvideo --enable-protocol=file"
build() {  # name extra...
  local B=/root/ffbuild/b_$1; rm -rf "$B"; mkdir -p "$B"; cd "$B"; shift
  nice -n 15 "$SRC/configure" --prefix="$B/inst" $COMMON "$@" > cfg.log 2>&1 || { tail -20 cfg.log; exit 1; }
  nice -n 15 make -j 12 > make.log 2>&1 || { tail -30 make.log; exit 1; }
  make install > inst.log 2>&1
  ls -la "$B/inst/bin" "$B/inst/lib" 2>/dev/null | grep -E "\.dll|\.so" 
}
build win --arch=x86_64 --target-os=mingw32 --cross-prefix=x86_64-w64-mingw32- --enable-w32threads --extra-ldflags="-static-libgcc -static"
build linux --enable-pthreads
x86_64-w64-mingw32-objdump -p /root/ffbuild/b_win/inst/bin/avcodec-61.dll | grep "DLL Name"
# Into the repo: headers (runtime/src/third_party/ffmpeg/include), libraries (res/ffmpeg/win, res/ffmpeg/linux).
D="${SH_REPO:-/mnt/c/THE SONIC HEROES VIBECODE RECOMP PROJECT/SHhdmenu}"
rm -rf "$D/runtime/src/third_party/ffmpeg/include"; mkdir -p "$D/runtime/src/third_party/ffmpeg" "$D/res/ffmpeg/win" "$D/res/ffmpeg/linux"
cp -r /root/ffbuild/b_win/inst/include "$D/runtime/src/third_party/ffmpeg/"
cp /root/ffbuild/b_win/inst/bin/*.dll "$D/res/ffmpeg/win/"
cp -L /root/ffbuild/b_linux/inst/lib/libavcodec.so.61 /root/ffbuild/b_linux/inst/lib/libavformat.so.61 /root/ffbuild/b_linux/inst/lib/libavutil.so.59 "$D/res/ffmpeg/linux/"
cp "$SRC/COPYING.LGPLv2.1" "$D/res/ffmpeg/"
