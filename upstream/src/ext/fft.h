#pragma once
#include <stdbool.h>

//////////////////////////////////////////////////////////////////////////

#ifdef TIC80_FFT_PSP
#include <stdint.h>
// psp/fft_psp.c: the audio thread copies its output blocks (stereo s16 frames) here while FFT_PspActive
extern uint32_t FFT_PspRing[];
extern volatile uint32_t FFT_PspRingW;
extern volatile int FFT_PspActive;
extern uint32_t FFT_PspUs, FFT_PspVqtUs, FFT_PspVqtInitUs;
void FFT_PspTick(void);
#endif

bool FFT_Open(bool CapturePlaybackDevices, const char* CaptureDeviceSearchString);
void FFT_EnumerateDevices();
void FFT_GetFFT(float* _samples);
void FFT_Close();

// Copy the latest mono capture samples for spectral analysis.
void FFT_CopyAudio(float* samples, int count);

//////////////////////////////////////////////////////////////////////////
