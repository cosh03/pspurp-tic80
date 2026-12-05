// TIC-80 fft()/ffts()/fftr()/fftrs() and the vqt*() audio feed on the PSP. Replaces upstream ext/fft.c, which
// captures a desktop audio device through miniaudio. Here the analysed sound is the PSP's own output: the audio
// thread copies each 512-frame block it hands to sceAudio into FFT_PspRing (one memcpy, and only once the cart has
// called an fft/vqt function), and the main thread runs the transforms lazily: on the first fft*/vqt* call of a
// tick, never on the audio thread and never in ticks where the cart does not ask.
//
// Upstream analyses the newest 2048 samples at 44100 Hz (bin i = i * 21.53 Hz, bins 0..1023). The PSP plays at
// 24000 Hz: we take the newest 1116 output frames (the same ~46 ms), resample them linearly to 2048 points at
// 44100 Hz and run upstream's 2048-point real FFT, so bins and magnitudes match the desktop build. Bins at or above
// 12 kHz (Nyquist at 24 kHz, bin >= 557) are 0: the PSP output has nothing there.
#include "api.h"
#include "fftdata.h"
#include "ext/fft.h"
#include "ext/vqt.h"
#include "ext/kiss_fftr.h"
#include <math.h>
#include <string.h>
#include <pspkerneltypes.h>
#include <psputils.h>
#include <pspthreadman.h>

#define N 2048                                         // upstream FFT_SIZE * 2 at 44100 Hz
#define STEP ((float)FFT_PSP_RATE / 44100.0f)          // input frames per resampled point
#define IN_N 1116                                      // > (N - 1) * STEP + 1
#define TOP_BIN ((int)(FFT_PSP_RATE / 2 / (44100.0f / N)))   // first bin at/above our Nyquist

uint32_t __attribute__((aligned(64))) FFT_PspRing[FFT_PSP_RING];
volatile uint32_t FFT_PspRingW;
volatile int FFT_PspActive;
uint32_t FFT_PspUs, FFT_PspVqtUs, FFT_PspVqtInitUs;   // main-thread time in fft / vqt (stats), one-off VQT kernel build

static kiss_fftr_cfg fftcfg;
static uint32_t tickNo = 1, fftTick, vqtTick;
static int vqtTried;

void FFT_PspTick(void) { tickNo++; }

static int open_fft(void) {
	if (!fftcfg) {
		fftcfg = kiss_fftr_alloc(N, 0, NULL, NULL);
		fftEnabled = fftcfg != NULL;
		FFT_PspActive = fftEnabled;
	}
	return fftEnabled;
}

// The newest `count` output frames as mono floats (-1..1), oldest first. The audio thread advances FFT_PspRingW by
// 512 frames per block (every ~21 ms) after the copy; we read at most RING-1024 frames behind it, so a block written
// while we copy never lands in the part we read.
void FFT_CopyAudio(float* samples, int count) {
	if (count <= 0 || count > FFT_PSP_RING - 1024) return;
	uint32_t w = FFT_PspRingW;
	__asm__ volatile("" ::: "memory");
	uint32_t s = w - (uint32_t)count;
	for (int i = 0; i < count; i++) {
		uint32_t f = FFT_PspRing[(s + i) & (FFT_PSP_RING - 1)];
		samples[i] = (float)((int)(s16)(f & 0xffff) + (int)(s16)(f >> 16)) * (1.0f / 65536.0f);
	}
}

