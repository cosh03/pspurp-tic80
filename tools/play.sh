#!/bin/bash
# Runs ON THE BUILD HOST. play.sh <outdir> <cart id> "<steps>"   (own Xvfb :94, PSPModel 1, silent)
# Cart = rig games/<id>/<id>.tic, started through pspurp-launch.txt (CHAIN=1: through the chaintest launcher
# stand-in with argv cart + return). Steps: wait:S kd:KEY ku:KEY tap:KEY shot:NAME
# PPSSPP keys: z=Cross x=Circle a=Square s=Triangle space=Start Return=Select q/w=L/R arrows.
# Profiling (prof:N): the JIT only stops at block/sync points, so its samples pile up on the vblank wait. Use
# CPUCORE=0 (interpreter: exact PCs) and CPUSPEED=40 (MHz; the PSP runs ~99% busy like a real Slim on heavy carts),
# e.g. CPUCORE=0 CPUSPEED=40 play.sh out id "wait:8 tap:z prof:60 wait:70". The ini is restored afterwards.
OUT=$1; ID=$2; STEPS=$3; mkdir -p $OUT
ROOT=$(cd "$(dirname "$0")/.." && pwd); [ -f "$ROOT/local.env" ] && . "$ROOT/local.env"
W=${PSPURP_WORKSPACE:-$(dirname "$ROOT")}   # workspace holding the sibling repos + emulator rigs
R=$W; B=$R/tic80-emu; export SDL_AUDIODRIVER=dummy
M=$B/home/.config/ppsspp; G=$M/PSP/GAME/PSPURP
bash $R/pspurp-launcher/tools/repack.sh ${EBOOT:-$R/tic80-psp/psp/EBOOT.PBP} "PSPURP TIC-80" $G/players/tic80/EBOOT.PBP >/dev/null
CART=ms0:/PSP/GAME/PSPURP/games/$ID/$ID.tic
rm -f $G/games/$ID/lastrun.log $M/PSP/AUDIO/*.wav $G/chaintest.log
if [ "$CHAIN" = 1 ]; then
  mkdir -p $G/chain && cp $G/chaintest.EBOOT.PBP $G/chain/EBOOT.PBP
  printf 'eboot=ms0:/PSP/GAME/PSPURP/players/tic80/EBOOT.PBP\narg=%s\nauto=1\n' $CART > $G/chain/chain.txt
  rm -f $G/players/tic80/pspurp-launch.txt; START=$G/chain/EBOOT.PBP
else
  printf 'rom=%s\nreturn=none\n' $CART > $G/players/tic80/pspurp-launch.txt; START=$G/players/tic80/EBOOT.PBP
fi
export HOME=$B/home
INI=$M/PSP/SYSTEM/ppsspp.ini
if [ -n "$CPUCORE$CPUSPEED" ]; then
  cp $INI $OUT/ppsspp.ini.orig
  [ -n "$CPUCORE" ] && sed -i "s/^CPUCore = .*/CPUCore = $CPUCORE/" $INI
  [ -n "$CPUSPEED" ] && sed -i "s/^CPUSpeed = .*/CPUSpeed = $CPUSPEED/" $INI
fi
Xvfb :94 -screen 0 1024x768x24 >/dev/null 2>&1 & XP=$!; sleep 1
DISPLAY=:94 PPSSPPSDL --windowed --log=$OUT/ppsspp.log $START >/dev/null 2>&1 & PP=$!
sleep 3; WID=$(DISPLAY=:94 xdotool search --pid $PP 2>/dev/null | tail -1)
for s in $STEPS; do
  IFS=: read -r cmd a b <<<"$s"
  case $cmd in
    wait) sleep $a;;
    kd) DISPLAY=:94 xdotool keydown --window $WID $a;;
    ku) DISPLAY=:94 xdotool keyup --window $WID $a;;
    tap) DISPLAY=:94 xdotool keydown --window $WID $a; sleep 0.15; DISPLAY=:94 xdotool keyup --window $WID $a;;
    prof) ${NODE:-node} $R/tools/prof.mjs 45094 $a $OUT/pcs.txt > $OUT/prof.log 2>&1 & ;;
    shot) DISPLAY=:94 import -window root -crop 1024x768+0+0 $OUT/$a.png 2>/dev/null;;
  esac
  kill -0 $PP 2>/dev/null || { echo "EMULATOR EXITED at $s"; break; }
done
kill $PP 2>/dev/null; sleep 1; kill -9 $PP 2>/dev/null; kill $XP 2>/dev/null
[ -f $OUT/ppsspp.ini.orig ] && cp $OUT/ppsspp.ini.orig $INI
cp $G/games/$ID/lastrun.log $OUT/ 2>/dev/null; cp $G/chain/chaintest.log $OUT/ 2>/dev/null
cp $M/PSP/AUDIO/*.wav $OUT/ 2>/dev/null; ls $G/games/$ID/ > $OUT/gamedir.txt; true
