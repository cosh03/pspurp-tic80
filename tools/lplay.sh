#!/bin/bash
# lplay.sh <out> "<steps>": boot the PSPURP launcher on rig <workspace>/tic80-emu2 (:94)
ROOT=$(cd "$(dirname "$0")/.." && pwd); [ -f "$ROOT/local.env" ] && . "$ROOT/local.env"
W=${PSPURP_WORKSPACE:-$(dirname "$ROOT")}   # workspace holding the sibling repos + emulator rigs
OUT=$1; STEPS=$2; mkdir -p $OUT; B=$W/tic80-emu2; export SDL_AUDIODRIVER=dummy HOME=$B/home
G=$B/home/.config/ppsspp/PSP/GAME/PSPURP
Xvfb :94 -screen 0 1024x768x24 >/dev/null 2>&1 & XP=$!; sleep 1
DISPLAY=:94 PPSSPPSDL --windowed --log=$OUT/ppsspp.log $G/EBOOT.PBP >/dev/null 2>&1 & PP=$!
sleep 3; WID=$(DISPLAY=:94 xdotool search --pid $PP 2>/dev/null | tail -1)
for s in $STEPS; do
  IFS=: read -r cmd a b <<<"$s"
  case $cmd in
    wait) sleep $a;;
    kd) DISPLAY=:94 xdotool keydown --window $WID $a;;
    ku) DISPLAY=:94 xdotool keyup --window $WID $a;;
    tap) DISPLAY=:94 xdotool keydown --window $WID $a; sleep 0.15; DISPLAY=:94 xdotool keyup --window $WID $a;;
    shot) DISPLAY=:94 import -window root -crop 1024x768+0+0 $OUT/$a.png 2>/dev/null;;
  esac
  kill -0 $PP 2>/dev/null || { echo "EMULATOR EXITED at $s"; break; }
done
kill $PP 2>/dev/null; sleep 1; kill -9 $PP 2>/dev/null; kill $XP 2>/dev/null
cp $G/launcher.log $OUT/ 2>/dev/null; for d in $G/games/*/; do cp $d/lastrun.log $OUT/lastrun-$(basename $d).log 2>/dev/null; done; true
