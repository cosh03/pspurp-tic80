// TIC-80 player for the PSP (PSPURP). Lua carts only.
//
//   argv[1] = cart (.tic or .png), argv[2] = EBOOT to start on exit ("none"/missing = XMB).
//   No argv: pspurp-launch.txt next to the EBOOT (rom=..., return=...), else <EBOOT dir>/game.tic.
//
// Screen: the 240x136 TIC-80 screen scaled exactly 2x to 480x272 by the GE (uncached display list,
// triple-buffered flips latched at vblank, pspurp_flip.c; SCN/BDR palette effects drawn per row run, no CPU colour
// conversion). Sound: the TIC-80 synth (4 channels mixed to stereo) at 24000 Hz, run by the sceAudio SRC thread itself
// as it needs samples, so the sound stays continuous when the cart runs below 60 ticks/s.
// Lua: small blocks from a slab allocator (lua_alloc.c), newlib's malloc was slow under Lua's churn.
// pmem: <game folder>/<cart name>.pmem (1 KB), saved when it changes and on exit / sleep.
// Quit: L+R+Start, HOME, exit() from the cart, error screen, out of memory -> psp_leave().

#include <pspkernel.h>
#include <psppower.h>
#include <pspdisplay.h>
#include <pspsdk.h>
#include <pspdebug.h>
#include <pspctrl.h>
#include <pspgu.h>
#include <pspaudio.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <malloc.h>
#include <stdint.h>
#include <strings.h>

#include "tic80.h"
#include "api.h"
#include "tic.h"
#include "script.h"
#include "tools.h"
#include "core/core.h"
#include "fftdata.h"
#include "ext/fft.h"
#include "psp_exec.h"
#include "lastrun.h"
#include "cardfile.h"
#include "pspurp_controls.h"
#include "pspurp_flip.h"
#ifdef BENCH
#include "../tools/bench/bench_input.h"
#endif

