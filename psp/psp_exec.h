#pragma once
// Starts another EBOOT (e.g. the PSPURP launcher) the way RetroArch does: kernel_functions.prx ->
// sceKernelLoadExecVSHMs2 with key "game". Looks for the prx next to this EBOOT, then in the
// folder of the EBOOT being started, then ms0:/PSP/GAME/RetroArch. Falls back to user-mode sceKernelLoadExec. Only returns on failure.
#ifdef __cplusplus
extern "C" {
#endif
int psp_exec_eboot(const char* eboot, const char* own_dir, char* err, int errlen);
// same, with argv[1] = arg1 (NULL = none)
int psp_exec_eboot2(const char* eboot, const char* arg1, const char* own_dir, char* err, int errlen);
#ifdef __cplusplus
}
#endif
