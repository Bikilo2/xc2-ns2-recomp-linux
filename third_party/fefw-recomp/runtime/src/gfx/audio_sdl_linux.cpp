// SPDX-License-Identifier: GPL-3.0-or-later
// Linux audio output: an AudioSink on an SDL3 audio stream (PipeWire, PulseAudio or ALSA underneath), and the output device list for
// [audio] device. Plays the role of services/audio_xaudio2.cpp + audio_devices.cpp on Windows; the sink keeps the name the config
// uses ("xaudio2") for [audio] sink = auto/xaudio2.
//
// write() pushes into the stream and, like the XAudio2 sink, waits a few milliseconds for room when the queue is full instead of dropping the
// batch (the movie player's A/V sync depends on a continuous timeline). queued_frames() is the frames the device thread has not pulled yet;
// the device buffer is kept small (SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES) so that is a fair measure of the output latency.
#ifndef NXRT_LINUX
#error "audio_sdl_linux.cpp is part of the Linux build only"
#endif
#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "nxrt/audio_sink.h"
#include "nxrt/config.h"
#include "nxrt/log.h"

namespace nxrt::audio {
namespace {

constexpr uint32_t kMaxQueuedFrames = 60 * 1024;   // the XAudio2 sink's limit: beyond this write() waits, then drops

std::string lower_ascii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::wstring widen(const std::string& s) { return std::wstring(s.begin(), s.end()); }   // ids are ASCII digits

class SdlSink final : public AudioSink {
public:
    ~SdlSink() override { close(); }
    bool open(uint32_t sample_rate, uint32_t channels) override;
    void close() override;
    uint32_t write(const int16_t* pcm, uint32_t frames) override;
    uint32_t queued_frames() override;
    bool has_device_clock() const override { return true; }
    const char* name() const override { return "xaudio2"; }   // the config name; the output is SDL3
    SinkStats stats() override;

private:
    static void SDLCALL on_need_data(void* user, SDL_AudioStream* s, int additional, int total);

    SDL_AudioStream* stream_ = nullptr;
    bool audio_inited_ = false;
    uint32_t channels_ = 0;
    uint32_t rate_ = 48000;
    float applied_volume_ = 1.0f;
    std::mutex mu_;

    std::atomic<uint64_t> frames_written_{0}, frames_accepted_{0}, frames_dropped_{0}, underruns_{0};
    std::atomic<uint64_t> submitted_frames_{0};
    std::atomic<uint32_t> queue_peak_frames_{0};
    std::atomic<uint32_t> queue_low_frames_{0xffffffffu};
    std::atomic<bool> started_{false}, starved_{false};
};

void SDLCALL SdlSink::on_need_data(void* user, SDL_AudioStream* s, int additional, int) {
    auto* self = static_cast<SdlSink*>(user);
    if (additional <= 0 || !self->started_.load()) return;
    if (SDL_GetAudioStreamQueued(s) == 0) {   // the device asked for more and nothing is queued
        if (!self->starved_.exchange(true)) self->underruns_.fetch_add(1, std::memory_order_relaxed);
    } else {
        self->starved_.store(false);
    }
}

bool SdlSink::open(uint32_t sample_rate, uint32_t channels) {
    close();
    if (channels != 2 && channels != 6) {
        NXLOG_W("audio", "sdl: %u channels not supported (2 or 6)", channels);
        return false;
    }
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        NXLOG_W("audio", "sdl: audio subsystem failed: %s", SDL_GetError());
        return false;
    }
    audio_inited_ = true;
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "512");

    const std::vector<OutputDevice> devices = list_output_devices();
    for (const OutputDevice& d : devices)
        NXLOG_I("audio", "sdl: output device%s: %s [%s]", d.is_default ? " (default)" : "", d.name.c_str(), std::string(d.id.begin(), d.id.end()).c_str());
    SDL_AudioDeviceID dev = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    const std::string want = config_get_str("audio", "device", "default");
    if (!want.empty() && lower_ascii(want) != "default") {
        bool found = false;
        for (const OutputDevice& d : devices) {
            if (std::string(d.id.begin(), d.id.end()) == want || lower_ascii(d.name).find(lower_ascii(want)) != std::string::npos) {
                dev = static_cast<SDL_AudioDeviceID>(std::stoul(std::string(d.id.begin(), d.id.end())));
                found = true;
                break;
            }
        }
        if (!found) NXLOG_W("audio", "sdl: [audio] device = %s matches no output device; using the default device", want.c_str());
    }

    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_S16;
    spec.channels = static_cast<int>(channels);
    spec.freq = static_cast<int>(sample_rate);
    started_.store(false);
    starved_.store(false);
    submitted_frames_.store(0);
    stream_ = SDL_OpenAudioDeviceStream(dev, &spec, on_need_data, this);
    if (!stream_ && dev != SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK) {
        NXLOG_W("audio", "sdl: the chosen output device failed (%s); using the default device", SDL_GetError());
        stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, on_need_data, this);
    }
    if (!stream_) {
        NXLOG_W("audio", "sdl: no audio output device (%s)", SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        audio_inited_ = false;
        return false;
    }
    applied_volume_ = effective_volume();
    SDL_SetAudioStreamGain(stream_, applied_volume_);
    SDL_ResumeAudioStreamDevice(stream_);
    channels_ = channels;
    rate_ = sample_rate;
    NXLOG_I("audio", "sdl: opened %u Hz, %u channels, volume %.2f", sample_rate, channels, applied_volume_);
    return true;
}

