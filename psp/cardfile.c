/* Card-safe whole-file writes for the player's saves and config (PSPURP card-write safety, HW 2026-12-04).
 * Same file in fake08-psp, tic80-psp, bitsy-psp and pspurp-love / lovewrap-psp.
 *
 * Every save / config file goes through card_write_file: written only when lastrun.c allows card writes (not
 * asleep, free user memory above LR_MEM_FLOOR_KB) and under its card locks (no other card write beside it), to
 * <path>.new and then renamed over <path> (a power loss never leaves half a save). When the card is off, or the
 * locks are busy, the data is kept in RAM (latest wins per path) and card_write_retry() — called from the main loop
 * — writes it as soon as the card is allowed again: a save is never dropped silently. Nothing is logged while the
 * locks are held. */
#include <pspkernel.h>
#include <pspiofilemgr.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lastrun.h"
#include "cardfile.h"

#define CARD_WRITE_CAP (8 << 20)
typedef struct Pending { struct Pending *next; char *path; char *data; int len; int tries; } Pending;
static Pending *pend;
static SceUID pend_sema = -1;      /* guards the list (the writers may be on different threads) */
static unsigned long long retry_t;
static void plock(void) { if (pend_sema < 0) pend_sema = sceKernelCreateSema("cardfile", 0, 1, 1, NULL); sceKernelWaitSema(pend_sema, 1, NULL); }
static void punlock(void) { sceKernelSignalSema(pend_sema, 1); }

/* 1 = written, 0 = refused / failed (nothing is logged here: the caller holds no lock and logs) */
static int write_now(const char *path, const void *data, int len, int *err) {
	char tmp[300];
	*err = 0;
	if (len < 0 || len > CARD_WRITE_CAP || snprintf(tmp, sizeof tmp, "%s.new", path) >= (int)sizeof tmp) { *err = -1; return 0; }
	if (!lr_card_begin(path, 3000000)) return 0;
	SceUID f = sceIoOpen(tmp, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
	int ok = f >= 0 && (len == 0 || sceIoWrite(f, data, len) == len);
	if (f >= 0) sceIoClose(f);
	if (ok) { sceIoRemove(path); ok = sceIoRename(tmp, path) >= 0; }   /* FAT: rename does not replace a file */
	else if (f >= 0) sceIoRemove(tmp);
	lr_card_end();
	if (!ok) *err = f < 0 ? (int)f : -2;
	return ok;
}

static void queue(const char *path, const void *data, int len) {
	plock();
	Pending *p = pend;
	while (p && strcmp(p->path, path)) p = p->next;
	char *d = (char *)malloc(len > 0 ? len : 1);
	if (!d) { punlock(); lr_tty_line("card write LOST (no memory to keep it): ", path); return; }
	if (len > 0) memcpy(d, data, len);
	if (p) { free(p->data); p->data = d; p->len = len; punlock(); return; }
	p = (Pending *)calloc(1, sizeof *p);
	char *ps = p ? strdup(path) : NULL;
	if (!ps) { free(p); free(d); punlock(); lr_tty_line("card write LOST (no memory to keep it): ", path); return; }
	p->path = ps; p->data = d; p->len = len;
	p->next = pend; pend = p;
	punlock();
}

int card_write_file(const char *path, const void *data, int len) {
	int err;
	/* an older deferred copy of the same file must not overwrite this one later */
	plock();
	for (Pending **pp = &pend; *pp; pp = &(*pp)->next)
		if (!strcmp((*pp)->path, path)) { Pending *p = *pp; *pp = p->next; free(p->path); free(p->data); free(p); break; }
	punlock();
	if (write_now(path, data, len, &err)) return 1;
	if (err) { lr_printf("error", "card write failed: %s (%d bytes, err %d)", path, len, err); return 0; }
	queue(path, data, len);
	lr_tty_line("card write deferred (kept in RAM, retried): ", path);
	return 0;
}

int card_write_pending(void) { int n = 0; plock(); for (Pending *p = pend; p; p = p->next) n++; punlock(); return n; }

const char *card_pending_data(const char *path, int *len) {
	const char *r = NULL;
	plock();
	for (Pending *p = pend; p; p = p->next) if (!strcmp(p->path, path)) { r = p->data; if (len) *len = p->len; break; }
	punlock();
	return r;
}

void card_write_retry(int force) {
	if (!pend) { lr_mem_low(); return; }
	unsigned long long t = sceKernelGetSystemTimeWide();
	if (!force && t - retry_t < 500000ULL) return;
	retry_t = t;
	if (!lr_card_ok()) return;
	for (;;) {
		plock();
		Pending *p = pend;
		if (p) pend = p->next;
		punlock();
		if (!p) return;
		int err;
		if (write_now(p->path, p->data, p->len, &err)) {
			lr_printf("cardwrite", "%s written after deferral (%d bytes)", p->path, p->len);
		} else if (err || ++p->tries > 100) {
			lr_printf("error", "card write failed after deferral: %s (%d bytes, err %d, tries %d)", p->path, p->len, err, p->tries);
		} else {        /* still not allowed: back on the list, try again later */
			plock();
			Pending *q = pend;
			while (q && strcmp(q->path, p->path)) q = q->next;
			if (q) { free(p->path); free(p->data); free(p); }   /* a newer copy was queued meanwhile */
			else { p->next = pend; pend = p; }
			punlock();
			return;
		}
		free(p->path); free(p->data); free(p);
	}
}
