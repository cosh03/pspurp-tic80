// Test builds only (-DAUTOINPUT, never in releases): scripted input for repeatable hardware timing runs without
// anyone holding the PSP. Times are seconds since the player started.
//   0-8 s nothing; 8-11 s hold Cross; then tap Cross every 2 s until the cart traces a line starting with
//   AUTOINPUT_MARK (default "NEWENT": EMUUROM's world init) or until 90 s; then 40 s without input; then tap Cross
//   every 2 s for 10 s (starts the game from a title), 60 s without input, and quit.
// Carts that never trace the mark simply get the taps until 90 s.
#pragma once
#ifndef AUTOINPUT_MARK
#define AUTOINPUT_MARK "NEWENT"
#endif
static uint64_t ai_t0, ai_mark;
static void autoinput_trace(const char* text) {
	if (!ai_mark && text && !strncmp(text, AUTOINPUT_MARK, strlen(AUTOINPUT_MARK))) {
		ai_mark = sceKernelGetSystemTimeWide();
		lr_line("autoinput", "mark seen: inputs stop for 40 s");
	}
}
static unsigned autoinput_buttons(void) {
	uint64_t now = sceKernelGetSystemTimeWide();
	if (!ai_t0) ai_t0 = now;
	unsigned ms = (unsigned)((now - ai_t0) / 1000);
	if (!ai_mark && ms >= 90000) { ai_mark = now; lr_line("autoinput", "no mark by 90 s"); }
	if (!ai_mark) {
		if (ms < 8000) return 0;
		if (ms < 11000) return PSP_CTRL_CROSS;
		return ms % 2000 < 150 ? PSP_CTRL_CROSS : 0;
	}
	unsigned m = (unsigned)((now - ai_mark) / 1000);
	if (m < 40000) return 0;
	if (m < 50000) return m % 2000 < 150 ? PSP_CTRL_CROSS : 0;
	if (m >= 110000) { lr_line("autoinput", "done"); exit_requested = 1; }
	return 0;
}