PSP_MODULE_INFO("TIC80", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_HEAP_SIZE_KB(-2048);
PSP_HEAP_THRESHOLD_SIZE_KB(3072);   // this PSPSDK ignores a negative heap size: the heap is the largest free block minus
                                    // this threshold (default 512 KB). 3 MB stay outside it: thread stacks, audio and the
                                    // PSPURP HOME menu's 272 KB overlay (without it HOME fell through to the XMB dialog)
PSP_MAIN_THREAD_STACK_SIZE_KB(512);   // Lua parser/compiler recursion on big carts

#ifndef PSP_GIT_VERSION
#define PSP_GIT_VERSION "dev"
#endif

#define SCR_W 480
#define SCR_H 272
#define BUF_W 512
// TIC-80 synthesises CLOCKRATE/60 clocks per tick into blip_buf but reads only RATE/60 samples: with 22050
// (367.5 per tick) half a sample stayed behind every tick, the blip buffer (RATE/10) filled after ~4400 ticks
// and blip_end_frame's assert aborted the game after 1-2 minutes. The rate must be a multiple of 60.
#define RATE 24000
_Static_assert(RATE % 60 == 0, "TIC-80 reads RATE/60 samples per tick: RATE must be a multiple of 60");
_Static_assert(RATE == FFT_PSP_RATE, "fft_psp.c / vqt kernels assume the output rate");
#ifndef STATS_US
#define STATS_US 30000000
#endif

static char return_path[256] = "";
static char eboot_dir[256] = "ms0:/PSP/GAME/TIC80";
static char cart_path[320] = "";
static char game_dir[256] = "";
static char pmem_path[600] = "";

static volatile int exit_requested = 0;   // L+R+Start, cart exit(), main loop end
static volatile int home_requested = 0;
static volatile int leaving = 0;
static volatile int suspended = 0;
static SceUID home_sema = -1;
static tic80* tic = NULL;
static char error_text[1024];
static volatile int cart_error = 0;

static void pmem_save(int force);
static void audio_stop(void);
unsigned psp_lua_slab_kb(void);

// ---------------------------------------------------------------------------------------------
// leaving

typedef struct { char *filename; uint8_t type; uint32_t descriptor, flags, ref_count; } PspFd;
extern PspFd *__descriptormap[];
static void close_all_files(void) {
	for (int i = 3; i < 1024; i++) if (__descriptormap[i]) close(i);
}

// The ONE exit path. Ends lastrun.log, stops audio, closes files, chain-loads the return EBOOT (the PSPURP
// launcher gets argv[1] = "pspurp-return=<reason>") or goes back to the XMB. reason: quit | error | home | oom
__attribute__((noreturn)) void psp_leave(const char* reason) {
	int intr = sceKernelCpuSuspendIntr();
	int already = leaving;
	leaving = 1;
	sceKernelCpuResumeIntr(intr);
	if (already) for (;;) sceKernelSleepThread();
	if (!reason) reason = "quit";
	// HOME -> "Quit game? Yes" goes to the XMB like every PSP game (exit=home + leave=xmb, sceKernelExitGame), never to
	// the launcher: the system stays in its exiting state after a HOME quit, so a chain-loaded launcher would get the
	// leftover request and hang on "Please wait" at its own HOME.
	if (home_requested || !strcmp(reason, "home")) lr_home_exit_game();
	lr_exit(reason);
	audio_stop();
	close_all_files();
	if (return_path[0]) {
		static char tag[48], err[256];
		snprintf(tag, sizeof tag, "pspurp-return=%s", reason);
		lr_leave(return_path);
		psp_exec_eboot2(return_path, tag, eboot_dir, err, sizeof err);
		lr_printf("note", "chain-load failed: %s", err);
	}
	lr_leave(NULL);
	sceKernelExitGame();
	for (;;) sceKernelSleepThread();
}

// Fatal error screen in the debug font straight into VRAM (no heap). Message goes to lastrun.log first.
__attribute__((noreturn)) void psp_fatal(const char* msg, const char* reason) {
	static int in_fatal;
	if (in_fatal++) psp_leave(reason);
	if (!msg || !*msg) msg = "Error (details in lastrun.log)";
	if (!lr_has_error()) lr_line("error", msg);
	{ struct mallinfo mi = mallinfo();   /* heap state at the failure: tells OOM from other aborts */
	  lr_printf("mem", "fatal heap_used_kb=%u heap_arena_kb=%u heap_kb=%u", (unsigned)mi.uordblks / 1024,
	            (unsigned)mi.arena / 1024, lr_heap_kb_value()); }
	audio_stop();
	sceGuSync(0, 0);
	pspDebugScreenInitEx((void*)0x44000000, PSP_DISPLAY_PIXEL_FORMAT_8888, 1);
	pspDebugScreenSetBackColor(0xFF1E1212);   /* PSPURP theme bg #12121E (pspurp-theme/theme.json) */
	pspDebugScreenSetTextColor(0xFFF2ECEC);
	pspDebugScreenClear();
	pspDebugScreenSetXY(0, 1);
	pspDebugScreenPrintf(" The game stopped with an error:\n\n ");
	int col = 0, rows = 0;
	for (const char* c = msg; *c && rows < 27; c++) {
		if (*c == '\r') continue;
		if (*c == '\n' || col >= 58) {
			pspDebugScreenPrintf("\n ");
			col = 0; rows++;
			if (*c == '\n') continue;
		}
		pspDebugScreenPrintf("%c", *c == '\t' ? ' ' : *c);
		col++;
	}
	pspDebugScreenSetXY(0, 32);
	pspDebugScreenPrintf(" Details in lastrun.log.   Press any button to leave.");
	SceCtrlData pad;
	int released = 0;
	for (int i = 0; i < 3600; i++) {   // 1 minute, then leave on its own
		sceDisplayWaitVblankStart();
		if (home_requested) psp_leave("home");
		sceCtrlPeekBufferPositive(&pad, 1);
		int any = (pad.Buttons & 0xF3F9) != 0;
		if (!any) released = 1;
		else if (released && i > 30) break;   // a NEW press (a held key must not close it at once)
	}
	psp_leave(reason);
}

// libc exit()/abort() must not go straight to the XMB: linked with -Wl,--wrap=exit,--wrap=abort
void __wrap_exit(int code) {
	(void)code;
	lr_line("note", "exit() called");
	psp_leave(home_requested ? "home" : "quit");
}
void __wrap_abort(void) {
	/* the caller and code pointers on the stack: psp-addr2line -fe tic80.elf <addr> names the failing path */
	unsigned ra = (unsigned)(uintptr_t)__builtin_return_address(0), *sp = (unsigned*)__builtin_frame_address(0);
	extern char _start[], _etext[];
	char b[200]; int n = snprintf(b, sizeof b, "ra=%08X stack=", ra);
	for (int i = 0; i < 256 && n < (int)sizeof b - 10; i++)
		if (sp[i] >= (unsigned)(uintptr_t)_start && sp[i] < (unsigned)(uintptr_t)_etext) n += snprintf(b + n, sizeof b - n, "%08X ", sp[i]);
	lr_line("abort", b);
	psp_fatal("abort() called (an assertion or a fatal library error)", "error");
}

// TIC-80 allocates with malloc: a NULL there is reported by the caller as an error or crashes. Report OOM
// from the Lua allocator path (the only big dynamic user) through the lastrun log + error screen.
void psp_report_oom(const char* what) {
	lr_line("oom", what);
	psp_fatal("Out of memory", "oom");
}

// ---------------------------------------------------------------------------------------------
// HOME and power callbacks

static int exit_callback(int a, int b, void* c) {
	home_requested = 1;
	exit_requested = 1;
	if (home_sema >= 0) sceKernelSignalSema(home_sema, 1);
	return 0;
}
static int home_watchdog(SceSize a, void* b) {
	sceKernelWaitSema(home_sema, 1, NULL);
	sceKernelDelayThread(3000000);
	lr_line("note", "HOME: the main loop did not leave within 3 s");
	psp_leave("home");
}
// Sleep: no card write may run across it (HW 2026-12-04: a write across a suspend + wake lost the card's whole free
// space). lr_suspend takes the card locks, syncs and keeps them until resume + 500 ms; pmem waits until then.
static int power_callback(int unknown, int flags, void* arg) {
	if (flags & (PSP_POWER_CB_SUSPENDING | PSP_POWER_CB_STANDBY)) { suspended = 1; lr_suspend(1); }
	else if (flags & PSP_POWER_CB_RESUME_COMPLETE) { lr_suspend(0); suspended = 0; }
	return 0;
}
static int callback_thread(SceSize a, void* b) {
	int cbid = sceKernelCreateCallback("tic exit", exit_callback, NULL);
	sceKernelRegisterExitCallback(cbid);
	int pcb = sceKernelCreateCallback("tic power", power_callback, NULL);
	if (scePowerRegisterCallback(-1, pcb) < 0)
		for (int slot = 0; slot < 16; slot++) if (scePowerRegisterCallback(slot, pcb) >= 0) break;
	sceKernelSleepThreadCB();
	return 0;
}

// ---------------------------------------------------------------------------------------------
// audio: the output thread synthesises the sound itself, one TIC-80 frame (RATE/60 = 400 stereo frames) whenever
// it needs more, and plays 512-frame blocks. TIC-80 keeps the sound registers of each tick in a small ring (written
// at the tick's end, read by tic80_sound, made for an audio thread); when no new tick has arrived the synth keeps
// playing the last registers. So the sound stays continuous when the cart runs below 60 ticks/s (before, only
// ticks produced sound: at 30 ticks/s the output ran dry every other block = constant underruns/crackle). After
// STALE_FRAMES without a new tick (a cart busy for a long time) it goes silent instead of droning one note.

#define RING_FRAMES 2048            // power of two, > OUT_FRAMES + one TIC-80 frame
#define OUT_FRAMES 512
#define STALE_FRAMES 15             // 250 ms
static uint32_t ring[RING_FRAMES];  // stereo s16 frames
static uint32_t ring_w = 0, ring_r = 0;   // free-running frame counters (audio thread only)
static uint32_t __attribute__((aligned(64))) outbuf[2][OUT_FRAMES];
static SceUID out_thread = -1;
static volatile int audio_term = 0, audio_running = 0;
static volatile uint32_t audio_errors = 0, audio_stale = 0;   // audio_stale: synth frames silenced (cart stalled)
static volatile uint32_t synth_us = 0;

static void synth_frame(void) {
	const int frames = RATE / TIC80_FRAMERATE;
	tic_core* core = (tic_core*)tic;
	static unsigned stale;
	int fresh = core->state.sound_ringbuf_tail != core->state.sound_ringbuf_head;
	stale = fresh ? 0 : stale + 1;
	uint32_t w = ring_w;
	if (suspended || stale > STALE_FRAMES) {
		for (int i = 0; i < frames; i++) ring[(w + i) & (RING_FRAMES - 1)] = 0;
		if (stale > STALE_FRAMES) audio_stale++;
	} else {
		uint32_t t0 = sceKernelGetSystemTimeLow();
		tic80_sound(tic);
		synth_us += sceKernelGetSystemTimeLow() - t0;
		const s16* smp = tic->samples.buffer;
		for (int i = 0; i < frames; i++)
			ring[(w + i) & (RING_FRAMES - 1)] = ((uint16_t)smp[2 * i]) | ((uint32_t)(uint16_t)smp[2 * i + 1] << 16);
	}
	ring_w = w + frames;
}

static int audio_main(SceSize a, void* b) {
	pspSdkDisableFPUExceptions();
	int reserved = sceAudioSRCChReserve(OUT_FRAMES, RATE, 2) >= 0;
	if (!reserved) audio_errors++;
	int bi = 0;
	while (!audio_term) {
		uint32_t* out = outbuf[bi];
		while (ring_w - ring_r < OUT_FRAMES) synth_frame();
		for (int i = 0; i < OUT_FRAMES; i++) out[i] = ring[(ring_r + i) & (RING_FRAMES - 1)];
		ring_r += OUT_FRAMES;
		if (FFT_PspActive) {   // fft()/vqt() feed: the block as played, one copy (the transforms run on the main thread)
			uint32_t fw = FFT_PspRingW;
			memcpy(&FFT_PspRing[fw & (FFT_PSP_RING - 1)], out, sizeof outbuf[0]);
			__asm__ volatile("" ::: "memory");
			FFT_PspRingW = fw + OUT_FRAMES;
		}
		sceKernelDcacheWritebackRange(out, sizeof outbuf[0]);
		if (!reserved) {
			sceKernelDelayThread(100000);
			reserved = sceAudioSRCChReserve(OUT_FRAMES, RATE, 2) >= 0;
			continue;
		}
		if (sceAudioSRCOutputBlocking(PSP_AUDIO_VOLUME_MAX, out) < 0) {
			// after a resume the channel can be gone: re-reserve (never spin)
			audio_errors++;
			sceAudioSRCChRelease();
			sceKernelDelayThread(50000);
			reserved = sceAudioSRCChReserve(OUT_FRAMES, RATE, 2) >= 0;
		}
		bi ^= 1;
	}
	if (reserved) sceAudioSRCChRelease();
	return 0;
}

static void audio_start(void) {
	audio_term = 0;
	out_thread = sceKernelCreateThread("tic audio", audio_main, 0x12, 0x10000, PSP_THREAD_ATTR_USER, NULL);
	if (out_thread >= 0 && sceKernelStartThread(out_thread, 0, NULL) >= 0) audio_running = 1;
}
static void audio_stop(void) {
	if (!audio_running) return;
	audio_running = 0;
	audio_term = 1;
	SceUInt t = 500000;
	sceKernelWaitThreadEnd(out_thread, &t);
	sceKernelDeleteThread(out_thread);
	out_thread = -1;
}

// ---------------------------------------------------------------------------------------------
// video

static unsigned int __attribute__((aligned(64))) gu_list_mem[32768];   // 128 KB: up to 2x136 row runs
static unsigned int* gu_list;   // uncached alias of gu_list_mem
static u32* tex = NULL;         // 256x144 ABGR (TIC-80's full screen with border), 16-byte aligned
// three 512x272 RGBA8888 screen buffers in VRAM (0x000000-0x198000; textures live in RAM). Each frame is
// drawn into one that is neither shown nor latched and latched for the next vblank (pspurp_flip.c): no
// tearing, and a late frame never waits for the display.
#define FB_BYTES (BUF_W * SCR_H * 4)
static PspurpFlip flip;

typedef struct { unsigned short u, v; short x, y, z; } SpriteVertex;

static void video_init(void) {
	sceKernelDcacheWritebackInvalidateRange(gu_list_mem, sizeof gu_list_mem);
	gu_list = (unsigned int*)((uintptr_t)gu_list_mem | 0x40000000);
	sceGuInit();
	sceGuStart(GU_DIRECT, gu_list);
	sceGuDrawBuffer(GU_PSM_8888, (void*)0, BUF_W);
	sceGuDispBuffer(SCR_W, SCR_H, (void*)FB_BYTES, BUF_W);
	sceGuOffset(2048 - SCR_W / 2, 2048 - SCR_H / 2);
	sceGuViewport(2048, 2048, SCR_W, SCR_H);
	sceGuScissor(0, 0, SCR_W, SCR_H);
	sceGuEnable(GU_SCISSOR_TEST);
	sceGuDisable(GU_DEPTH_TEST);
	sceGuDisable(GU_BLEND);
	sceGuEnable(GU_TEXTURE_2D);
	sceGuTexMode(GU_PSM_8888, 0, 0, 0);
	sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB);
	sceGuTexFilter(GU_NEAREST, GU_NEAREST);
	sceGuTexWrap(GU_CLAMP, GU_CLAMP);
	sceGuClearColor(0xFF000000);
	sceGuClear(GU_COLOR_BUFFER_BIT);
	sceGuFinish();
	sceGuSync(0, 0);
	sceDisplayWaitVblankStart();
	sceGuDisplay(GU_TRUE);
	// the uncached VRAM mirror, as before (PPSSPP 1.20 showed a black screen here with 0x04000000 addresses)
	void* bufs[3] = { (void*)0x44000000, (void*)(0x44000000 + FB_BYTES), (void*)(0x44000000 + 2 * FB_BYTES) };
	pspurp_flip_init(&flip, 3, bufs, BUF_W, PSP_DISPLAY_PIXEL_FORMAT_8888);   // shows the cleared buffer 0
}

