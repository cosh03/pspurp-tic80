// Scripted bench input (shared by the PSP BENCH build and the host runner): same buttons on the same tick.
// Gets carts past title screens: A every 2 s, Enter (PSP Start) every 4 s, a d-pad wiggle every 8 s.
#pragma once
enum { BB_UP = 1, BB_DOWN = 2, BB_LEFT = 4, BB_RIGHT = 8, BB_A = 16, BB_B = 32, BB_START = 64 };
// tstamp() in bench runs: this epoch + the virtual clock's seconds (carts seed from it, e.g. 20 Second Arcade)
#define BENCH_EPOCH 1765411200u
#define BENCH_TICKS 1500   // 25 s at 60 ticks/s
// Frame dumps (corpus sweep): the frame after this many ticks, PSP (480x272 framebuffer) and host (256x144) alike
static const unsigned bench_shots[] = { 300, 900, BENCH_TICKS };
static int bench_is_shot(unsigned t) {
	for (unsigned i = 0; i < sizeof bench_shots / sizeof bench_shots[0]; i++) if (bench_shots[i] == t) return 1;
	return 0;
}
static unsigned bench_buttons(unsigned t) {
	unsigned b = 0;
	if (t < 90) return 0;
	if (t % 120 < 6) b |= BB_A;
	if (t % 240 >= 60 && t % 240 < 66) b |= BB_START;
	unsigned w = t % 480;
	if (w >= 20 && w < 70) b |= BB_RIGHT;
	else if (w >= 140 && w < 190) b |= BB_LEFT;
	else if (w >= 260 && w < 290) b |= BB_UP;
	else if (w >= 380 && w < 410) b |= BB_DOWN;
	return b;
}
