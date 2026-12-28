// SPDX-License-Identifier: GPL-3.0-or-later
// Linux stand-in for <mmsystem.h>: the system timer needs no resolution request here.
#pragma once
#include <windows.h>
typedef UINT MMRESULT;
#define TIMERR_NOERROR 0
static inline MMRESULT timeBeginPeriod(UINT) { return TIMERR_NOERROR; }
static inline MMRESULT timeEndPeriod(UINT) { return TIMERR_NOERROR; }

/* waveOut: one buffer at a time on an SDL3 audio stream of the default output device (src/gfx/waveout_sdl_linux.cpp), which is
   what the F2 voice player needs. The buffer is copied when it is written; WHDR_DONE is set by the waveOutGetPosition call
   that finds it played. */
typedef struct HWAVEOUT__* HWAVEOUT;
typedef struct { WORD wFormatTag, nChannels; DWORD nSamplesPerSec, nAvgBytesPerSec; WORD nBlockAlign, wBitsPerSample, cbSize; } WAVEFORMATEX;
typedef struct { LPSTR lpData; DWORD dwBufferLength, dwFlags; } WAVEHDR;
typedef struct { UINT wType; union { DWORD sample; } u; } MMTIME;
#define WAVE_FORMAT_PCM 1
#define WAVE_MAPPER ((UINT)-1)
#define CALLBACK_NULL 0
#define MMSYSERR_NOERROR 0
#define MMSYSERR_ERROR 1
#define WHDR_DONE 1
#define TIME_SAMPLES 2
MMRESULT waveOutOpen(HWAVEOUT* out, UINT device, const WAVEFORMATEX* format, uintptr_t callback, uintptr_t instance, DWORD flags);
MMRESULT waveOutPrepareHeader(HWAVEOUT h, WAVEHDR* hdr, UINT size);
MMRESULT waveOutWrite(HWAVEOUT h, WAVEHDR* hdr, UINT size);
MMRESULT waveOutGetPosition(HWAVEOUT h, MMTIME* time, UINT size);
MMRESULT waveOutUnprepareHeader(HWAVEOUT h, WAVEHDR* hdr, UINT size);
MMRESULT waveOutReset(HWAVEOUT h);
MMRESULT waveOutClose(HWAVEOUT h);
