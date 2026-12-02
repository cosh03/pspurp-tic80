<p align="center"><a href="https://github.com/cosh03/pspurp"><img src="https://raw.githubusercontent.com/cosh03/pspurp/main/assets/brand/pspurp-logo-horizontal-2x.png" width="568" alt="PSPURP – PSP Ultimate Revival Project"></a></p>

# PSPURP – TIC-80 Player for PSP

**TIC-80 on PSP: play TIC-80 fantasy-console carts (Lua) on a custom firmware PSP – the real TIC-80 core with a
native PSP front end, GE-scaled 2x to full screen, sound, pmem saves.**

Website: https://pspurp.quire-studio.com · App: [cosh03/pspurp](https://github.com/cosh03/pspurp)

## What it is

A PSP homebrew player built from the [TIC-80](https://github.com/nesbox/TIC-80) core by Vadim Grigoruk (nesbox):

- `upstream/` – a subset of TIC-80 at commit `86eac72` (the core, the Lua runtime, Lua 5.3, blip-buf). The first
  commit of this repo is pristine upstream; later commits are the PSP engine changes, so `git log upstream/` shows
  every change.
- `psp/` – the PSP front end (`main.c`): the 240x136 screen scaled exactly 2x to 480x272 by the GE with
  triple-buffered vblank flips, the TIC-80 synth at 22050 Hz through a sceAudio SRC thread with rate control,
  pmem saves, sleep/resume, error screen, `lastrun.log`.
- Engine changes for a 333 MHz CPU without double-precision FPU: `LUA_32BITS` (float32 Lua, ~3x faster than double,
  like TIC-80's own 3DS build), integral-float bitwise ops, float `tri`/`ttri`, a `getLuaNumber` fast path, cheaper
  `time()`, GE blit of the video banks, at most 2 draw skips in a row; memory-alignment fixes for real hardware.

In PSPURP the app imports `.tic` / `.png` carts (also from itch.io "made with TIC-80") and the launcher starts them
with the shared player in `PSP/GAME/PSPURP/players/tic80/`.

## Part of PSPURP

PSPURP (PSP Ultimate Revival Project) turns a custom-firmware PSP into a home for indie and retro games: the
desktop app imports games, converts them for the PSP and syncs them to the Memory Stick; the PSP side is a cover
launcher plus one player per engine. Website: **https://pspurp.quire-studio.com**

| Component | Repo |
|---|---|
| Desktop app (Windows/Linux) | [cosh03/pspurp](https://github.com/cosh03/pspurp) |
| PSP cover launcher | [cosh03/pspurp-launcher](https://github.com/cosh03/pspurp-launcher) |
| HOME-menu plugin (PRO/ARK) | [cosh03/pspurp-menu](https://github.com/cosh03/pspurp-menu) |
| RPG Maker 2000/2003 (EasyRPG Player fork) | [cosh03/pspurp-easyrpg, branch psp-pspurp](https://github.com/cosh03/pspurp-easyrpg/tree/psp-pspurp) |
| PICO-8 (FAKE-08 fork) | [cosh03/pspurp-pico8, branch psp](https://github.com/cosh03/pspurp-pico8/tree/psp) |
| TIC-80 | [cosh03/pspurp-tic80](https://github.com/cosh03/pspurp-tic80) |
| LÖVE (love2d) | [cosh03/pspurp-love](https://github.com/cosh03/pspurp-love) |
| Bitsy | [cosh03/pspurp-bitsy](https://github.com/cosh03/pspurp-bitsy) |
| Adventure Game Studio (AGS fork) | [cosh03/pspurp-ags, branch psp](https://github.com/cosh03/pspurp-ags/tree/psp) |
| GBA/GB/GBC/NES via RetroArch | [cosh03/pspurp-retro](https://github.com/cosh03/pspurp-retro) |
| PSPLink fork (USB debugging) | [cosh03/pspurp-psplink, branch pspurp](https://github.com/cosh03/pspurp-psplink/tree/pspurp) |
| Community backend | [cosh03/pspurp-community](https://github.com/cosh03/pspurp-community) |

Most people never build this repo themselves: the [PSPURP app](https://github.com/cosh03/pspurp/releases) ships a
tested binary and installs it on the Memory Stick.

## Status and compatibility

- **Lua carts only.** Carts written in other TIC-80 languages (Python, JavaScript, Fennel, MoonScript, Wren, Squirrel,
  Ruby, Janet, WASM) are refused with a message.
- **Compatibility bench** (99 popular Lua carts from tic80.com and itch.io, PPSSPP): 69 run at full speed, 20 run
  slowly, 9 need a mouse or keyboard, 1 fails. Slow ones are Lua-bound: raycasters (2-7 ticks/s) and heavy
  `map()` carts (~40 ticks/s).
- **Real hardware (PSP Street E1000):** carts boot and play; the PSP is slower than PPSSPP, so carts near the
  limit in the emulator run below 60 fps on the console.
- Lua numbers are 32-bit floats: carts that need exact integers above 2^24 (e.g. 10-digit scores in pmem) can
  misbehave. A float+int64 build (`LUA32=2`) exists as an option but is ~2x slower.
- No mouse or keyboard emulation beyond the mapping below.

## Using it on the PSP

- Start: `argv[1]` = cart, `argv[2]` = EBOOT to start on exit (the PSPURP launcher). Without argv it reads
  `pspurp-launch.txt` next to the EBOOT (`rom=`, `return=`), else `<EBOOT dir>/game.tic`.
- Controls: D-pad / analog = arrows, Cross = A, Circle = B, Square = X, Triangle = Y; Start = Enter and Select =
  Space for carts that read the keyboard (plus TIC-80's default Z X A S mapping).
- Quit: **L+R+Start**, HOME, `exit()` from the cart; errors and out-of-memory show an error screen first.
- Saves: `<game folder>/<cart name>.pmem`, written when it changes and on exit/sleep.

## Building

Requirements: the [pspdev toolchain](https://github.com/pspdev/pspdev) and Python 3.

```sh
export PSPDEV=/path/to/pspdev PATH=$PSPDEV/bin:$PATH
cd psp && ./build.sh          # EBOOT.PBP + import-table check (CLEAN=1 for a clean build)
```

`sync.sh` is the maintainer's wrapper that builds on a separate Linux build host. `tools/mkcart.py` builds test carts
(`test/pspcheck.tic` is our own API check cart).

## Testing

- **PPSSPP:** `tools/play.sh <out> <cart> "<steps>"` (Xvfb + xdotool, `prof:N` profiler step); `tools/lplay.sh` runs
  through the launcher; `tools/wavrms.py` checks PPSSPP WAV dumps.
- **Bench:** `tools/bench/run.sh <tag>` builds with `-DBENCH -DSTATS_US=…`, runs every cart in 4 PPSSPP instances and
  compares against pristine upstream TIC-80 on the host; `bench.py report` makes a contact sheet. You need your own
  carts; none are included.
- **Real hardware:** `lastrun.log` next to the cart records init milestones, fps and the exit reason; use
  [PSPLink](https://github.com/cosh03/pspurp-psplink/tree/pspurp) for crashes with file:line (PPSSPP tolerates unaligned
  memory access that powers off a real PSP).

## Based on / credits

- [**TIC-80**](https://github.com/nesbox/TIC-80) by Vadim Grigoruk (nesbox) and contributors – the fantasy console
  core (MIT, `upstream/LICENSE`). Get TIC-80 and its carts at [tic80.com](https://tic80.com).
- [Lua 5.3](https://www.lua.org) by PUC-Rio (MIT, `upstream/vendor/lua`).
- [blip_buf](https://code.google.com/archive/p/blip-buf/) by Shay Green (LGPL-2.1, `upstream/vendor/blip-buf`).
- Other files in `upstream/src/ext` keep their headers' licences (kiss_fft BSD-3, msf_gif and miniaudio public
  domain/MIT-0); most of them are not compiled for the PSP.
- [pspdev / PSPSDK](https://github.com/pspdev/pspsdk).

## License

MIT – see [LICENSE](LICENSE): PSP front end, tools and tests © 2026 PSPURP contributors; TIC-80 (`upstream/`) © 2017 Vadim Grigoruk,
MIT. blip_buf is LGPL-2.1 (linked statically: keep its source available, as this repo does).
