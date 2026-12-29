#!/bin/bash
# Laptop side: build the BENCH EBOOT + host runners on the build host and run the compatibility bench there.
#   tools/bench/run.sh <tag> [cart ids]     -> build host <workspace>/tic80-bench/results/<tag>/
#   then: ssh $BUILD_HOST python3 <workspace>/tic80-psp/tools/bench/bench.py report <tag> [<old tag>]
# Carts: build host <workspace>/tic80-bench/carts/*.tic (+ index.json); TESTING ONLY, never redistribute.
# <workspace> = REMOTE_WORKSPACE from local.env (relative to the build host's home, default pspurp).
# Pristine reference: bench/pristine/upstream = `git archive <first commit> upstream` (+ the code-zip NUL fix,
# without it zlib-ng's inflate garbage breaks >64 KB zipped code on Linux only).
set -e
cd "$(dirname "$0")/../.."
[ -f local.env ] && . ./local.env
[ -n "$BUILD_HOST" ] || { echo "run.sh: BUILD_HOST is not set; see local.env.example" >&2; exit 1; }
RW=${REMOTE_WORKSPACE:-pspurp}; case $RW in /*) ;; *) RW="\$HOME/$RW";; esac   # expanded on the build host
H=$BUILD_HOST; B=$RW/tic80-bench; T=$RW/tic80-psp
# BENCH_RAND: one portable math.random on host and PSP (bench_rand.h), so frames can be compared tick for tick
CLEAN=1 ./sync.sh 'EXTRA_CFLAGS="-DBENCH -DBENCH_RAND -DSTATS_US=10000000"' | tail -2
ssh $H "bash -c 'set -e; bash $RW/pspurp-launcher/tools/repack.sh $T/psp/EBOOT.PBP \"PSPURP TIC-80\" $B/bin/EBOOT-bench.PBP | tail -1
  $T/tools/bench/build-host.sh $B/pristine/upstream $B/bin/host-pristine "-DBENCH_RAND" 2>&1 | tail -1
  $T/tools/bench/build-host.sh $T/upstream $B/bin/host-ours "-D__PSP__ -DLUA_32BITS -DBENCH_RAND" 2>&1 | tail -1
  cd $B && python3 $T/tools/bench/bench.py run $* > results/$1.log 2>&1; tail -1 results/$1.log'"
echo "rebuild the release EBOOT afterwards: CLEAN=1 ./sync.sh"
