// SPDX-License-Identifier: GPL-3.0-or-later
#include "xc2_voice_player.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "nxrt/audio_sink.h"
#include "nxrt/config.h"
#include "nxrt/log.h"
#include "xc2_voice_overlay.h"

#if defined(XC2_HAVE_FFMPEG) && XC2_HAVE_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
#include <libavutil/mem.h>
#include <libavutil/samplefmt.h>
}
#endif

namespace xc2::voice::player {
namespace {

constexpr const char* kTag = "voice_play";
constexpr uint32_t kOutRate = 48000u;
constexpr uint32_t kRmsHopSamples = 960u; // 20 ms @ 48 kHz

struct PckPack {
    std::filesystem::path path;
    bool loaded = false;
    std::unordered_map<uint32_t, AkpkEntry> events; // fnv1_32(event_name) -> {offset, size}
};

struct DecodedClip {
    std::vector<int16_t> pcm_stereo; // interleaved 48 kHz stereo int16
    std::vector<float>   rms_20ms;   // normalized 0..1 envelope per 20 ms
    float                duration_sec = 0.f;
};

struct PlayerState {
    std::mutex mu;
    bool indexed = false;
    PckPack jp_pack;
    PckPack en_pack;
    AudioLang lang = AudioLang::Jp;
    float vol = 0.85f;

    // Active playback state
    bool playing = false;
    bool using_waveout = false;
    HWAVEOUT hwo = nullptr;
    WAVEHDR hdr{};
    bool hdr_prepared = false;

    std::vector<int16_t> play_pcm;
    std::vector<float>   rms_20ms;
    std::chrono::steady_clock::time_point start_tp{};

    PlayRequest cur_req{};
    float elapsed_sec  = 0.f;
    float duration_sec = 0.f;
    float lip_env      = 0.f;
};

PlayerState& st() {
    static PlayerState s;
    return s;
}

std::filesystem::path find_romfs_dir() {
    std::vector<std::string> cands;
    const std::string cfg_romfs = nxrt::config_get_str("fs", "romfs", "");
    if (!cfg_romfs.empty()) cands.push_back(cfg_romfs);
    if (const char* env_romfs = std::getenv("NXRT_FS_ROMFS"); env_romfs && *env_romfs) {
        cands.emplace_back(env_romfs);
    }
    cands.emplace_back("game/romfs");
    cands.emplace_back("game/romfs-301");
    for (const auto& c : cands) {
        std::error_code ec;
        const std::filesystem::path p(c);
        if (std::filesystem::exists(p / "sound" / "jp.pck", ec) ||
            std::filesystem::exists(p / "sound" / "en.pck", ec)) {
            return p;
        }
    }
    return cands.empty() ? std::filesystem::path() : std::filesystem::path(cands[0]);
}

bool index_pck_file(const std::filesystem::path& path, PckPack& out) {
    out.path = path;
    out.loaded = false;
    out.events.clear();

    std::ifstream f(path, std::ios::binary);
    if (!f.is_open()) return false;

    uint8_t lead[24]{};
    if (!f.read(reinterpret_cast<char*>(lead), sizeof(lead))) return false;
    if (std::memcmp(lead, "AKPK", 4) != 0) return false;

    const uint32_t hdr_len = rd_u32le(lead + 4);
    if (hdr_len < 16u || hdr_len > 16u * 1024u * 1024u) return false;

    std::vector<uint8_t> hdr(static_cast<size_t>(hdr_len) + 8u);
    f.seekg(0, std::ios::beg);
    if (!f.read(reinterpret_cast<char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()))) {
        return false;
    }

    AkpkIndex idx;
    if (!parse_akpk_header(hdr.data(), hdr.size(), idx)) return false;

    static const char* const kBanks[] = {"Voice_voice", "Voice_voice_ira"};
    size_t total = 0;
    for (const char* bname : kBanks) {
        const uint32_t bid = fnv1_32(bname);
        auto it = idx.banks.find(bid);
        if (it == idx.banks.end() || it->second.size == 0 || it->second.size > 32u * 1024u * 1024u) {
            continue;
        }
        std::vector<uint8_t> bnk(it->second.size);
        f.seekg(static_cast<std::streamoff>(it->second.offset), std::ios::beg);
        if (!f.read(reinterpret_cast<char*>(bnk.data()), static_cast<std::streamsize>(bnk.size()))) {
            continue;
        }
        total += parse_bnk_events(bnk.data(), bnk.size(), idx.wems, out.events);
    }

