#!/bin/bash
# Runs ON THE BUILD HOST. bench.sh <tag> <cart id>...: fixed play scenario per cart, prints the 10 s stats lines.
# EBOOT=<path> picks the build (default psp/EBOOT.PBP; build with EXTRA_CFLAGS=-DSTATS_US=10000000).
T=$1; shift; D=$(dirname $0)
ROOT=$(cd "$(dirname "$0")/.." && pwd); [ -f "$ROOT/local.env" ] && . "$ROOT/local.env"
W=${PSPURP_WORKSPACE:-$(dirname "$ROOT")}   # workspace holding the sibling repos + emulator rigs
for id in "$@"; do
  case $id in
    innsmouse) S="wait:4 tap:z wait:1.5 tap:z wait:1.5 tap:z wait:2 kd:Up wait:1 ku:Up kd:Left wait:32 ku:Left shot:end";;
    ghost) S="wait:4 tap:z wait:2 kd:Right wait:1 ku:Right kd:Up wait:1 ku:Up wait:30 shot:end";;
    fetchquest) S="wait:4 tap:z wait:2 tap:z wait:2 tap:z wait:2 kd:Right wait:3 ku:Right kd:Down wait:3 ku:Down wait:24 shot:end";;
    *) S="wait:6 tap:z wait:2 tap:z wait:30 shot:end";;
  esac
  O=$W/tic80-emu/out/bench-$T-$id; rm -rf $O
  $D/play.sh $O $id "$S" >/dev/null 2>&1
  echo "== $T $id"; grep -E "^stats|^error|^exit" $O/lastrun.log
done