static uint32_t draws = 0, draw_skips = 0;


// GE path: both screen layers as 4-bit textures (TIC-80 packs pixels like GU_PSM_T4: left pixel in the low nibble)
// with their 16-colour palettes as CLUTs; layer 1 over layer 0 with its clear colour transparent. SCN()/BDR()
// callbacks and screen offsets are handled per row: tic_core_psp_rows runs the callbacks in the CPU blit's order and
// records each row's palettes/offsets, and every run of rows that look the same is one sprite strip with its own
// CLUT. Before, any cart with SCN or BDR (gradients, palette effects) used TIC-80's CPU colour conversion: ~5 ms
// a frame on the PSP, 30-35% of the time at 60 fps. A cart that writes the screen from inside SCN/BDR (the CPU
// blit reads each row after its callback) falls back to the CPU blit for good.
#define T4_STRIDE 128   // bytes per texture row (256 texels; 240 used)
static u8 __attribute__((aligned(16))) layer_t4[2][T4_STRIDE * TIC80_HEIGHT];   // [0] = RAM screen, [1] = vbank memory
static u32 __attribute__((aligned(16))) row_clut[2][TIC80_HEIGHT][16];          // CLUT of the run starting at a row
static tic_psp_row psp_rows[TIC80_HEIGHT];
static const tic_vram *bank_a, *bank_b;
static int cpu_blit_only = 0;
static uint32_t ge_frames = 0, cpu_frames = 0;

static void bank_copy(int i, const tic_vram* v) {
	const u8* src = v->screen.data;
	for (int r = 0; r < TIC80_HEIGHT; r++) memcpy(layer_t4[i] + r * T4_STRIDE, src + r * (TIC80_WIDTH / 2), TIC80_WIDTH / 2);
}
static int bank_same(int i, const tic_vram* v) {
	const u8* src = v->screen.data;
	for (int r = 0; r < TIC80_HEIGHT; r++)
		if (memcmp(layer_t4[i] + r * T4_STRIDE, src + r * (TIC80_WIDTH / 2), TIC80_WIDTH / 2)) return 0;
	return 1;
}
static int bank_used(int i, u8 clear) {   // any pixel not in the clear colour?
	u32 c = clear & 15;
	c |= c << 4; c |= c << 8; c |= c << 16;
	for (int r = 0; r < TIC80_HEIGHT; r++) {
		const u32* p = (const u32*)(layer_t4[i] + r * T4_STRIDE);
		for (int k = 0; k < TIC80_WIDTH / 8; k++) if (p[k] != c) return 1;
	}
	return 0;
}

// texels [u, u+w) of texture rows [v, v+h) -> screen pixels starting at (x, y) (TIC-80 coordinates), 2x, in
// strips of 32 texels for the texture cache
static void draw_span(int u, int v, int w, int h, int x, int y) {
	int strips = (w + 31) / 32;
	SpriteVertex* vt = (SpriteVertex*)sceGuGetMemory(2 * strips * sizeof(SpriteVertex));
	int n = 0;
	for (int sx = 0; sx < w; sx += 32) {
		int sw = w - sx < 32 ? w - sx : 32;
		vt[n++] = (SpriteVertex){ (unsigned short)(u + sx), (unsigned short)v, (short)((x + sx) * 2), (short)(y * 2), 0 };
		vt[n++] = (SpriteVertex){ (unsigned short)(u + sx + sw), (unsigned short)(v + h), (short)((x + sx + sw) * 2), (short)((y + h) * 2), 0 };
	}
	sceGuDrawArray(GU_SPRITES, GU_TEXTURE_16BIT | GU_VERTEX_16BIT | GU_TRANSFORM_2D, n, 0, vt);
}

static inline int wrap(int a, int m) { a %= m; return a < 0 ? a + m : a; }

// draws one layer (0 or 1) row run by row run
static void draw_layer(int layer) {
	int bound = -1;   // texture currently set (bank index)
	int y = 0;
	while (y < TIC80_HEIGHT) {
		const tic_psp_row* r = &psp_rows[y];
		const tic_palette* pal = layer ? &r->pal1 : &r->pal0;
		int ox = layer ? r->ox1 : r->ox0, oy = layer ? r->oy1 : r->oy0;
		int bank = layer ^ (r->swapped ? 1 : 0);   // layer 0 = RAM screen unless vbank(1) is active
		int sy = wrap(y + oy, TIC80_HEIGHT);
		int h = 1;
		while (y + h < TIC80_HEIGHT && sy + h < TIC80_HEIGHT) {   // extend over equal rows (source rows contiguous)
			const tic_psp_row* q = &psp_rows[y + h];
			if ((q->swapped != r->swapped) || (layer ? (q->ox1 != r->ox1 || q->oy1 != r->oy1 || q->clear1 != r->clear1)
			                                         : (q->ox0 != r->ox0 || q->oy0 != r->oy0)))
				break;
			if (memcmp(layer ? &q->pal1 : &q->pal0, pal, sizeof *pal)) break;
			h++;
		}
		u32* clut = row_clut[layer][y];
		tic_blitpal bp = tic_tool_palette_blit(pal, TIC80_PIXEL_COLOR_RGBA8888);
		memcpy(clut, bp.data, 16 * sizeof(u32));
		if (layer) clut[r->clear1 & 15] &= 0x00FFFFFF;
		sceKernelDcacheWritebackRange(clut, 16 * sizeof(u32));
		sceGuClutLoad(2, clut);   // 2 blocks of 8 colours
		if (bank != bound) {
			sceGuTexImage(0, 256, 256, 256, layer_t4[bank]);
			bound = bank;
		}
		sceGuTexFlush();
		int x0 = wrap(ox, TIC80_WIDTH);
		if (!x0) draw_span(0, sy, TIC80_WIDTH, h, 0, y);
		else {   // pixel x shows source x + x0 (wrapping)
			draw_span(x0, sy, TIC80_WIDTH - x0, h, 0, y);
			draw_span(0, sy, x0, h, TIC80_WIDTH - x0, y);
		}
		y += h;
	}
}

static void draw_2x(int tex_x0, int tex_y0) {   // the CPU blit's 256x144 texture: its 240x136 screen part
	draw_span(tex_x0, tex_y0, TIC80_WIDTH, TIC80_HEIGHT, 0, 0);
}

static int pointer_on, pointer_x, pointer_y;   // set by read_input in virtual-mouse mode

