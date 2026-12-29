#!/bin/bash
# Runs on the build computer. build-host.sh <upstream dir> <out binary> [extra cflags]: host hostrun from a TIC-80 core tree
# (the repo's upstream/ = our engine, or a pristine export of the first commit). LUA_32BITS only via extra cflags.
set -e
U=$1; OUT=$2; X=$3; D=$(cd $(dirname $0); pwd); B=$(mktemp -d)
mkdir -p $U/src/build/assets $B/gen
for a in luademo luamark fire p3d sfx palette pattern font music quest tetris benchmark bpp car; do
  [ -f $U/src/build/assets/$a.tic.dat ] || echo 0 > $U/src/build/assets/$a.tic.dat; done
printf '#pragma once\n#define TIC_RUNTIME_VERSION_LUA "5.3"\n' > $B/gen/runtime_versions.h
SRC="$U/src/tic.c $U/src/cart.c $U/src/tools.c $U/src/fontmap.c $U/src/zip.c $U/src/tilesheet.c $U/src/script.c
 $U/src/core/core.c $U/src/core/draw.c $U/src/core/io.c $U/src/core/sound.c $U/src/api/lua.c $U/src/api/luaapi.c
 $U/src/api/parse_note.c $U/src/ext/png.c $U/src/fftdata.c $U/src/vqtdata.c $U/src/ext/fft.c $U/src/ext/vqt.c
 $U/src/ext/vqt_kernel.c $U/vendor/blip-buf/blip_buf.c $(ls $U/vendor/lua/*.c | grep -v -e '/lua\.c' -e '/luac\.c')"

cat > $B/gifstub.c <<'G'
#include "ext/gif.h"
gif_image* gif_read_data(const void* b, int s) { return 0; }
void gif_close(gif_image* i) {}
G
# -D__PSP__ (our engine's PSP paths): luaL_newstate calls the PSP slab allocator (psp/lua_alloc.c, 32-bit only);
# on the host it is plain realloc/free
cat >> $B/gifstub.c <<'G'
#include <stdlib.h>
void* psp_lua_alloc(void* ud, void* p, size_t o, size_t n) { if (!n) { free(p); return 0; } return realloc(p, n); }
G
gcc -O2 -w -std=gnu11 -fno-strict-aliasing -DTIC_BUILD_WITH_LUA -DTIC_RUNTIME_STATIC -DLUA_COMPAT_5_2 -DBUILD_DEPRECATED \
  -DTIC80_FFT_UNSUPPORTED $X -include $D/bench_rand.h -I$U/include -I$U/src -I$U/vendor/lua -I$U/vendor/blip-buf -I$B/gen -I$D \
  $SRC $B/gifstub.c $D/hostrun.c -o $OUT -lpng -lz -lm
rm -rf $B; echo built $OUT
