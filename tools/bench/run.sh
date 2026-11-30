#!/bin/bash
# Laptop side: build the BENCH EBOOT + host runners on moonfall and run the compatibility bench there.
#   tools/bench/run.sh <tag> [cart ids]     -> moonfall ~/psp-easyrpg/tic80-bench/results/<tag>/
#   then: ssh moonfall@10.77.0.2 python3 ~/psp-easyrpg/tic80-psp/tools/bench/bench.py report <tag> [<old tag>]
# Carts: moonfall ~/psp-easyrpg/tic80-bench/carts/*.tic (+ index.json); TESTING ONLY, never redistribute.
# Pristine reference: bench/pristine/upstream = `git archive <first commit> upstream` (+ the code-zip NUL fix,
# without it zlib-ng's inflate garbage breaks >64 KB zipped code on Linux only).
set -e
cd "$(dirname "$0")/../.."
H=moonfall@10.77.0.2; B=/home/moonfall/psp-easyrpg/tic80-bench; T=/home/moonfall/psp-easyrpg/tic80-psp
CLEAN=1 ./sync.sh 'EXTRA_CFLAGS="-DBENCH -DSTATS_US=10000000"' | tail -2
ssh $H "bash -c 'set -e; bash ~/psp-easyrpg/pspurp-launcher/tools/repack.sh $T/psp/EBOOT.PBP \"PSPURP TIC-80\" $B/bin/EBOOT-bench.PBP | tail -1
  $T/tools/bench/build-host.sh $B/pristine/upstream $B/bin/host-pristine 2>&1 | tail -1
  $T/tools/bench/build-host.sh $T/upstream $B/bin/host-ours "-D__PSP__ -DLUA_32BITS" 2>&1 | tail -1
  cd $B && python3 $T/tools/bench/bench.py run $* > results/$1.log 2>&1; tail -1 results/$1.log'"
echo "rebuild the release EBOOT afterwards: CLEAN=1 ./sync.sh"