// The virtual mouse pointer: a small arrow (TIC-80 pixels at 2x), white with a black edge, tip at (x, y)
static void draw_pointer(int x, int y) {
	static const char* const arrow[] = { "X", "XX", "XWX", "XWWX", "XWWWX", "XWWWWX", "XWWXXX", "XXWX", "X XWX", "   X" };
	typedef struct { u32 color; short x, y, z; } ColorVertex;
	ColorVertex* v = (ColorVertex*)sceGuGetMemory(2 * 40 * sizeof(ColorVertex));
	int n = 0;
	for (int r = 0; r < (int)(sizeof arrow / sizeof arrow[0]); r++) {
		const char* row = arrow[r];
		for (int c = 0; row[c]; ) {
			char ch = row[c];
			int len = 1;
			while (row[c + len] == ch) len++;
			if (ch != ' ' && n < 80) {
				u32 col = ch == 'W' ? 0xFFFFFFFF : 0xFF000000;
				v[n++] = (ColorVertex){ col, (short)((x + c) * 2), (short)((y + r) * 2), 0 };
				v[n++] = (ColorVertex){ col, (short)((x + c + len) * 2), (short)((y + r + 1) * 2), 0 };
			}
			c += len;
		}
	}
	sceGuDisable(GU_TEXTURE_2D);
	sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D, n, 0, v);
	sceGuEnable(GU_TEXTURE_2D);
}

// Draw the TIC-80 screen into a free buffer and latch it for the next vblank.
#ifdef BENCH   // corpus sweep: the drawn 480x272 frame as <game dir>/shot_<name>.ppm (after the GE finished it)
static void* bench_fb;
static void bench_dump(const char* name) {
	// GE block transfers to RAM in 16-row strips: PPSSPP keeps the framebuffer on the host GPU and only writes it
	// back to emulated VRAM for transfers like this one (plain CPU reads of VRAM saw zeros)
	static u32 strip[16 * 480] __attribute__((aligned(64)));
	static unsigned char rows[16 * 480 * 3];
	char path[300];
	if (!bench_fb) return;
	snprintf(path, sizeof path, "%s/shot_%s.ppm", game_dir, name);
	SceUID fd = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
	if (fd < 0) { lr_printf("bench_shot", "%s open failed %08X", name, (unsigned)fd); return; }
	char hdr[32];
	int n = snprintf(hdr, sizeof hdr, "P6 480 272 255\n");
	sceIoWrite(fd, hdr, n);
	void* fb = (void*)((uintptr_t)bench_fb & 0x1FFFFFFF);   // physical VRAM address for the GE
	const u32* s = (const u32*)((uintptr_t)strip | 0x40000000);
	for (int y0 = 0; y0 < 272; y0 += 16) {
		sceKernelDcacheWritebackInvalidateRange(strip, sizeof strip);
		sceGuStart(GU_DIRECT, gu_list);
		sceGuCopyImage(GU_PSM_8888, 0, y0, 480, 16, BUF_W, fb, 0, 0, 480, strip);
		sceGuTexSync();
		sceGuFinish();
		sceGuSync(0, 0);
		unsigned char* o = rows;
		for (int i = 0; i < 16 * 480; i++) { u32 p = s[i]; *o++ = p & 255; *o++ = (p >> 8) & 255; *o++ = (p >> 16) & 255; }
		sceIoWrite(fd, rows, o - rows);
	}
	sceIoClose(fd);
}
#endif

static void video_present(void) {
	const u32* src = NULL;
	int two = 0;
#ifdef BLITCHECK   // test builds: TIC-80's CPU blit as the reference (runs the callbacks one extra time)
	if (!cpu_blit_only) tic_core_blit((tic_mem*)tic);
#endif
	if (!cpu_blit_only) {
		bank_a = &((tic_core*)tic)->memory.ram->vram;   // the two physical screens (tic_core_psp_rows returns the same)
		bank_b = &((tic_core*)tic)->state.vbank.mem;
		bank_copy(0, bank_a);
		bank_copy(1, bank_b);
		// without SCN/BDR nothing runs between the copy and the rows: the 2x16 KB compare can only match
		int ran_callbacks = tic_core_psp_rows((tic_mem*)tic, psp_rows, &bank_a, &bank_b);
		if (ran_callbacks && (!bank_same(0, bank_a) || !bank_same(1, bank_b))) {
			// SCN/BDR wrote to the screen: the CPU blit reads each row after its callback; use it from now on
			lr_line("note", "screen written from SCN/BDR: CPU blit from now on");
			cpu_blit_only = 1;
			bank_copy(0, bank_a);
			bank_copy(1, bank_b);
		}
		for (int y = 0; y < TIC80_HEIGHT && !two; y++) {   // layer 1 shown anywhere?
			int b1 = psp_rows[y].swapped ? 0 : 1;
			if (y == 0 || psp_rows[y].swapped != psp_rows[y - 1].swapped || psp_rows[y].clear1 != psp_rows[y - 1].clear1)
				two = bank_used(b1, psp_rows[y].clear1);
		}
		sceKernelDcacheWritebackRange(layer_t4, sizeof layer_t4);
		ge_frames++;
	} else {
		tic_core_blit((tic_mem*)tic);   // TIC-80's own CPU blit
		src = tic->screen;
		if ((uintptr_t)src & 15) {
			memcpy(tex, src, TIC80_FULLWIDTH * TIC80_FULLHEIGHT * 4);
			src = tex;
		}
		sceKernelDcacheWritebackRange(src, TIC80_FULLWIDTH * TIC80_FULLHEIGHT * 4);
		cpu_frames++;
	}
	void* buf = pspurp_flip_next_draw(&flip);   // neither on screen nor latched: never waits
#ifdef BENCH
	bench_fb = buf;
#endif
	sceGuStart(GU_DIRECT, gu_list);
	sceGuDrawBufferList(GU_PSM_8888, pspurp_flip_vram_off(buf), BUF_W);
	if (!src) {
		sceGuClutMode(GU_PSM_8888, 0, 0x0F, 0);
		sceGuTexMode(GU_PSM_T4, 0, 0, 0);
		sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB);
		draw_layer(0);
		if (two) {
			sceGuEnable(GU_ALPHA_TEST);
			sceGuAlphaFunc(GU_GREATER, 0, 0xFF);
			sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
			draw_layer(1);
			sceGuDisable(GU_ALPHA_TEST);
		}
	} else {
		sceGuTexMode(GU_PSM_8888, 0, 0, 0);
		sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB);
		sceGuTexImage(0, 256, 256, 256, src);
		sceGuTexFlush();
		draw_2x(TIC80_MARGIN_LEFT, TIC80_MARGIN_TOP);
	}
	if (pointer_on) draw_pointer(pointer_x, pointer_y);
	sceGuFinish();
	sceGuSync(0, 0);
#ifdef BLITCHECK
	if (!src) {
		const u32* ref = tic->screen;
		const u32* fb = (const u32*)buf;
		unsigned bad = 0;
		for (int y = 0; y < TIC80_HEIGHT; y++)
			for (int x = 0; x < TIC80_WIDTH; x++) {
				u32 a = ref[(y + TIC80_MARGIN_TOP) * TIC80_FULLWIDTH + x + TIC80_MARGIN_LEFT] & 0xFFFFFF;
				u32 g = fb[(y * 2) * BUF_W + x * 2] & 0xFFFFFF, g2 = fb[(y * 2 + 1) * BUF_W + x * 2 + 1] & 0xFFFFFF;
				if (a != g || a != g2) { if (!bad) lr_printf("blitcheck", "first diff x=%d y=%d cpu=%06X ge=%06X", x, y, (unsigned)a, (unsigned)g); bad++; }
			}
		static unsigned bad_frames, checked;
		checked++;
		if (bad) bad_frames++;
		if ((checked % 300) == 0) lr_printf("blitcheck", "frames=%u bad_frames=%u", checked, bad_frames);
	}
#endif
	pspurp_flip_present(&flip, buf);
	draws++;
}

// ---------------------------------------------------------------------------------------------
// input

#define STICK_DEAD 48
static unsigned int pad_now = 0;