void SdlSink::close() {
    std::lock_guard<std::mutex> lk(mu_);
    if (stream_) {
        NXLOG_I("audio", "%s", format_stats(name(), stats()).c_str());
        started_.store(false);
        SDL_DestroyAudioStream(stream_);   // also closes the device
        stream_ = nullptr;
    }
    if (audio_inited_) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        audio_inited_ = false;
    }
    channels_ = 0;
}

uint32_t SdlSink::queued_frames() {
    std::lock_guard<std::mutex> lk(mu_);
    if (!stream_ || !channels_) return 0;
    const int bytes = SDL_GetAudioStreamQueued(stream_);
    return bytes > 0 ? static_cast<uint32_t>(bytes) / (channels_ * 2u) : 0u;
}

uint32_t SdlSink::write(const int16_t* pcm, uint32_t frames) {
    uint32_t accepted = 0;
    if (pcm && frames) {
        std::unique_lock<std::mutex> lk(mu_);
        if (stream_) {
            const float volume = effective_volume();
            if (volume != applied_volume_) {
                SDL_SetAudioStreamGain(stream_, volume);
                applied_volume_ = volume;
            }
            const uint32_t frame_bytes = channels_ * 2u;
            while (accepted < frames) {
                auto queued_now = [&] { const int b = SDL_GetAudioStreamQueued(stream_); return b > 0 ? static_cast<uint32_t>(b) / frame_bytes : 0u; };
                uint32_t q = queued_now();
                if (q >= kMaxQueuedFrames) {
                    // The movie's audio arrives in batches; waiting a few milliseconds for room keeps the timeline continuous (see the XAudio2 sink).
                    bool room = false;
                    for (int ms = 0; ms < 100; ++ms) {   // SDL drains in device-buffer steps: a little longer than the XAudio2 sink
                        lk.unlock();
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                        lk.lock();
                        if (!stream_) return accepted;
                        q = queued_now();
                        if (q < kMaxQueuedFrames) { room = true; break; }
                    }
                    if (!room) break;
                }
                const uint32_t n = std::min(frames - accepted, kMaxQueuedFrames - q);
                if (!SDL_PutAudioStreamData(stream_, pcm + static_cast<size_t>(accepted) * channels_, static_cast<int>(n * frame_bytes))) break;
                started_.store(true);
                starved_.store(false);
                submitted_frames_.fetch_add(n, std::memory_order_relaxed);
                accepted += n;
                const uint32_t after = queued_now();
                uint32_t peak = queue_peak_frames_.load(std::memory_order_relaxed);
                while (after > peak && !queue_peak_frames_.compare_exchange_weak(peak, after, std::memory_order_relaxed)) {}
                if (submitted_frames_.load(std::memory_order_relaxed) > rate_ / 2 + after) {   // after the start-up fill
                    uint32_t low = queue_low_frames_.load(std::memory_order_relaxed);
                    while (q < low && q > 0 && !queue_low_frames_.compare_exchange_weak(low, q, std::memory_order_relaxed)) {}
                }
            }
        }
    }
    frames_written_.fetch_add(frames, std::memory_order_relaxed);
    frames_accepted_.fetch_add(accepted, std::memory_order_relaxed);
    frames_dropped_.fetch_add(frames - accepted, std::memory_order_relaxed);
    return accepted;
}

SinkStats SdlSink::stats() {
    SinkStats s;
    s.frames_written = frames_written_.load(std::memory_order_relaxed);
    s.frames_accepted = frames_accepted_.load(std::memory_order_relaxed);
    s.frames_dropped = frames_dropped_.load(std::memory_order_relaxed);
    s.underruns = underruns_.load(std::memory_order_relaxed);
    s.queued_peak_frames = queue_peak_frames_.load(std::memory_order_relaxed);
    const uint32_t low = queue_low_frames_.load(std::memory_order_relaxed);
    s.queued_low_frames = low == 0xffffffffu ? 0 : low;
    s.sample_rate = rate_;
    return s;
}

}  // namespace

std::shared_ptr<AudioSink> make_xaudio2_sink() { return std::make_shared<SdlSink>(); }

std::vector<OutputDevice> list_output_devices() {
    std::vector<OutputDevice> out;
    const bool had_audio = SDL_WasInit(SDL_INIT_AUDIO) != 0;
    if (!had_audio && !SDL_InitSubSystem(SDL_INIT_AUDIO)) return out;
    int n = 0;
    if (SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&n)) {
        for (int i = 0; i < n; ++i) {
            OutputDevice d;
            d.id = widen(std::to_string(ids[i]));
            if (const char* nm = SDL_GetAudioDeviceName(ids[i])) d.name = nm;
            out.push_back(std::move(d));
        }
        SDL_free(ids);
    }
    if (!out.empty()) out.front().is_default = true;   // SDL lists the system default first
    if (!had_audio) SDL_QuitSubSystem(SDL_INIT_AUDIO);
    return out;
}

}  // namespace nxrt::audio