    out.loaded = !out.events.empty();
    if (out.loaded) {
        NXLOG_I(kTag, "indexed %s (%zu voice events)", path.string().c_str(), out.events.size());
    }
    return out.loaded;
}

void compute_rms_envelope(const std::vector<int16_t>& pcm_stereo, std::vector<float>& out_rms) {
    out_rms.clear();
    const size_t total_frames = pcm_stereo.size() / 2u;
    if (total_frames == 0) return;

    const size_t bins = (total_frames + kRmsHopSamples - 1u) / kRmsHopSamples;
    out_rms.resize(bins, 0.f);
    std::vector<float> active_vals;
    active_vals.reserve(bins);

    for (size_t b = 0; b < bins; ++b) {
        const size_t f0 = b * kRmsHopSamples;
        const size_t f1 = std::min(total_frames, f0 + kRmsHopSamples);
        double sum_sq = 0.0;
        for (size_t i = f0; i < f1; ++i) {
            const double l = static_cast<double>(pcm_stereo[i * 2u]) / 32768.0;
            const double r = static_cast<double>(pcm_stereo[i * 2u + 1u]) / 32768.0;
            const double m = 0.5 * (l + r);
            sum_sq += m * m;
        }
        const float rms = static_cast<float>(std::sqrt(sum_sq / static_cast<double>(std::max<size_t>(1, f1 - f0))));
        out_rms[b] = rms;
        if (rms > 0.008f) active_vals.push_back(rms);
    }

    float ref = 0.14f;
    if (!active_vals.empty()) {
        std::sort(active_vals.begin(), active_vals.end());
        const size_t p90 = (active_vals.size() * 9u) / 10u;
        ref = std::clamp(active_vals[std::min(p90, active_vals.size() - 1u)], 0.06f, 0.45f);
    }

    for (float& v : out_rms) {
        float n = v / (ref * 1.15f);
        if (n < 0.045f) {
            v = 0.f;
        } else {
            n = std::clamp((n - 0.045f) / 0.955f, 0.f, 1.f);
            v = std::pow(n, 0.72f);
        }
    }
}

void build_synthetic_rms(float dur_sec, std::vector<float>& out_rms) {
    out_rms.clear();
    const size_t bins = std::max<size_t>(1u, static_cast<size_t>(std::ceil(std::max(dur_sec, 0.2f) * 50.f)));
    out_rms.resize(bins, 0.f);
    for (size_t i = 0; i < bins; ++i) {
        const float t = static_cast<float>(i) * 0.02f;
        const float env = 0.5f + 0.5f * std::sin(t * 21.f);
        const float gate = (std::sin(t * 4.5f) > -0.35f) ? 1.f : 0.08f;
        out_rms[i] = std::clamp(env * gate * 0.75f, 0.f, 1.f);
    }
}

bool decode_wem_opus_to_pcm(const uint8_t* wem, size_t len, DecodedClip& out) {
    out = {};
    WemOpusInfo info;
    if (!parse_wem_opus(wem, len, info)) return false;
    out.duration_sec = info.duration_sec;

#if defined(XC2_HAVE_FFMPEG) && XC2_HAVE_FFMPEG
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_OPUS);
    if (!codec) {
        NXLOG_W(kTag, "libavcodec has no Opus decoder");
        return false;
    }
    AVCodecContext* ctx = avcodec_alloc_context3(codec);
    if (!ctx) return false;

    // Build standard 19-byte RFC 7845 OpusHead extradata so libavcodec initializes channels & pre_skip cleanly.
    uint8_t head[19]{};
    std::memcpy(head, "OpusHead", 8);
    head[8]  = 1u;
    head[9]  = static_cast<uint8_t>(info.channels);
    head[10] = static_cast<uint8_t>(info.pre_skip & 0xFFu);
    head[11] = static_cast<uint8_t>((info.pre_skip >> 8) & 0xFFu);
    head[12] = static_cast<uint8_t>(info.sample_rate & 0xFFu);
    head[13] = static_cast<uint8_t>((info.sample_rate >> 8) & 0xFFu);
    head[14] = static_cast<uint8_t>((info.sample_rate >> 16) & 0xFFu);
    head[15] = static_cast<uint8_t>((info.sample_rate >> 24) & 0xFFu);
    head[16] = 0u;
    head[17] = 0u;
    head[18] = 0u;