// Per-game controls.cfg (PSPURP, pspurp-launcher docs/CONTROLS.md). Loaded once: ctl_pad[i] = PSP buttons that press
// TIC-80 gamepad button i (up down left right a b x y), ctl_key[] = PSP buttons -> TIC keyboard key. No file: the
// built-in layout below.
// stick: 0 off, 1 the d-pad, 2 the virtual mouse (it moves the pointer; mouse:1/2/3 actions click)
enum { STICK_OFF, STICK_DPAD, STICK_MOUSE };
static int ctl_active = 0, ctl_stick = STICK_DPAD, ctl_nkeys = 0;
static unsigned ctl_pad[8], ctl_click[3];   // click: PSP buttons for the left, right, middle mouse button
static struct { unsigned mask; u8 key; } ctl_key[32];
static float mouse_x = TIC80_WIDTH / 2, mouse_y = TIC80_HEIGHT / 2;   // the virtual mouse, TIC-80 screen pixels

static const char* const tic_key_named[] = { "minus", "equals", "leftbracket", "rightbracket", "backslash", "semicolon",
	"apostrophe", "grave", "comma", "period", "slash", "space", "tab", "return", "backspace", "delete", "insert",
	"pageup", "pagedown", "home", "end", "up", "down", "left", "right", "capslock", "ctrl", "shift", "alt",
	"escape", "f1", "f2", "f3", "f4", "f5", "f6", "f7", "f8", "f9", "f10", "f11", "f12" };
#define TIC_KEY_NAMED ((int)(sizeof tic_key_named / sizeof tic_key_named[0]))

// a TIC-80 key code's name as the controls files spell it ("" when unknown)
static void tic_key_name(int code, char* out) {
	out[0] = 0;
	if (code >= tic_key_a && code <= tic_key_z) { out[0] = (char)('a' + code - tic_key_a); out[1] = 0; }
	else if (code >= tic_key_0 && code <= tic_key_9) { out[0] = (char)('0' + code - tic_key_0); out[1] = 0; }
	else if (code >= tic_key_minus && code - tic_key_minus < TIC_KEY_NAMED) strcpy(out, tic_key_named[code - tic_key_minus]);
}

static int tic_key_by_name(const char* n) {
	const char* const* named = tic_key_named;
	if (n[0] && !n[1]) {
		char ch = n[0] >= 'A' && n[0] <= 'Z' ? n[0] + 32 : n[0];
		if (ch >= 'a' && ch <= 'z') return tic_key_a + (ch - 'a');
		if (ch >= '0' && ch <= '9') return tic_key_0 + (ch - '0');
	}
	if (pctl_strieq(n, "enter")) return tic_key_return;
	for (int i = 0; i < TIC_KEY_NAMED; i++)
		if (pctl_strieq(n, named[i])) return tic_key_minus + i;
	return -1;
}

// ---- controls-seen.txt: what the cart polled while playing (btn/btnp ids, key/keyp codes, mouse()) ----
// The app reads it at the next sync ("asked for while playing" + the editors' pickers). Lines are whole actions
// (tic:a, key:w, mouse:1); new ones are appended (checked every 64 ticks and at the end), at most 64 lines. The
// file's own lines are read back first, so a restart adds nothing twice. Engine side: core/io.c sets the bits.
extern u32 tic_psp_seen_btn, tic_psp_seen_key[4], tic_psp_seen_mouse;
static u32 seen_btn_done, seen_key_done[4], seen_mouse_done;
static int seen_loaded, seen_lines;
static const char* const tic_pad_names[8] = { "up", "down", "left", "right", "a", "b", "x", "y" };

static void seen_mark(const char* a) {
	if (!strncmp(a, "tic:", 4)) {
		for (int k = 0; k < 8; k++) if (pctl_strieq(a + 4, tic_pad_names[k])) seen_btn_done |= 1u << k;
	} else if (!strncmp(a, "mouse:", 6)) seen_mouse_done = 1;
	else {
		int k = tic_key_by_name(!strncmp(a, "key:", 4) ? a + 4 : a);
		if (k >= 0) seen_key_done[(k >> 5) & 3] |= 1u << (k & 31);
	}
}

