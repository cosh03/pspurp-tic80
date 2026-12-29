# TIC-80 player for the PSP (PSPURP). Build: ./build.sh (on the build host, see sync.sh). Lua carts only.
TARGET = tic80
GIT_VERSION ?= dev
U = ../upstream

CORE_SRC = $(U)/src/tic.c $(U)/src/cart.c $(U)/src/tools.c $(U)/src/fontmap.c $(U)/src/zip.c \
           $(U)/src/tilesheet.c $(U)/src/script.c \
           $(U)/src/core/core.c $(U)/src/core/draw.c $(U)/src/core/io.c $(U)/src/core/sound.c \
           $(U)/src/api/lua.c $(U)/src/api/luaapi.c $(U)/src/api/parse_note.c $(U)/src/ext/png.c \
           $(U)/src/fftdata.c $(U)/src/vqtdata.c $(U)/src/ext/vqt.c $(U)/src/ext/vqt_kernel.c \
           $(U)/src/ext/kiss_fft.c $(U)/src/ext/kiss_fftr.c \
           $(U)/vendor/blip-buf/blip_buf.c
LUA_SRC  = $(filter-out $(U)/vendor/lua/lua.c $(U)/vendor/lua/luac.c,$(wildcard $(U)/vendor/lua/*.c))
PSP_SRC  = main.c fft_psp.c lua_alloc.c lastrun.c rtc_time.c cardfile.c psp_exec.c pspurp_flip.c pspurp_controls.c pspurp_cardlock.c

OBJS = $(patsubst %.c,%.o,$(CORE_SRC) $(LUA_SRC) $(PSP_SRC))

INCDIR = $(U)/include $(U)/src $(U)/vendor/lua $(U)/vendor/blip-buf gen
# LUA32=1: Lua numbers are 32-bit floats + 32-bit integers (as TIC-80's own 3DS build; the PSP FPU is single
# only). Bitwise ops wrap integral floats up to 2^32 (2^31 masks work). LUA32=2: 32-bit floats + 64-bit integers
# (exact 32-bit pmem values / 10-digit numbers, but int64<->float library calls made the bench carts ~2x slower and
# the bigger values ran a cart out of memory). LUA32=0: desktop doubles (soft-float, slow).
LUA32 ?= 1
OPT ?= -O2 -g
# the hot files below: -O2, not -O3. On the PSP (16 KB I-cache, no L2) -O3 made drawTile 34 KB and
# luaV_execute 9.6 KB; at -O2 (7.5 / 7.6 KB) EMUUROM's world build took 21.4 s instead of 23.3 s on hardware.
# PPSSPP counts instructions, not cache misses, and cannot show this.
HOT_OPT ?= -O2
DEFS = -D__PSP__ -DTIC_BUILD_WITH_LUA -DTIC_RUNTIME_STATIC -DLUA_COMPAT_5_2 -DBUILD_DEPRECATED -DTIC80_FFT_PSP \
       -DPSP_GIT_VERSION=\"$(GIT_VERSION)\"
ifeq ($(LUA32),1)
DEFS += -DLUA_32BITS
endif
ifeq ($(LUA32),2)
DEFS += -DLUA_FLOAT32_INT64
endif
CFLAGS = $(OPT) -G0 -std=gnu11 -Wall -Wno-unused -Wno-sign-compare -Wno-missing-braces -fno-strict-aliasing \
         $(DEFS) -MMD -MP $(EXTRA_CFLAGS)
ASFLAGS = $(CFLAGS)

LIBDIR =
# Import-table fix (see fake08-psp PSP_PORT.md): pull these ThreadMan/Utils stubs in the FIRST link pass so each
# library's stubs stay contiguous for psp-fixup-imports. check-imports.py verifies the result.
# PSPURP card lock (pspurp_cardlock.c, shared with the HOME menu plugin): every Memory Stick write call of the program,
# libc's too, goes through its wrappers (lock per call, opens for writing refused below 1 MB free user memory)
LDFLAGS = -Wl,-u,sceKernelCreateLwMutex,-u,sceKernelDeleteLwMutex,-u,sceKernelLockLwMutex,-u,sceKernelUnlockLwMutex \
          -Wl,-u,sceKernelTryLockLwMutex,-u,sceKernelReferLwMutexStatusByID \
          -Wl,-u,sceKernelReferSemaStatus,-u,sceKernelReferThreadStatus,-u,sceKernelDeleteThread,-u,sceKernelExitThread \
          -Wl,-u,sceKernelDeleteMsgPipe,-u,sceKernelSendMsgPipe,-u,sceKernelTrySendMsgPipe \
          -Wl,-u,sceKernelReceiveMsgPipe,-u,sceKernelTryReceiveMsgPipe,-u,sceKernelReferMsgPipeStatus \
          -Wl,-u,sceKernelUtilsMt19937Init,-u,sceKernelUtilsMt19937UInt,-u,sceKernelLibcGettimeofday \
          -Wl,--wrap=exit,--wrap=abort \
          -Wl,--wrap=sceIoOpen,--wrap=sceIoClose,--wrap=sceIoWrite,--wrap=sceIoRemove,--wrap=sceIoRename,--wrap=sceIoMkdir,--wrap=sceIoRmdir
LIBS = -lpng -lz -lpspgu -lpspaudio -lpspctrl -lpsppower -lpsprtc -lm

EXTRA_TARGETS = EBOOT.PBP
PSP_EBOOT_TITLE = PSPURP TIC-80
PSP_EBOOT_ICON ?= ICON0.PNG
PSP_FW_VERSION = 500
# MEMSIZE=1: the launcher's LoadExec honours it (AGS/LOVE get ~43 MB heap); MEMSIZE=2 left TIC-80 with 22 MB
# and long sessions ran the heap dry (abort() after ~100 s on the PSP).
PSP_LARGE_MEMORY = 1
BUILD_PRX = 0

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak

# generated stand-ins for TIC-80's CMake outputs (demo carts only the studio uses, runtime versions)
ASSETS = luademo luamark fire p3d sfx palette pattern font music quest tetris benchmark bpp car
$(U)/src/api/lua.o: $(ASSETS:%=$(U)/src/build/assets/%.tic.dat)
$(U)/src/build/assets/%.tic.dat:
	mkdir -p $(dir $@) && echo 0 > $@
$(U)/src/script.o: gen/runtime_versions.h
gen/runtime_versions.h:
	mkdir -p gen && echo '#pragma once' > $@ && echo '#define TIC_RUNTIME_VERSION_LUA "5.3"' >> $@

# float literals in the rasterisers stay single precision (no soft-float double maths on the PSP)
$(U)/src/core/draw.o: CFLAGS += -fsingle-precision-constant
# fft/vqt (fft_psp.c replaces upstream ext/fft.c = miniaudio capture): single-precision math (the PSP FPU has no
# doubles); alloca for kiss_fft scratch buffers (only non-2/3/5 sizes would use them: no malloc per butterfly)
$(U)/src/ext/vqt.o $(U)/src/ext/vqt_kernel.o fft_psp.o: CFLAGS += -fsingle-precision-constant
$(U)/src/ext/kiss_fft.o $(U)/src/ext/kiss_fftr.o: CFLAGS += -DKISS_FFT_USE_ALLOCA

pspurp_cardlock.o: CFLAGS += -DPCL_WRAP

-include $(OBJS:.o=.d)

# the interpreter and the drawing code are the hot paths (HOT_OPT above)
$(patsubst %.c,%.o,$(LUA_SRC)) $(U)/src/api/luaapi.o $(U)/src/core/draw.o $(U)/src/core/core.o: CFLAGS += $(HOT_OPT)