void FFT_GetFFT(float* _samples) {
	float raw[IN_N], in[N];
	kiss_fft_cpx out[N / 2 + 1];
	FFT_CopyAudio(raw, IN_N);
	for (int i = 0; i < N; i++) {
		float p = i * STEP;
		int k = (int)p;
		in[i] = raw[k] + (raw[k + 1] - raw[k]) * (p - k);
	}
	kiss_fftr(fftcfg, in, out);

	float peakValue = fPeakMinValue;
	for (int i = 0; i < FFT_SIZE; i++) {
		float val = i < TOP_BIN ? 2.0f * sqrtf(out[i].r * out[i].r + out[i].i * out[i].i) : 0.0f;
		if (val > peakValue) peakValue = val;
		fftRawData[i] = val;
		_samples[i] = val * fAmplification;
	}
	// from here on as upstream ext/fft.c FFT_GetFFT
	if (peakValue > fPeakSmoothValue) fPeakSmoothValue = peakValue;
	if (peakValue < fPeakSmoothValue) fPeakSmoothValue = fPeakSmoothValue * fPeakSmoothing + peakValue * (1 - fPeakSmoothing);
	fAmplification = 1.0f / fPeakSmoothValue;
	const float sm = 0.6f;
	for (int i = 0; i < FFT_SIZE; i++) {
		fftRawSmoothingData[i] = fftRawSmoothingData[i] * sm + (1 - sm) * fftRawData[i];
		fftSmoothingData[i] = fftSmoothingData[i] * sm + (1 - sm) * _samples[i];
	}
}

static void fft_ensure(void) {
	if (!open_fft() || fftTick == tickNo) return;
	fftTick = tickNo;
	uint32_t t0 = sceKernelGetSystemTimeLow();
	FFT_GetFFT(fftData);
	FFT_PspUs += sceKernelGetSystemTimeLow() - t0;
}

void VQT_PspEnsure(void) {
	if (!open_fft()) return;
	if (!vqtTried) {   // kernel build once, on the cart's first vqt*() call
		vqtTried = 1;
		uint32_t t0 = sceKernelGetSystemTimeLow();
		VQT_Open();
		FFT_PspVqtInitUs = sceKernelGetSystemTimeLow() - t0;
	}
	if (!vqtEnabled || vqtTick == tickNo) return;
	vqtTick = tickNo;
	uint32_t t0 = sceKernelGetSystemTimeLow();
	VQT_ProcessAudio();
	FFT_PspVqtUs += sceKernelGetSystemTimeLow() - t0;
}

bool FFT_Open(bool a, const char* b) { (void)a; (void)b; return open_fft(); }
void FFT_EnumerateDevices(void) {}
void FFT_Close(void) {
	VQT_Close();
	FFT_PspActive = 0;
	if (fftcfg) kiss_fftr_free(fftcfg);
	fftcfg = NULL;
	fftEnabled = false;
}

// as upstream ext/fft.c fft()
static double fft(s32 startFreq, s32 endFreq, bool smoothing, bool raw) {
	fft_ensure();
	if (!fftEnabled) return 0.0;
	const float* data = raw ? (smoothing ? fftRawSmoothingData : fftRawData) : (smoothing ? fftSmoothingData : fftData);
	if (endFreq == -1) {
		if (startFreq < 0 || startFreq >= FFT_SIZE) return 0.0;
		return data[startFreq];
	}
	if ((startFreq < 0 && endFreq < 0) || (startFreq >= FFT_SIZE && endFreq >= FFT_SIZE)) return 0.0;
	if (startFreq < 0) startFreq = 0;
	if (startFreq >= FFT_SIZE) startFreq = 0;
	if (endFreq >= FFT_SIZE) endFreq = FFT_SIZE - 1;
	if (startFreq > endFreq) endFreq = startFreq;
	float sum = 0.0f;
	for (int i = startFreq; i <= endFreq; i++) sum += data[i];
	return sum;
}

double tic_api_fft(tic_mem* m, s32 s, s32 e) { (void)m; return fft(s, e, false, false); }
double tic_api_ffts(tic_mem* m, s32 s, s32 e) { (void)m; return fft(s, e, true, false); }
double tic_api_fftr(tic_mem* m, s32 s, s32 e) { (void)m; return fft(s, e, false, true); }
double tic_api_fftrs(tic_mem* m, s32 s, s32 e) { (void)m; return fft(s, e, true, true); }