    ctx->extradata = static_cast<uint8_t*>(av_mallocz(sizeof(head) + AV_INPUT_BUFFER_PADDING_SIZE));
    if (!ctx->extradata) {
        avcodec_free_context(&ctx);
        return false;
    }
    std::memcpy(ctx->extradata, head, sizeof(head));
    ctx->extradata_size = static_cast<int>(sizeof(head));
    ctx->sample_rate = static_cast<int>(kOutRate);
    av_channel_layout_default(&ctx->ch_layout, static_cast<int>(info.channels));

    if (avcodec_open2(ctx, codec, nullptr) < 0) {
        avcodec_free_context(&ctx);
        return false;
    }

    AVPacket* pkt = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    if (!pkt || !frame) {
        av_packet_free(&pkt);
        av_frame_free(&frame);
        avcodec_free_context(&ctx);
        return false;
    }

    const size_t est_frames = info.total_samples > 0
                                  ? static_cast<size_t>(info.total_samples) + info.pre_skip + 2048u
                                  : info.packet_sizes.size() * info.frame_samples + 2048u;
    out.pcm_stereo.reserve(est_frames * 2u);

    auto f2i16 = [](float x) -> int16_t {
        const float c = std::clamp(x, -1.0f, 1.0f);
        return static_cast<int16_t>(std::lrintf(c * 32767.0f));
    };

    auto drain_frames = [&]() {
        while (avcodec_receive_frame(ctx, frame) == 0) {
            const int n = frame->nb_samples;
            const int ch = frame->ch_layout.nb_channels;
            if (n <= 0 || ch <= 0) continue;
            const size_t base = out.pcm_stereo.size();
            out.pcm_stereo.resize(base + static_cast<size_t>(n) * 2u);
            int16_t* dst = out.pcm_stereo.data() + base;

            if (frame->format == AV_SAMPLE_FMT_FLTP) {
                const float* c0 = reinterpret_cast<const float*>(frame->extended_data[0]);
                const float* c1 = (ch > 1 && frame->extended_data[1])
                                      ? reinterpret_cast<const float*>(frame->extended_data[1])
                                      : c0;
                for (int i = 0; i < n; ++i) {
                    dst[i * 2]     = f2i16(c0[i]);
                    dst[i * 2 + 1] = f2i16(c1[i]);
                }
            } else if (frame->format == AV_SAMPLE_FMT_FLT) {
                const float* src = reinterpret_cast<const float*>(frame->data[0]);
                for (int i = 0; i < n; ++i) {
                    const int16_t l = f2i16(src[i * ch]);
                    const int16_t r = (ch > 1) ? f2i16(src[i * ch + 1]) : l;
                    dst[i * 2]     = l;
                    dst[i * 2 + 1] = r;
                }
            } else if (frame->format == AV_SAMPLE_FMT_S16) {
                const int16_t* src = reinterpret_cast<const int16_t*>(frame->data[0]);
                for (int i = 0; i < n; ++i) {
                    const int16_t l = src[i * ch];
                    const int16_t r = (ch > 1) ? src[i * ch + 1] : l;
                    dst[i * 2]     = l;
                    dst[i * 2 + 1] = r;
                }
            } else if (frame->format == AV_SAMPLE_FMT_S16P) {
                const int16_t* c0 = reinterpret_cast<const int16_t*>(frame->extended_data[0]);
                const int16_t* c1 = (ch > 1 && frame->extended_data[1])
                                        ? reinterpret_cast<const int16_t*>(frame->extended_data[1])
                                        : c0;
                for (int i = 0; i < n; ++i) {
                    dst[i * 2]     = c0[i];
                    dst[i * 2 + 1] = c1[i];
                }
            }
        }
    };

