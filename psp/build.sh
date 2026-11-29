#!/bin/bash
# Builds psp/EBOOT.PBP and verifies the import table. Usage: build.sh [make args]
set -e
cd "$(dirname "$0")"
export PSPDEV=${PSPDEV:-/home/moonfall/psp-easyrpg/tc/pspdev}
export PATH=$PSPDEV/bin:$PATH
[ "$CLEAN" = 1 ] && make clean >/dev/null
rm -f EBOOT.PBP
nice -n 19 make -j${JOBS:-10} "$@"
rm -rf .chk && mkdir .chk && (cd .chk && unpack-pbp ../EBOOT.PBP >/dev/null)
python3 check-imports.py .chk/DATA.PSP psp-objdump | tail -3
ls -l EBOOT.PBP
