// SPDX-License-Identifier: GPL-3.0-or-later
// Linux stand-in for <mmsystem.h>: the system timer needs no resolution request here.
#pragma once
#include <windows.h>
typedef UINT MMRESULT;
#define TIMERR_NOERROR 0
static inline MMRESULT timeBeginPeriod(UINT) { return TIMERR_NOERROR; }
static inline MMRESULT timeEndPeriod(UINT) { return TIMERR_NOERROR; }

/* waveOut: there is no device behind it. waveOutOpen fails, so a caller takes its silent path. */
typedef struct HWAVEOUT__* HWAVEOUT;
typedef struct { WORD wFormatTag, nChannels; DWORD nSamplesPerSec, nAvgBytesPerSec; WORD nBlockAlign, wBitsPerSample, cbSize; } WAVEFORMATEX;
typedef struct { LPSTR lpData; DWORD dwBufferLength, dwFlags; } WAVEHDR;
typedef struct { UINT wType; union { DWORD sample; } u; } MMTIME;
#define WAVE_FORMAT_PCM 1
#define WAVE_MAPPER ((UINT)-1)
#define CALLBACK_NULL 0
#define MMSYSERR_NOERROR 0
#define MMSYSERR_NODRIVER 6
#define WHDR_DONE 1
#define TIME_SAMPLES 2
static inline MMRESULT waveOutOpen(HWAVEOUT*, UINT, const WAVEFORMATEX*, uintptr_t, uintptr_t, DWORD) { return MMSYSERR_NODRIVER; }
static inline MMRESULT waveOutPrepareHeader(HWAVEOUT, WAVEHDR*, UINT) { return MMSYSERR_NODRIVER; }
static inline MMRESULT waveOutWrite(HWAVEOUT, WAVEHDR*, UINT) { return MMSYSERR_NODRIVER; }
static inline MMRESULT waveOutGetPosition(HWAVEOUT, MMTIME*, UINT) { return MMSYSERR_NODRIVER; }
static inline MMRESULT waveOutUnprepareHeader(HWAVEOUT, WAVEHDR*, UINT) { return MMSYSERR_NOERROR; }
static inline MMRESULT waveOutReset(HWAVEOUT) { return MMSYSERR_NOERROR; }
static inline MMRESULT waveOutClose(HWAVEOUT) { return MMSYSERR_NOERROR; }