    size_t cursor = info.data_offset;
    const size_t data_end = std::min(len, info.data_offset + info.data_size);
    int64_t pts_cursor = 0;
    for (uint16_t psz : info.packet_sizes) {
        if (psz == 0 || cursor + psz > data_end) break;
        if (av_new_packet(pkt, static_cast<int>(psz)) < 0) break;
        std::memcpy(pkt->data, wem + cursor, psz);
        pkt->pts = pts_cursor;
        pkt->dts = pts_cursor;
        pkt->duration = info.frame_samples;
        pts_cursor += info.frame_samples;
        cursor += psz;
        if (avcodec_send_packet(ctx, pkt) == 0) {
            drain_frames();
        }
        av_packet_unref(pkt);
    }
    if (avcodec_send_packet(ctx, nullptr) == 0) {
        drain_frames();
    }

    av_packet_free(&pkt);
    av_frame_free(&frame);
    avcodec_free_context(&ctx);

    // Note: libavcodec already skips ctx->delay/pre_skip from OpusHead when decoding,
    // so only trim excess trailing padding to info.total_samples if provided.
    if (info.total_samples > 0 && out.pcm_stereo.size() > static_cast<size_t>(info.total_samples) * 2u) {
        out.pcm_stereo.resize(static_cast<size_t>(info.total_samples) * 2u);
    }
    if (out.pcm_stereo.empty()) return false;

    out.duration_sec = static_cast<float>(out.pcm_stereo.size() / 2u) / static_cast<float>(kOutRate);
    compute_rms_envelope(out.pcm_stereo, out.rms_20ms);
    return true;
#else
    (void)wem;
    (void)len;
    build_synthetic_rms(out.duration_sec, out.rms_20ms);
    return false;
#endif
}

void stop_locked(PlayerState& s) {
    if (s.hwo) {
        waveOutReset(s.hwo);
        if (s.hdr_prepared) {
            waveOutUnprepareHeader(s.hwo, &s.hdr, sizeof(s.hdr));
            s.hdr_prepared = false;
        }
        waveOutClose(s.hwo);
        s.hwo = nullptr;
    }
    s.play_pcm.clear();
    s.rms_20ms.clear();
    s.playing = false;
    s.using_waveout = false;
    s.elapsed_sec = 0.f;
    s.lip_env = 0.f;
}

float sample_rms_at(const std::vector<float>& rms, float sec) {
    if (rms.empty() || sec < 0.f) return 0.f;
    const float fidx = sec * 50.f; // 20 ms bins
    const size_t i0 = static_cast<size_t>(fidx);
    if (i0 >= rms.size()) return 0.f;
    const size_t i1 = std::min(i0 + 1u, rms.size() - 1u);
    const float frac = fidx - static_cast<float>(i0);
    return rms[i0] * (1.f - frac) + rms[i1] * frac;
}

void ensure_indexed_locked(PlayerState& s) {
    if (s.indexed) return;
    s.indexed = true;
    const auto romfs = find_romfs_dir();
    if (romfs.empty()) {
        NXLOG_W(kTag, "romfs directory not found; F2 voice player audio unavailable");
        return;
    }
    index_pck_file(romfs / "sound" / "jp.pck", s.jp_pack);
    index_pck_file(romfs / "sound" / "en.pck", s.en_pack);

    // Default audio language: follow JP if available unless voice_lang explicitly requests EN and only EN is desired.
    if (s.jp_pack.loaded && s.en_pack.loaded) {
        s.lang = (xc2::voice::ui_language() == VoiceUILang::En) ? AudioLang::En : AudioLang::Jp;
    } else if (s.jp_pack.loaded) {
        s.lang = AudioLang::Jp;
    } else if (s.en_pack.loaded) {
        s.lang = AudioLang::En;
    }
}

}  // namespace

void ensure_indexed() {
    auto& s = st();
    std::lock_guard lk(s.mu);
    ensure_indexed_locked(s);
}

bool has_any_pack() {
    auto& s = st();
    std::lock_guard lk(s.mu);
    ensure_indexed_locked(s);
    return s.jp_pack.loaded || s.en_pack.loaded;
}

bool has_event(const std::string& event_name) {
    auto& s = st();
    std::lock_guard lk(s.mu);
    ensure_indexed_locked(s);
    if (!s.jp_pack.loaded && !s.en_pack.loaded) return true; // allow subtitle-only preview if no pck
    const uint32_t h = fnv1_32(event_name);
    if (s.lang == AudioLang::En && s.en_pack.loaded && s.en_pack.events.count(h)) return true;
    if (s.jp_pack.loaded && s.jp_pack.events.count(h)) return true;
    if (s.en_pack.loaded && s.en_pack.events.count(h)) return true;
    return false;
}

