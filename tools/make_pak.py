# Builds SonicHeroes.pak from assets/pak/ (PC Settings logo and title, button icons) or Launcher.pak
# from assets/launcher/ (launcher art), shipped next to the exe. Only our own drawings go here, never game data.
# Format (read by runtime/src/pak.cpp): "SHPK", u32 version 2, u32 count, then per file:
# u16 name length, name (UTF-8, '/' separators), u32 stored size, u32 original size, bytes (a zstd frame
# when stored != original, else the file as is) XOR-ed with a xorshift32 keystream seeded from the name
# (FNV-1a | 1). All little-endian. zstd comes from the system libzstd (Linux) or Git for Windows'
# libzstd.dll through ctypes; without it the files are stored uncompressed (still valid).
# Usage: python tools/make_pak.py <output.pak> [source dir, default assets/pak] [--only SUB] [--skip SUB]
#   --only SUB: just the files under SUB (relative to the source dir); --skip SUB: all but those.
#   Launcher.pak: python tools/make_pak.py Launcher.pak assets/launcher
#   SonicHeroes.pak: python tools/make_pak.py SonicHeroes.pak assets/pak --skip menu_words
#   HD menu words, one pak per language (read on demand, runtime/src/custom_assets.cpp):
#     python tools/make_pak.py HDMenus_es.pak assets/pak --only menu_words/es
import ctypes
import ctypes.util
import os
import struct
import sys

args = sys.argv[1:]
only = skip = None
if '--only' in args:
    i = args.index('--only'); only = args[i + 1].strip('/') + '/'; del args[i:i + 2]
if '--skip' in args:
    i = args.index('--skip'); skip = args[i + 1].strip('/') + '/'; del args[i:i + 2]
out = args[0]
root = args[1] if len(args) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'assets', 'pak')


def crypt(name, data):
    x = 2166136261
    for c in name.encode('utf-8'):
        x = ((x ^ c) * 16777619) & 0xFFFFFFFF
    x |= 1
    res = bytearray(data)
    for i in range(len(res)):
        x ^= (x << 13) & 0xFFFFFFFF
        x ^= x >> 17
        x ^= (x << 5) & 0xFFFFFFFF
        res[i] ^= x & 0xFF
    return bytes(res)


def load_zstd():
    names = [ctypes.util.find_library('zstd'), 'libzstd.so.1', 'libzstd.dll',
             r'C:\Program Files\Git\mingw64\bin\libzstd.dll']
    for n in names:
        if not n:
            continue
        try:
            lib = ctypes.CDLL(n)
            lib.ZSTD_compressBound.restype = ctypes.c_size_t
            lib.ZSTD_compressBound.argtypes = [ctypes.c_size_t]
            lib.ZSTD_compress.restype = ctypes.c_size_t
            lib.ZSTD_compress.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_int]
            lib.ZSTD_isError.restype = ctypes.c_uint
            lib.ZSTD_isError.argtypes = [ctypes.c_size_t]
            return lib
        except OSError:
            pass
    return None


zstd = load_zstd()
if zstd is None:
    print('aviso: libzstd no encontrada, archivos sin comprimir')


def compress(data):
    if zstd is None or not data:
        return data
    buf = ctypes.create_string_buffer(zstd.ZSTD_compressBound(len(data)))
    n = zstd.ZSTD_compress(buf, len(buf), data, len(data), 19)
    if zstd.ZSTD_isError(n) or n >= len(data) * 0.97:  # PNGs barely shrink: stored as is, nothing to unpack
        return data
    return buf.raw[:n]


files = []
for dirpath, _, names in os.walk(root):
    for n in sorted(names):
        if not n.lower().endswith(('.png', '.jpg', '.jpeg', '.ttf', '.otf')) and n not in ('words.txt', 'missions.txt'):  # menu_words indexes
            continue
        path = os.path.join(dirpath, n)
        rel = os.path.relpath(path, root).replace(os.sep, '/')
        if (only and not rel.startswith(only)) or (skip and rel.startswith(skip)):
            continue
        files.append((rel, open(path, 'rb').read()))
files.sort()
blob = bytearray(b'SHPK' + struct.pack('<II', 2, len(files)))
raw_total = 0
for name, data in files:
    nb = name.encode('utf-8')
    packed = compress(data)
    raw_total += len(data)
    blob += struct.pack('<H', len(nb)) + nb + struct.pack('<II', len(packed), len(data)) + crypt(name, packed)
open(out, 'wb').write(blob)
print(f'{out}: {len(files)} archivos, {raw_total} -> {len(blob)} bytes')
