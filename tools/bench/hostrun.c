// Host (Linux) TIC-80 runner for the compatibility bench: same core sources, same scripted input as the PSP
// BENCH build, no window. hostrun <cart> <out.ppm> [ticks]. Prints: first_frame / trace / error / exit /
// hang / done lines, and ms per tick. A virtual clock (16.667 ms per tick, +1 us per time() call) keeps runs
// deterministic. Build: see build-host.sh.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <time.h>
#include "tic80.h"
#include "tic.h"
#include "api.h"
#include "core/core.h"
#include "bench_input.h"

static unsigned tick_no, calls, traces, errored, exited;
static u64 counter(void* d) { return (u64)tick_no * 16667 + calls++; }
static u64 freq(void* d) { return 1000000; }
static s32 bench_tstamp(tic_mem* m) { return (s32)(BENCH_EPOCH + tick_no / 60); }   // no wall clock in bench runs
static void on_trace(const char* t, u8 c) { if (traces++ < 10) printf("trace %.200s\n", t); }
static void on_error(const char* e) { if (!errored++) { printf("error %s\n", e); fflush(stdout); } }
static void on_exit_(void) { exited = 1; }
static void on_alarm(int s) { char m[64]; int n = snprintf(m, sizeof m, "hang tick=%u\n", tick_no); write(1, m, n); _exit(3); }
static double now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec + ts.tv_nsec / 1e9; }
static void dump_ppm(tic80* tic, const char* path) {
	FILE* o = fopen(path, "wb");
	if (!o) return;
	fprintf(o, "P6 %d %d 255\n", TIC80_FULLWIDTH, TIC80_FULLHEIGHT);
	for (int i = 0; i < TIC80_FULLWIDTH * TIC80_FULLHEIGHT; i++) { u32 p = tic->screen[i]; u8 c[3] = { p & 255, (p >> 8) & 255, (p >> 16) & 255 }; fwrite(c, 1, 3, o); }
	fclose(o);
}

int main(int argc, char** argv) {
	FILE* f = fopen(argv[1], "rb"); if (!f) return 2;
	fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
	void* buf = malloc(n); fread(buf, 1, n, f); fclose(f);
	unsigned total = argc > 3 ? atoi(argv[3]) : BENCH_TICKS;
	tic80* tic = tic80_create(44100, TIC80_PIXEL_COLOR_RGBA8888);
	tic->callback.trace = on_trace; tic->callback.error = on_error; tic->callback.exit = on_exit_;
	tic80_load(tic, buf, n);
	((tic_core*)tic)->api.tstamp = bench_tstamp;
	if (getenv("HOSTRUN_DUMP")) {   // the code as the core loaded it
		FILE* d = fopen(getenv("HOSTRUN_DUMP"), "wb");
		const char* c = ((tic_mem*)tic)->cart.code.data;
		fwrite(c, 1, strlen(c), d); fclose(d);
	}
	signal(SIGALRM, on_alarm);
	double t0 = now(), worst = 0;
	for (tick_no = 0; tick_no < total && !errored && !exited; tick_no++) {
		tic80_input in; memset(&in, 0, sizeof in);
		unsigned b = bench_buttons(tick_no); int k = 0;
		tic80_gamepad* g = &in.gamepads.first;
		g->up = !!(b & BB_UP); g->down = !!(b & BB_DOWN); g->left = !!(b & BB_LEFT); g->right = !!(b & BB_RIGHT);
		g->a = !!(b & BB_A); g->b = !!(b & BB_B);
		if (b & BB_START) in.keyboard.keys[k++] = tic_key_return;
		if (b & BB_A) in.keyboard.keys[k++] = tic_key_z;
		if (k < 4 && (b & BB_UP)) in.keyboard.keys[k++] = tic_key_up;
		if (k < 4 && (b & BB_DOWN)) in.keyboard.keys[k++] = tic_key_down;
		if (k < 4 && (b & BB_LEFT)) in.keyboard.keys[k++] = tic_key_left;
		if (k < 4 && (b & BB_RIGHT)) in.keyboard.keys[k++] = tic_key_right;
		alarm(tick_no ? 5 : 20);
		double a = now();
		tic80_tick(tic, in, counter, freq);
		tic80_sound(tic);
		double d = now() - a; if (tick_no && d > worst) worst = d;
		calls = 0;
		if (tick_no == 0 && !errored) printf("first_frame\n");
		if (bench_is_shot(tick_no + 1) && !errored) {   // <out minus .ppm>_<ticks>.ppm, as the PSP BENCH shots
			char p[1024]; int l = strlen(argv[2]); if (l > 4 && !strcmp(argv[2] + l - 4, ".ppm")) l -= 4;
			snprintf(p, sizeof p, "%.*s_%u.ppm", l, argv[2], tick_no + 1); dump_ppm(tic, p);
		}
	}
	alarm(0);
	printf("%s ticks=%u ms_per_tick=%.3f worst_ms=%.1f\n", exited ? "exit" : errored ? "stopped" : "done", tick_no,
	       (now() - t0) * 1000 / (tick_no ? tick_no : 1), worst * 1000);
	dump_ppm(tic, argv[2]);
	return 0;
}