bool play(const PlayRequest& req) {
    if (req.event_name.empty()) return false;

    std::filesystem::path pck_path;
    AkpkEntry span{};
    bool found_span = false;
    float gain = 0.85f;
    {
        auto& s = st();
        std::lock_guard lk(s.mu);
        ensure_indexed_locked(s);
        stop_locked(s);

        const uint32_t h = fnv1_32(req.event_name);
        const PckPack* primary   = (s.lang == AudioLang::En) ? &s.en_pack : &s.jp_pack;
        const PckPack* secondary = (s.lang == AudioLang::En) ? &s.jp_pack : &s.en_pack;
        if (primary->loaded) {
            if (auto it = primary->events.find(h); it != primary->events.end()) {
                pck_path = primary->path;
                span = it->second;
                found_span = true;
            }
        }
        if (!found_span && secondary->loaded) {
            if (auto it = secondary->events.find(h); it != secondary->events.end()) {
                pck_path = secondary->path;
                span = it->second;
                found_span = true;
            }
        }
        gain = std::clamp(s.vol * nxrt::audio::master_volume(), 0.f, 1.f);
    }

    // Read & decode WEM outside the lock so UI/render never stalls.
    DecodedClip clip;
    bool decoded_audio = false;
    if (found_span && span.size > 0 && span.size <= 8u * 1024u * 1024u) {
        std::ifstream f(pck_path, std::ios::binary);
        if (f.is_open()) {
            std::vector<uint8_t> raw(span.size);
            f.seekg(static_cast<std::streamoff>(span.offset), std::ios::beg);
            if (f.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(raw.size()))) {
                decoded_audio = decode_wem_opus_to_pcm(raw.data(), raw.size(), clip);
            }
        }
    }

    if (!decoded_audio) {
        clip.duration_sec = (req.duration_hint > 0.25f) ? req.duration_hint : 2.2f;
        build_synthetic_rms(clip.duration_sec, clip.rms_20ms);
    }

    auto& s = st();
    std::lock_guard lk(s.mu);
    stop_locked(s);

    s.cur_req = req;
    s.duration_sec = std::max(0.2f, clip.duration_sec);
    s.elapsed_sec = 0.f;
    s.rms_20ms = std::move(clip.rms_20ms);
    s.start_tp = std::chrono::steady_clock::now();
    s.playing = true;
    s.lip_env = sample_rms_at(s.rms_20ms, 0.f);

    if (decoded_audio && !clip.pcm_stereo.empty()) {
        s.play_pcm = std::move(clip.pcm_stereo);
        const size_t nframes = s.play_pcm.size() / 2u;
        const size_t ramp = std::min<size_t>(144u, nframes / 8u); // 3 ms click-free fade in/out
        for (size_t i = 0; i < nframes; ++i) {
            float g = gain;
            if (ramp > 0 && i < ramp) {
                g *= static_cast<float>(i) / static_cast<float>(ramp);
            } else if (ramp > 0 && i + ramp >= nframes) {
                g *= static_cast<float>(nframes - 1u - i) / static_cast<float>(ramp);
            }
            s.play_pcm[i * 2u]     = static_cast<int16_t>(std::clamp(std::lrintf(s.play_pcm[i * 2u] * g), -32768l, 32767l));
            s.play_pcm[i * 2u + 1] = static_cast<int16_t>(std::clamp(std::lrintf(s.play_pcm[i * 2u + 1] * g), -32768l, 32767l));
        }

        WAVEFORMATEX wfx{};
        wfx.wFormatTag      = WAVE_FORMAT_PCM;
        wfx.nChannels       = 2;
        wfx.nSamplesPerSec  = kOutRate;
        wfx.wBitsPerSample  = 16;
        wfx.nBlockAlign     = 4;
        wfx.nAvgBytesPerSec = kOutRate * 4u;

        if (waveOutOpen(&s.hwo, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL) == MMSYSERR_NOERROR && s.hwo) {
            s.hdr = {};
            s.hdr.lpData = reinterpret_cast<LPSTR>(s.play_pcm.data());
            s.hdr.dwBufferLength = static_cast<DWORD>(s.play_pcm.size() * sizeof(int16_t));
            if (waveOutPrepareHeader(s.hwo, &s.hdr, sizeof(s.hdr)) == MMSYSERR_NOERROR) {
                s.hdr_prepared = true;
                if (waveOutWrite(s.hwo, &s.hdr, sizeof(s.hdr)) == MMSYSERR_NOERROR) {
                    s.using_waveout = true;
                }
            }
            if (!s.using_waveout) {
                if (s.hdr_prepared) {
                    waveOutUnprepareHeader(s.hwo, &s.hdr, sizeof(s.hdr));
                    s.hdr_prepared = false;
                }
                waveOutClose(s.hwo);
                s.hwo = nullptr;
            }
        }
    }
    return true;
}

