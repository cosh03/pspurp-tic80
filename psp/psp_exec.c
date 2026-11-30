// Compiled as C++ (see Makefile). Stub for kernel_functions.prx copied from
// retro-launcher/pspurp_launch.c (what psp-build-exports -s would generate).
#include "psp_exec.h"
#include <pspkernel.h>
#include <pspmodulemgr.h>
#include <psploadexec.h>
#include <sys/stat.h>
#include <stdio.h>
#include <string.h>

void exitspawn_kernel(const char *fileName, SceSize args, void *argp);

__asm__(
	"	.set push\n"
	"	.pushsection .rodata.sceResident, \"a\"\n"
	"	.word 0\n"
	"__stub_modulestr_kernel_functions:\n"
	"	.asciz \"kernel_functions\"\n"
	"	.align 2\n"
	"	.popsection\n"
	"	.pushsection .lib.stub, \"a\", @progbits\n"
	"	.word __stub_modulestr_kernel_functions\n"
	"	.word 0x40090000\n"
	"	.word 0x00010005\n"
	"	.word __stub_idtable_kernel_functions\n"
	"	.word __stub_text_kernel_functions\n"
	"	.popsection\n"
	"	.pushsection .rodata.sceNid, \"a\"\n"
	"__stub_idtable_kernel_functions:\n"
	"	.word 0xC2E1F88E\n"
	"	.popsection\n"
	"	.pushsection .sceStub.text, \"ax\", @progbits\n"
	"__stub_text_kernel_functions:\n"
	"	.set noreorder\n"
	"	.globl exitspawn_kernel\n"
	"	.type exitspawn_kernel, @function\n"
	"	.ent exitspawn_kernel, 0\n"
	"exitspawn_kernel:\n"
	"	jr $ra\n"
	"	nop\n"
	"	.end exitspawn_kernel\n"
	"	.size exitspawn_kernel, .-exitspawn_kernel\n"
	"	.popsection\n"
	"	.set pop\n");

static int exists(const char *p) {
	struct stat st;
	return stat(p, &st) == 0;
}

static int load_prx(const char *prx) {
	SceKernelLMOption opt;
	memset(&opt, 0, sizeof opt);
	opt.size = sizeof opt;
	opt.mpidtext = opt.mpiddata = 1; /* kernel partition */
	opt.access = 1;
	int id = sceKernelLoadModule(prx, 0, &opt);
	if (id >= 0) {
		int st = 0;
		id = sceKernelStartModule(id, (int)strlen(prx) + 1, (void *)prx, &st, NULL);
	}
	return id;
}

int psp_exec_eboot(const char *eboot, const char *own_dir, char *err, int errlen) {
	return psp_exec_eboot2(eboot, NULL, own_dir, err, errlen);
}

int psp_exec_eboot2(const char *eboot, const char *arg1, const char *own_dir, char *err, int errlen) {
	static char prx[256], arg[512];
	int alen;
	if (!exists(eboot)) {
		snprintf(err, errlen, "missing %s", eboot);
		return -1;
	}
	/* argp = NUL-separated argv: [0] the EBOOT itself, [1] optional (e.g. "pspurp-return=quit") */
	snprintf(arg, sizeof arg, "%s", eboot);
	alen = (int)strlen(arg) + 1;
	if (arg1 && alen + (int)strlen(arg1) + 1 <= (int)sizeof arg) {
		memcpy(arg + alen, arg1, strlen(arg1) + 1);
		alen += (int)strlen(arg1) + 1;
	}
	/* kernel_functions.prx: next to this EBOOT, in the folder of the EBOOT being started (the
	   PSPURP launcher: PSP/GAME/PSPURP/), then RetroArch's (PSPURP launch protocol) */
	static char edir[256];
	snprintf(edir, sizeof edir, "%s", eboot);
	char *sl = strrchr(edir, '/');
	if (sl) *sl = 0;
	const char *dirs[3] = { own_dir, edir, "ms0:/PSP/GAME/RetroArch" };
	for (int i = 0; i < 3; i++) {
		snprintf(prx, sizeof prx, "%s/kernel_functions.prx", dirs[i]);
		if (exists(prx) && load_prx(prx) >= 0) {
			exitspawn_kernel(arg, alen, arg);
			break; /* only returns on failure */
		}
	}
	/* fallback (works on some CFWs from user mode) */
	struct SceKernelLoadExecParam p;
	memset(&p, 0, sizeof p);
	p.size = sizeof p;
	p.args = alen;
	p.argp = arg;
	int r = sceKernelLoadExec(arg, &p);
	snprintf(err, errlen, "could not start %s (%08X)", eboot, r);
	return -2;
}
