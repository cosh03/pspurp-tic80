#!/bin/bash
# Laptop side: rsync the repo to moonfall, build there, fetch EBOOT + ELF back. Usage: ./sync.sh [make args]
set -e
R=/home/lish/psp-easyrpg/tic80-psp
H=moonfall@10.77.0.2; D=/home/moonfall/psp-easyrpg/tic80-psp
rsync -az --delete --exclude .git --exclude '*.o' --exclude '*.d' --exclude '*.elf' --exclude '*.PBP' --exclude .chk \
  --exclude /upstream/src/build --exclude /psp/gen --exclude /out $R/ $H:$D/
ssh $H "bash -c 'cd $D/psp && CLEAN=${CLEAN:-0} ./build.sh GIT_VERSION=$(git -C $R rev-parse --short HEAD)+ $*'" 2>&1 | grep -v '^psp-gcc' | tail -40
rsync -az $H:$D/psp/{EBOOT.PBP,tic80.elf} $R/psp/