void stop() {
    auto& s = st();
    std::lock_guard lk(s.mu);
    stop_locked(s);
}

void shutdown() {
    stop();
}

void set_audio_lang(AudioLang lang) {
    auto& s = st();
    std::lock_guard lk(s.mu);
    ensure_indexed_locked(s);
    if (lang == AudioLang::En && !s.en_pack.loaded) return;
    if (lang == AudioLang::Jp && !s.jp_pack.loaded) return;
    s.lang = lang;
}

AudioLang audio_lang() {
    auto& s = st();
    std::lock_guard lk(s.mu);
    return s.lang;
}

void set_volume(float vol_01) {
    auto& s = st();
    std::lock_guard lk(s.mu);
    s.vol = std::clamp(vol_01, 0.f, 1.f);
}

float volume() {
    auto& s = st();
    std::lock_guard lk(s.mu);
    return s.vol;
}

void update_display_text(const std::string& speaker_name, const std::string& subtitle) {
    auto& s = st();
    std::lock_guard lk(s.mu);
    if (!s.playing) return;
    if (!speaker_name.empty()) s.cur_req.speaker_name = speaker_name;
    if (!subtitle.empty())     s.cur_req.subtitle = subtitle;
}

void tick() {
    auto& s = st();
    std::lock_guard lk(s.mu);
    if (!s.playing) return;

    float t = 0.f;
    bool finished = false;
    if (s.using_waveout && s.hwo) {
        if ((s.hdr.dwFlags & WHDR_DONE) != 0) {
            finished = true;
            t = s.duration_sec;
        } else {
            MMTIME mmt{};
            mmt.wType = TIME_SAMPLES;
            if (waveOutGetPosition(s.hwo, &mmt, sizeof(mmt)) == MMSYSERR_NOERROR && mmt.wType == TIME_SAMPLES) {
                t = static_cast<float>(mmt.u.sample) / static_cast<float>(kOutRate);
            } else {
                const auto now = std::chrono::steady_clock::now();
                t = std::chrono::duration<float>(now - s.start_tp).count();
            }
            if (t >= s.duration_sec + 0.08f) finished = true;
        }
    } else {
        const auto now = std::chrono::steady_clock::now();
        t = std::chrono::duration<float>(now - s.start_tp).count();
        if (t >= s.duration_sec) finished = true;
    }

    if (finished) {
        stop_locked(s);
        return;
    }

    s.elapsed_sec = std::clamp(t, 0.f, s.duration_sec);
    s.lip_env = sample_rms_at(s.rms_20ms, s.elapsed_sec);
}

PlayStatus status() {
    auto& s = st();
    std::lock_guard lk(s.mu);
    PlayStatus out{};
    out.playing       = s.playing;
    out.indexed       = s.indexed;
    out.jp_available  = s.jp_pack.loaded;
    out.en_available  = s.en_pack.loaded;
    out.audio_lang    = s.lang;
    out.volume        = s.vol;
    if (s.playing) {
        out.event_name    = s.cur_req.event_name;
        out.speaker_id    = s.cur_req.speaker_id;
        out.speaker_name  = s.cur_req.speaker_name;
        out.speaker_color = s.cur_req.speaker_color;
        out.subtitle      = s.cur_req.subtitle;
        out.elapsed_sec   = s.elapsed_sec;
        out.duration_sec  = s.duration_sec;
        out.lip_envelope  = s.lip_env;
        out.mood          = s.cur_req.mood;
    }
    return out;
}

}  // namespace xc2::voice::player
