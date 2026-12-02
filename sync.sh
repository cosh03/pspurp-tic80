#!/bin/bash
# Laptop side: rsync the repo to the build host, build there, fetch EBOOT + ELF back. Usage: ./sync.sh [make args]
# Settings come from the untracked local.env (see local.env.example); it is synced to the build host too.
set -e
R=$(cd "$(dirname "$0")" && pwd); [ -f "$R/local.env" ] && . "$R/local.env"
[ -n "$BUILD_HOST" ] || { echo "sync.sh: BUILD_HOST is not set (ssh target of the build host); see local.env.example" >&2; exit 1; }
H=$BUILD_HOST; D=${REMOTE_WORKSPACE:-pspurp}/tic80-psp
rsync -az --delete --exclude .git --exclude '*.o' --exclude '*.d' --exclude '*.elf' --exclude '*.PBP' --exclude .chk \
  --exclude /upstream/src/build --exclude /psp/gen --exclude /out $R/ $H:$D/
ssh $H "bash -c 'cd; cd $D/psp && CLEAN=${CLEAN:-0} ./build.sh GIT_VERSION=$(git -C $R rev-parse --short HEAD)+ $*'" 2>&1 | grep -v '^psp-gcc' | tail -40
rsync -az $H:$D/psp/{EBOOT.PBP,tic80.elf} $R/psp/
