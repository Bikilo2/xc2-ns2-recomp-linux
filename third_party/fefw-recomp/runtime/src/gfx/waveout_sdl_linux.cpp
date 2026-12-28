// SPDX-License-Identifier: GPL-3.0-or-later
// The part of waveOut that <mmsystem.h>'s stand-in declares, on an SDL3 audio stream. 16-bit PCM only; the callback arguments are
// ignored and the device id too (always the default output, as WAVE_MAPPER).
#ifndef NXRT_LINUX
#error "waveout_sdl_linux.cpp is part of the Linux build only"
#endif
#include <SDL3/SDL.h>
#include <windows.h>
#include <mmsystem.h>

struct HWAVEOUT__ {
    SDL_AudioStream* stream = nullptr;
    WAVEHDR* hdr = nullptr;
    DWORD frame_bytes = 4;
    DWORD written_frames = 0;
};

MMRESULT waveOutOpen(HWAVEOUT* out, UINT, const WAVEFORMATEX* format, uintptr_t, uintptr_t, DWORD) {
    if (!out || !format || format->wFormatTag != WAVE_FORMAT_PCM || format->wBitsPerSample != 16 || !format->nChannels) return MMSYSERR_ERROR;
    *out = nullptr;
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return MMSYSERR_ERROR;
    const SDL_AudioSpec spec{SDL_AUDIO_S16, format->nChannels, static_cast<int>(format->nSamplesPerSec)};
    SDL_AudioStream* stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (!stream) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return MMSYSERR_ERROR;
    }
    auto* h = new HWAVEOUT__;
    h->stream = stream;
    h->frame_bytes = format->nChannels * 2u;
    *out = h;
    return MMSYSERR_NOERROR;
}

MMRESULT waveOutPrepareHeader(HWAVEOUT h, WAVEHDR* hdr, UINT) { return h && hdr ? MMSYSERR_NOERROR : MMSYSERR_ERROR; }
MMRESULT waveOutUnprepareHeader(HWAVEOUT, WAVEHDR*, UINT) { return MMSYSERR_NOERROR; }

MMRESULT waveOutWrite(HWAVEOUT h, WAVEHDR* hdr, UINT) {
    if (!h || !hdr || !hdr->lpData) return MMSYSERR_ERROR;
    hdr->dwFlags &= ~static_cast<DWORD>(WHDR_DONE);
    if (!SDL_PutAudioStreamData(h->stream, hdr->lpData, static_cast<int>(hdr->dwBufferLength))) return MMSYSERR_ERROR;
    SDL_FlushAudioStream(h->stream);
    h->hdr = hdr;
    h->written_frames = hdr->dwBufferLength / h->frame_bytes;
    return SDL_ResumeAudioStreamDevice(h->stream) ? MMSYSERR_NOERROR : MMSYSERR_ERROR;
}

MMRESULT waveOutGetPosition(HWAVEOUT h, MMTIME* time, UINT) {
    if (!h || !time) return MMSYSERR_ERROR;
    const int queued = SDL_GetAudioStreamQueued(h->stream);
    if (queued < 0) return MMSYSERR_ERROR;
    const DWORD left = static_cast<DWORD>(queued) / h->frame_bytes;
    time->wType = TIME_SAMPLES;
    time->u.sample = left < h->written_frames ? h->written_frames - left : 0;
    if (queued == 0 && h->hdr) h->hdr->dwFlags |= WHDR_DONE;
    return MMSYSERR_NOERROR;
}

MMRESULT waveOutReset(HWAVEOUT h) {
    if (!h) return MMSYSERR_ERROR;
    SDL_ClearAudioStream(h->stream);
    if (h->hdr) h->hdr->dwFlags |= WHDR_DONE;
    return MMSYSERR_NOERROR;
}

MMRESULT waveOutClose(HWAVEOUT h) {
    if (!h) return MMSYSERR_ERROR;
    SDL_DestroyAudioStream(h->stream);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    delete h;
    return MMSYSERR_NOERROR;
}