static void seen_flush(void) {
	u32 nb = tic_psp_seen_btn & 0xFF & ~seen_btn_done, nm = tic_psp_seen_mouse && !seen_mouse_done, nk = 0;
	for (int i = 0; i < 4; i++) nk |= tic_psp_seen_key[i] & ~seen_key_done[i];
	if (!nb && !nm && !nk) return;
	char path[300];
	snprintf(path, sizeof path, "%s/controls-seen.txt", game_dir);
	int fresh = 1;
	if (!seen_loaded) {
		seen_loaded = 1;
		FILE* f = fopen(path, "r");
		if (f) {
			char line[64];
			while (fgets(line, sizeof line, f)) {
				fresh = 0;
				char* e = line + strlen(line);
				while (e > line && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ')) *--e = 0;
				if (line[0] && line[0] != '#') { seen_mark(line); seen_lines++; }
			}
			fclose(f);
		}
		nb &= ~seen_btn_done;
		nm = nm && !seen_mouse_done;
	} else fresh = 0;
	if (!lr_card_begin("controls-seen.txt", 1000000)) { if (fresh) seen_loaded = 0; return; }   /* asleep / low memory: next time */
	FILE* f = fopen(path, "a");
	if (!f) { lr_card_end(); seen_btn_done |= nb; seen_mouse_done |= nm; for (int i = 0; i < 4; i++) seen_key_done[i] |= tic_psp_seen_key[i]; return; }
	if (fresh) fputs("# PSPURP: inputs the game polled while playing (TIC-80 player)\n", f);
	// mouse and keys first: they are the ones no button may send (the PSP editors list the first 24 lines)
	if (nm && seen_lines < 64) { fputs("mouse:1\n", f); seen_lines++; }
	seen_mouse_done |= tic_psp_seen_mouse;
	for (int k = 1; k < 128 && seen_lines < 64; k++) {
		if (!(tic_psp_seen_key[k >> 5] & ~seen_key_done[k >> 5] & (1u << (k & 31)))) continue;
		char n[16];
		tic_key_name(k, n);
		if (n[0]) { fprintf(f, "key:%s\n", n); seen_lines++; }
		seen_key_done[k >> 5] |= 1u << (k & 31);
	}
	for (int i = 0; i < 4; i++) seen_key_done[i] |= tic_psp_seen_key[i];
	for (int k = 0; k < 8 && seen_lines < 64; k++)
		if (nb & (1u << k)) { fprintf(f, "tic:%s\n", tic_pad_names[k]); seen_lines++; }
	seen_btn_done |= tic_psp_seen_btn & 0xFF;
	fclose(f);
	lr_card_end();
}

// Built at start and again when the HOME menu signals new controls (stage 3, live: reload = 1).
static unsigned ctl_block = 0;   // after a reload: PSP inputs held at the swap, ignored until let go
static void load_controls(int reload) {
	static pspurp_controls c;
	static const char* const pads[8] = { "up", "down", "left", "right", "a", "b", "x", "y" };
	ctl_active = 0;
	ctl_stick = STICK_DPAD;
	ctl_nkeys = 0;
	memset(ctl_pad, 0, sizeof ctl_pad);
	memset(ctl_click, 0, sizeof ctl_click);
	int have = pspurp_controls_load(&c, game_dir, "tic80");
	if (have) {
		ctl_active = 1;
		for (int i = 0; i < PCTL_N; i++) {
			const char* v = c.act[i];
			pspurp_action a;
			while (pspurp_action_next(&v, &a)) {
				if (!strcmp(a.kind, "tic")) {
					for (int k = 0; k < 8; k++) if (pctl_strieq(a.arg, pads[k])) ctl_pad[k] |= pspurp_ctl_masks[i];
				} else if (!strcmp(a.kind, "mouse") || !strcmp(a.kind, "click")) {
					int k = pctl_strieq(a.arg, "1") || pctl_strieq(a.arg, "left") ? 0
					      : pctl_strieq(a.arg, "2") || pctl_strieq(a.arg, "right") ? 1
					      : pctl_strieq(a.arg, "3") || pctl_strieq(a.arg, "middle") ? 2 : -1;
					if (k >= 0) ctl_click[k] |= pspurp_ctl_masks[i];
				} else if (!strcmp(a.kind, "key")) {
					int k = tic_key_by_name(a.arg);
					if (k < 0) { lr_line("controls_unknown_key", a.arg); continue; }
					if (ctl_nkeys < (int)(sizeof ctl_key / sizeof ctl_key[0])) {
						ctl_key[ctl_nkeys].mask = pspurp_ctl_masks[i];
						ctl_key[ctl_nkeys++].key = (u8)k;
					}
				}
			}
		}
		ctl_stick = pctl_strieq(c.stick, "off") || pctl_strieq(c.stick, "none") ? STICK_OFF
		          : pctl_strieq(c.stick, "mouse") ? STICK_MOUSE : STICK_DPAD;
		lr_printf("controls", "preset=%s stick=%s up=%x down=%x left=%x right=%x a=%x b=%x x=%x y=%x keys=%d click=%x,%x,%x",
		          c.preset, ctl_stick == STICK_MOUSE ? "mouse" : ctl_stick ? "dpad" : "off", ctl_pad[0], ctl_pad[1],
		          ctl_pad[2], ctl_pad[3], ctl_pad[4], ctl_pad[5], ctl_pad[6], ctl_pad[7], ctl_nkeys, ctl_click[0],
		          ctl_click[1], ctl_click[2]);
	}
	if (reload) {
		lr_printf("note", "controls: reloaded (preset %s)", have ? c.preset : "built-in");
		ctl_block = ~0u;   // everything held now reads as released until let go (no stuck key across the swap)
	} else pspurp_controls_watch(game_dir);
}

#ifdef AUTOINPUT
#include "autoinput.h"
#endif
static tic80_input read_input(void) {
	tic80_input in;
	memset(&in, 0, sizeof in);
	SceCtrlData pad;
	sceCtrlPeekBufferPositive(&pad, 1);
	if (pspurp_controls_changed()) load_controls(1);   // the HOME menu saved new controls (stage 3)
	unsigned int b = pad.Buttons;
#ifdef AUTOINPUT
	b |= autoinput_buttons();
#endif
#ifdef BENCH   // compatibility bench build: scripted input (tools/bench/bench_input.h)
	{
		static unsigned bt;
		unsigned s = bench_buttons(bt++);
		if (s & BB_UP) b |= PSP_CTRL_UP;
		if (s & BB_DOWN) b |= PSP_CTRL_DOWN;
		if (s & BB_LEFT) b |= PSP_CTRL_LEFT;
		if (s & BB_RIGHT) b |= PSP_CTRL_RIGHT;
		if (s & BB_A) b |= PSP_CTRL_CROSS;
		if (s & BB_B) b |= PSP_CTRL_CIRCLE;
		if (s & BB_START) b |= PSP_CTRL_START;
	}
#endif
	int ax = (int)pad.Lx - 128, ay = (int)pad.Ly - 128;
	if (ctl_stick == STICK_DPAD) {
		if (ax < -STICK_DEAD) b |= PSP_CTRL_LEFT;
		if (ax > STICK_DEAD) b |= PSP_CTRL_RIGHT;
		if (ay < -STICK_DEAD) b |= PSP_CTRL_UP;
		if (ay > STICK_DEAD) b |= PSP_CTRL_DOWN;
	} else if (ctl_stick == STICK_MOUSE) {   // pointer speed grows with the tilt: fine aim near the centre
		float v[2] = { 0, 0 };
		int t[2] = { ax, ay };
		for (int i = 0; i < 2; i++) {
			int m = t[i] < 0 ? -t[i] : t[i];
			if (m <= STICK_DEAD / 2) continue;
			float n = (m - STICK_DEAD / 2) / (128.0f - STICK_DEAD / 2);
			v[i] = (n * n * 2.2f + n * 0.4f) * (t[i] < 0 ? -1 : 1);
		}
		mouse_x += v[0];
		mouse_y += v[1];
		if (mouse_x < 0) mouse_x = 0;
		if (mouse_x > TIC80_WIDTH - 1) mouse_x = TIC80_WIDTH - 1;
		if (mouse_y < 0) mouse_y = 0;
		if (mouse_y > TIC80_HEIGHT - 1) mouse_y = TIC80_HEIGHT - 1;
	}
	if (ctl_block) { ctl_block &= b; b &= ~ctl_block; }
	pointer_on = ctl_stick == STICK_MOUSE;
	pointer_x = (int)mouse_x;
	pointer_y = (int)mouse_y;
	if (ctl_stick == STICK_MOUSE) {
		in.mouse.x = (u8)((int)mouse_x + TIC80_OFFSET_LEFT);
		in.mouse.y = (u8)((int)mouse_y + TIC80_OFFSET_TOP);
		in.mouse.left = !!(b & ctl_click[0]);
		in.mouse.right = !!(b & ctl_click[1]);
		in.mouse.middle = !!(b & ctl_click[2]);
	}
	pad_now = b;
	const unsigned int quit = PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER | PSP_CTRL_START;
	if ((b & quit) == quit) exit_requested = 1;

	tic80_gamepad* g = &in.gamepads.first;
	if (ctl_active) {   // the game's controls.cfg
		g->up = !!(b & ctl_pad[0]);
		g->down = !!(b & ctl_pad[1]);
		g->left = !!(b & ctl_pad[2]);
		g->right = !!(b & ctl_pad[3]);
		g->a = !!(b & ctl_pad[4]);
		g->b = !!(b & ctl_pad[5]);
		g->x = !!(b & ctl_pad[6]);
		g->y = !!(b & ctl_pad[7]);
		int k = 0;
		for (int i = 0; i < ctl_nkeys && k < 4; i++) {
			if (!(b & ctl_key[i].mask)) continue;
			int dup = 0;
			for (int j = 0; j < k; j++) dup |= in.keyboard.keys[j] == ctl_key[i].key;
			if (!dup) in.keyboard.keys[k++] = ctl_key[i].key;
		}
		return in;
	}
	g->up = !!(b & PSP_CTRL_UP);
	g->down = !!(b & PSP_CTRL_DOWN);
	g->left = !!(b & PSP_CTRL_LEFT);
	g->right = !!(b & PSP_CTRL_RIGHT);
	g->a = !!(b & PSP_CTRL_CROSS);
	g->b = !!(b & PSP_CTRL_CIRCLE);
	g->x = !!(b & PSP_CTRL_SQUARE);
	g->y = !!(b & PSP_CTRL_TRIANGLE);
	// keyboard: Start = Enter, Select = Space (carts that ask for "press enter/space"), plus the PC
	// keys of TIC-80's default gamepad mapping (Z X A S + arrows) for carts that read key()
	int k = 0;
	if ((b & PSP_CTRL_START) && !(b & (PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER))) in.keyboard.keys[k++] = tic_key_return;
	if (b & PSP_CTRL_SELECT) in.keyboard.keys[k++] = tic_key_space;
	if (k < 4 && (b & PSP_CTRL_CROSS)) in.keyboard.keys[k++] = tic_key_z;
	if (k < 4 && (b & PSP_CTRL_CIRCLE)) in.keyboard.keys[k++] = tic_key_x;
	if (k < 4 && (b & PSP_CTRL_UP)) in.keyboard.keys[k++] = tic_key_up;
	if (k < 4 && (b & PSP_CTRL_DOWN)) in.keyboard.keys[k++] = tic_key_down;
	if (k < 4 && (b & PSP_CTRL_LEFT)) in.keyboard.keys[k++] = tic_key_left;
	if (k < 4 && (b & PSP_CTRL_RIGHT)) in.keyboard.keys[k++] = tic_key_right;
	return in;
}

// ---------------------------------------------------------------------------------------------
// TIC-80 callbacks

static int traces = 0;
static void on_trace(const char* text, u8 color) {
#ifdef AUTOINPUT
	autoinput_trace(text);
#endif
	if (traces++ < 20) lr_line("trace", text);
}
static void on_error(const char* info) {
	if (cart_error) return;
	cart_error = strstr(info ? info : "", "not enough memory") ? 2 : 1;   // Lua's out-of-memory error
	snprintf(error_text, sizeof error_text, "%s", info ? info : "unknown error");
}
static void on_cart_exit(void) { exit_requested = 1; }

static u64 counter_base;   // time() counts from the cart start (float32 Lua numbers keep ms precision)
// time() is a syscall here (slow, and dear in PPSSPP); carts call it per tile in map() remaps or per particle.
// Read the clock on every 8th call (and the first one of each tick): it stays monotonic and moves on in
// busy-wait loops, only a few microseconds stale.
static u64 counter_cached;
static unsigned counter_calls;
#ifdef BENCH   // the virtual clock of tools/bench/hostrun.c (16.667 ms per tick + 1 us per call): time() matches
static unsigned bench_tick;   // the host run tick for tick, so both runs show the same frames at the same tick
static u64 counter(void* d) { (void)counter_cached; return (u64)bench_tick * 16667 + counter_calls++; }
static s32 bench_tstamp(tic_mem* m) { return (s32)(BENCH_EPOCH + bench_tick / 60); }   // as hostrun: no wall clock
#else
static u64 counter(void* d) {
	if ((counter_calls++ & 7) == 0) counter_cached = sceKernelGetSystemTimeWide() - counter_base;
	return counter_cached;
}
#endif
static u64 freq(void* d) { return 1000000; }

// ---------------------------------------------------------------------------------------------
// pmem

static u32 pmem_saved[TIC_PERSISTENT_SIZE];

static void pmem_load(void) {
	tic_mem* m = (tic_mem*)tic;
	FILE* f = fopen(pmem_path, "rb");
	if (!f) return;
	u32 buf[TIC_PERSISTENT_SIZE];
	memset(buf, 0, sizeof buf);
	size_t n = fread(buf, 1, sizeof buf, f);
	fclose(f);
	memcpy(m->ram->persistent.data, buf, sizeof buf);
	memcpy(pmem_saved, buf, sizeof buf);
	lr_printf("pmem", "loaded %u bytes", (unsigned)n);
}

static void pmem_save(int force) {
	tic_mem* m = (tic_mem*)tic;
	if (!tic || !pmem_path[0]) return;
	if (memcmp(pmem_saved, m->ram->persistent.data, sizeof pmem_saved) == 0) return;
	// never create a file for an all-zero pmem the cart never touched
	static const u32 zero[TIC_PERSISTENT_SIZE];
	if (!force && memcmp(zero, m->ram->persistent.data, sizeof zero) == 0) {
		FILE* t = fopen(pmem_path, "rb");
		if (!t) { memcpy(pmem_saved, m->ram->persistent.data, sizeof pmem_saved); return; }
		fclose(t);
	}
	// card-safe (cardfile.c): not asleep, not below the memory floor, one card writer, .new + rename; when the card
	// is off the data stays in RAM and the main loop writes it once allowed (card_write_retry)
	card_write_file(pmem_path, m->ram->persistent.data, (int)sizeof pmem_saved);
	memcpy(pmem_saved, m->ram->persistent.data, sizeof pmem_saved);
}

// ---------------------------------------------------------------------------------------------

static void trim(char* s) {
	char* e = s + strlen(s);
	while (e > s && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
}

static void read_launch_file(void) {
	char p[300];
	snprintf(p, sizeof p, "%s/pspurp-launch.txt", eboot_dir);
	FILE* f = fopen(p, "r");
	if (!f) return;
	char line[320];
	while (fgets(line, sizeof line, f)) {
		trim(line);
		char* eq = strchr(line, '=');
		if (!eq || line[0] == '#') continue;
		*eq = 0;
		const char* v = eq + 1;
		if (!strcmp(line, "rom") && *v) {
			if (strchr(v, ':') || v[0] == '/') snprintf(cart_path, sizeof cart_path, "%s", v);
			else snprintf(cart_path, sizeof cart_path, "%s/%s", eboot_dir, v);
		} else if (!strcmp(line, "return")) snprintf(return_path, sizeof return_path, "%s", v);
	}
	fclose(f);
}

static void* read_file(const char* path, int* size) {
	FILE* f = fopen(path, "rb");
	if (!f) return NULL;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	void* buf = n > 0 ? malloc(n) : NULL;
	if (buf && fread(buf, 1, n, f) != (size_t)n) { free(buf); buf = NULL; }
	fclose(f);
	*size = (int)n;
	return buf;
}

int main(int argc, char* argv[]) {
	scePowerSetClockFrequency(333, 333, 166);
	pspSdkDisableFPUExceptions();
	lr_measure_heap_kb();

	home_sema = sceKernelCreateSema("tic home", 0, 0, 1, NULL);
	SceUID wd = sceKernelCreateThread("tic home wd", home_watchdog, 0x11, 0x2000, PSP_THREAD_ATTR_USER, NULL);
	if (wd >= 0) sceKernelStartThread(wd, 0, NULL);
	SceUID th = sceKernelCreateThread("tic callbacks", callback_thread, 0x11, 0x1000, PSP_THREAD_ATTR_USER, NULL);
	if (th >= 0) sceKernelStartThread(th, 0, NULL);

	if (argc > 0 && argv[0]) {
		snprintf(eboot_dir, sizeof eboot_dir, "%s", argv[0]);
		char* s = strrchr(eboot_dir, '/');
		if (s) *s = 0;
	}
	// argv[1] = "pspurp-return=..." (PSPURP's dev boot / launcher return tag) is not a cart: use pspurp-launch.txt
	if (argc > 1 && argv[1] && argv[1][0] && strncmp(argv[1], "pspurp-return=", 14)) {
		snprintf(cart_path, sizeof cart_path, "%s", argv[1]);
		if (argc > 2 && argv[2]) snprintf(return_path, sizeof return_path, "%s", argv[2]);
	} else {
		read_launch_file();
		if (!cart_path[0]) snprintf(cart_path, sizeof cart_path, "%s/game.tic", eboot_dir);
	}
	if (!strcmp(return_path, "none")) return_path[0] = 0;

	// game folder = the cart's folder; pmem = <cart without extension>.pmem
	snprintf(game_dir, sizeof game_dir, "%s", cart_path);
	{
		char* s = strrchr(game_dir, '/');
		if (s) *s = 0;
		else snprintf(game_dir, sizeof game_dir, "%s", eboot_dir);
		const char* base = strrchr(cart_path, '/');
		base = base ? base + 1 : cart_path;
		char name[320];
		snprintf(name, sizeof name, "%s", base);
		char* dot = strrchr(name, '.');
		if (dot) *dot = 0;
		snprintf(pmem_path, sizeof pmem_path, "%s/%s.pmem", game_dir, name);
		char lr[300];
		snprintf(lr, sizeof lr, "%s/lastrun.log", game_dir);
		lr_start(lr, "tic80", "1.2 " PSP_GIT_VERSION, base, game_dir, return_path);
		lr_printf("mem", "free_kb=%u max_kb=%u total_kb=%u heap_kb=%u", (unsigned)sceKernelTotalFreeMemSize() / 1024,
		          (unsigned)sceKernelMaxFreeMemSize() / 1024, lr_heap_kb_value() + (unsigned)sceKernelTotalFreeMemSize() / 1024,
		          lr_heap_kb_value());
	}

	load_controls(0);
	sceCtrlSetSamplingCycle(0);
	sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
	video_init();
	tex = (u32*)memalign(64, TIC80_FULLWIDTH * TIC80_FULLHEIGHT * 4);
	if (!tex) psp_fatal("Out of memory (screen)", "oom");
	lr_milestone("booted");

	int size = 0;
	void* cart = read_file(cart_path, &size);
	lr_printf("milestone", "cart_read bytes=%d", size);
	if (!cart) {
		char m[400];
		snprintf(m, sizeof m, "Could not read the cart:\n%s", cart_path);
		psp_fatal(m, "error");
	}
	tic = tic80_create(RATE, TIC80_PIXEL_COLOR_RGBA8888);
	if (!tic) psp_fatal("Out of memory (TIC-80 core)", "oom");
	lr_milestone("core_created");
	tic->callback.trace = on_trace;
	tic->callback.error = on_error;
	tic->callback.exit = on_cart_exit;
	tic80_load(tic, cart, size);
#ifdef BENCH
	((tic_core*)tic)->api.tstamp = bench_tstamp;
#endif
	free(cart);
	lr_milestone("cart_parsed");
	{	// the "script:" tag (any comment style); TIC-80 runs untagged carts as Lua
		const char* code = ((tic_mem*)tic)->cart.code.data;
		const char* t = strstr(code, "script:");
		if (t && t - code < 4096) {
			t += 7;
			while (*t == ' ' || *t == '\t') t++;
			char lang[16];
			int n = 0;
			while (n < 15 && ((t[n] >= 'a' && t[n] <= 'z') || (t[n] >= 'A' && t[n] <= 'Z'))) { lang[n] = t[n]; n++; }
			lang[n] = 0;
			if (n && strcasecmp(lang, "lua")) {
				char m[200];
				lr_printf("script", "%s", lang);
				snprintf(m, sizeof m, "This cart is written in %s.\nThis TIC-80 player runs Lua carts only.", lang);
				psp_fatal(m, "error");
			}
		}
	}
	{	// newer carts name their language in a LANG chunk instead of the tag
		const tic_script* sc = tic_get_script((tic_mem*)tic);
		u8 lang = ((tic_mem*)tic)->cart.lang;
		if (!sc || !sc->name || (lang && sc->id != lang)) {
			lr_printf("script", "lang id %u", (unsigned)lang);
			psp_fatal("This cart is not written in Lua.\nThis TIC-80 player runs Lua carts only.", "error");
		}
	}
	pmem_load();
	lr_milestone("game_loaded");
	lr_printf("mem", "after_load free_kb=%u max_kb=%u", (unsigned)sceKernelTotalFreeMemSize() / 1024,
	          (unsigned)sceKernelMaxFreeMemSize() / 1024);

	audio_start();
	lr_milestone("audio_started");
	counter_base = sceKernelGetSystemTimeWide();

	unsigned int next_vcount = sceDisplayGetVcount();
	uint64_t lr_t0 = sceKernelGetSystemTimeWide(), busy = 0;
#ifdef BENCH
	uint64_t bench_t0 = lr_t0;
#endif
	uint32_t ticks = 0, ticks0 = 0, draws0 = 0, worst = 0, resyncs = 0;
	uint64_t present_us = 0;
	int first = 1, skipped_last = 0;

	while (!exit_requested) {
		// pace on the vblank counter: one tick per vblank; a late tick runs at once, a long stall resyncs
		unsigned int vc = sceDisplayGetVcount();
		int late = (int)(vc - next_vcount) > 0;
		if ((int)(next_vcount - vc) > 0)
			while ((int)(next_vcount - sceDisplayGetVcount()) > 0) sceDisplayWaitVblankStart();
		if ((int)(vc - next_vcount) > 8) {
			next_vcount = vc;
			resyncs++;
			late = 0;
		}
		next_vcount++;
		uint64_t t0 = sceKernelGetSystemTimeWide();

		tic80_input in = read_input();
		counter_calls = 0;
#ifdef BENCH
		bench_tick = ticks;
		int bench_shot = bench_is_shot(ticks + 1);   // this tick's frame gets dumped: never skip its draw
#endif
		// a late tick skips the screen conversion + GE draw (the cart still runs every tick)
		if (first) lr_milestone("first_tick_start");   // compiles the code + runs the cart's top level, then TIC()
		tic80_tick_noblit(tic, in, counter, freq);
		uint32_t tick_us = (uint32_t)(sceKernelGetSystemTimeWide() - t0);
		if (first) lr_milestone(cart_error ? "first_tick_error" : "first_tick_done");
		if (cart_error == 2) { lr_line("oom", "Lua: not enough memory"); psp_fatal(error_text, "oom"); }
		if (cart_error) psp_fatal(error_text, "error");
		// a late tick skips its draw, but at most 2 in a row (the draw of a SCN/BDR cart runs its Lua callbacks,
		// so drawing every tick would slow the game itself down). Only when skipping can help: a tick that alone
		// takes longer than a frame can never catch up to 60 ticks/s, and skipping its draw only showed every 3rd
		// tick (EMUUROM on the PSP: 11 ticks/s shown at 4 fps). Those ticks are all drawn.
#ifdef BENCH
		if (bench_shot) late = 0;
#endif
		if (first || !late || skipped_last >= 2 || tick_us > 16000) {
			skipped_last = 0;
			uint32_t p0 = sceKernelGetSystemTimeLow();
			video_present();
			if (first) lr_milestone("first_present");
			present_us += sceKernelGetSystemTimeLow() - p0;
		} else {
			draw_skips++;
			skipped_last++;
		}
		if (first) { first = 0; lr_milestone("first_frame"); lr_printf("mem", "after_init free_kb=%u max_kb=%u (the HOME menu overlay needs a 272 KB block)", (unsigned)sceKernelTotalFreeMemSize() / 1024, (unsigned)sceKernelMaxFreeMemSize() / 1024); }
		ticks++;
		if ((ticks & 63) == 0) { pmem_save(0); seen_flush(); }
#ifdef BENCH
		if (bench_shot) { char nm[16]; snprintf(nm, sizeof nm, "%u", (unsigned)ticks); bench_dump(nm); }
#endif

		uint32_t used = (uint32_t)(sceKernelGetSystemTimeWide() - t0);
		busy += used;
		if (used > worst) worst = used;
		uint64_t now = sceKernelGetSystemTimeWide();
		if (now - lr_t0 >= STATS_US || (ticks == 600)) {   // stats after 10 s, then every 30 s (tenths)
			uint32_t dt = (uint32_t)(now - lr_t0);
			unsigned f10 = (unsigned)((uint64_t)(draws - draws0) * 10000000 / dt);
			unsigned t10 = (unsigned)((uint64_t)(ticks - ticks0) * 10000000 / dt);
			char st[384];
#ifdef PSP_GCSTATS
			extern unsigned int psp_gc_us;
			unsigned gcp = (unsigned)((uint64_t)psp_gc_us * 100 / dt);
			psp_gc_us = 0;
#else
			unsigned gcp = 0;
#endif
			snprintf(st, sizeof st, "fps=%u.%u ticks=%u.%u busy=%u%% video=%u%% snd=%u%% gc=%u%% ge_frames=%u cpu_frames=%u worst_ms=%u silent=%u audio_err=%u resyncs=%u free_kb=%u heap_used_kb=%u slab_kb=%u fft=%u%% vqt=%u%% vqt_init_ms=%u",
			         f10 / 10, f10 % 10, t10 / 10, t10 % 10, (unsigned)(busy * 100 / dt),
			         (unsigned)(present_us * 100 / dt), (unsigned)((uint64_t)synth_us * 100 / dt), gcp, (unsigned)ge_frames, (unsigned)cpu_frames, (unsigned)(worst / 1000),
			         (unsigned)audio_stale, (unsigned)audio_errors, (unsigned)resyncs,
			         (unsigned)sceKernelTotalFreeMemSize() / 1024, (unsigned)mallinfo().uordblks / 1024, psp_lua_slab_kb(),
			         (unsigned)((uint64_t)FFT_PspUs * 100 / dt), (unsigned)((uint64_t)FFT_PspVqtUs * 100 / dt),
			         (unsigned)(FFT_PspVqtInitUs / 1000));
			FFT_PspUs = FFT_PspVqtUs = 0;
			synth_us = 0;
			lr_stats(st);
			lr_t0 = now; ticks0 = ticks; draws0 = draws; worst = 0; busy = 0; present_us = 0; ge_frames = cpu_frames = 0;
		}
		card_write_retry(0);   // memory floor poll + deferred pmem writes (no pmem write while asleep: lr_suspend)
#ifdef BENCH   // the end of the scripted run: a line for the bench, 2 s for its screenshot, then leave
		if (ticks >= BENCH_TICKS || now - bench_t0 >= 40000000ull) {
			lr_printf("bench_done", "ticks=%u secs=%u", (unsigned)ticks, (unsigned)((now - bench_t0) / 1000000));
			if (!bench_is_shot(ticks)) {   // the time cap: this tick's frame (drawn again if it was skipped)
				if (skipped_last) video_present();
				bench_dump("end");
			}
			sceKernelDelayThread(2000000);
			exit_requested = 1;
		}
#endif
	}

	seen_flush();
	pmem_save(1);
	card_write_retry(1);
	if (card_write_pending()) lr_printf("error", "%d card write(s) still deferred at exit (asleep or low memory)", card_write_pending());
	psp_leave(home_requested ? "home" : "quit");
}

// TIC-80's deprecated GIF cover chunk is only shown by the studio: no GIF decoder in this build
#include "ext/gif.h"
gif_image* gif_read_data(const void* buffer, int size) { return NULL; }
void gif_close(gif_image* image) {}
