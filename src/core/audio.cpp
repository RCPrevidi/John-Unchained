#include "core/audio.h"

#include <windows.h>
#include <objbase.h>
#include <xaudio2.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#include "core/config.h"
#include "core/controllers.h"
#include "core/hands.h"
#include "core/log.h"
#include "core/xr.h"

namespace rdrvr::audio {
namespace {

constexpr int kRate = 48000;
constexpr int kSynthSamples = kRate * 70 / 1000;  // the synthesised click: 70 ms, mono
constexpr int kVoices = 4;                        // clicks that can sound at once

// the clicks' samples, all at the voices' format (48 kHz mono): 0 the default (EmptyClickWav or the synthesised one),
// 1 revolvers and pistols, 2 rifles, 3 shotguns (the user's sounds, round 9). Filled once by the audio thread before
// g_pcm_ready, then only read.
constexpr int kSounds = 4;
const char* const kFamilyName[kSounds] = {"default", "revolver", "rifle", "shotgun"};
const char* const kFamilyKey[kSounds] = {"EmptyClickWav", "EmptyClickRevolver", "EmptyClickRifle", "EmptyClickShotgun"};
const char* const kFamilyFile[kSounds] = {"", "RDRVR_click_revolver.wav", "RDRVR_click_rifle.wav", "RDRVR_click_shotgun.wav"};
struct Sound {
    std::vector<int16_t> pcm;  // 48 kHz mono
    bool from_wav = false;
    std::string path;          // as configured
    uint32_t src_rate = 0, src_ch = 0;  // the WAV's (0: synthesised); from 2 channels it plays 3 dB up (play_one)
    float trim_ms = 0.0f;
};
Sound g_snd[kSounds];
WAVEFORMATEX g_wf{WAVE_FORMAT_PCM, 1, 48000, 48000 * 2, 2, 16, 0};
bool g_from_wav = false;  // the default sound is EmptyClickWav's
bool g_override = false;  // EmptyClickWav set: it plays for every family
std::vector<int16_t>& g_pcm = g_snd[0].pcm;
std::atomic<bool> g_pcm_ready{false};
std::atomic<int> g_req_sound{0};  // the sound of the latest request (as the pan)
std::atomic<double> g_req_ms{0.0};  // when the latest request came (log::now_ms), for the click's delay in the log
std::atomic<uint64_t> g_family_played[kSounds] = {};

std::atomic<int> g_mode{0};  // ClickMode
std::atomic<float> g_volume{0.6f}, g_pan_max{0.5f};
std::atomic<uint32_t> g_req{0}, g_pan_bits{0};
std::atomic<uint64_t> g_requested{0}, g_played{0}, g_ended{0}, g_dropped{0};
std::atomic<bool> g_ready{false}, g_lost{false};
std::atomic<uint32_t> g_channels{0}, g_out_rate{0}, g_latency{0}, g_glitches{0};
std::atomic<const char*> g_fail_what{nullptr};
std::atomic<long> g_fail_hr{0};
HANDLE g_wake = nullptr;  // auto-reset: a click asked for, the mode changed, or the device lost
std::string g_wav_path;   // [Reload] EmptyClickWav, read by the audio thread at its start
std::string g_family_path[kSounds];  // [Reload] EmptyClickRevolver / Rifle / Shotgun (index 1-3), read at init

// the engine: the audio thread only (opened, used and released there; never from a callback or DllMain)
IXAudio2* g_xa = nullptr;
IXAudio2MasteringVoice* g_master = nullptr;
IXAudio2SourceVoice* g_voice[kVoices] = {};
uint32_t g_next = 0;

constexpr int kFx = 24;
constexpr int kFxKnife = 8, kFxSatchel = 14;
constexpr int kFxSynth = 5;
constexpr int kFxVoices = 4;
const char* const kFxName[kFx] = {"whoosh", "kick", "stomp", "punch", "chop", "spin", "catch", "tick",
                                  "knife_draw", "knife_flip", "knife_swing", "knife_thrust", "knife_hit", "knife_pull",
                                  "satchel_out", "satchel_away", "satchel_take", "cork", "tin", "drink", "chew", "map_out", "map_away", "map_mark"};
const char* const kFxStandIn[kFx - kFxSatchel] = {"knife_draw", "knife_flip", "knife_flip", "tick", "tick", "whoosh", "tick", "whoosh", "knife_flip", "tick"};
const char* const kFxKey[kFx] = {"SoundWhoosh", "SoundKick", "SoundStomp", "SoundPunch", "SoundChop", "SoundSpin", "SoundCatch", "SoundWatchTick",
                                 "SoundDraw", "SoundFlip", "SoundSwing", "SoundThrust", "SoundHit", "SoundPull",
                                 "SoundSatchelOut", "SoundSatchelAway", "SoundSatchelTake", "SoundCork", "SoundTin", "SoundDrink", "SoundChew",
                                 "SoundMapOut", "SoundMapAway", "SoundMapMark"};
const char* const kFxSection[kFx] = {"Strike", "Strike", "Strike", "Strike", "Strike", "Flywheel", "Flywheel", "Holsters",
                                     "Knife", "Knife", "Knife", "Knife", "Knife", "Knife",
                                     "Holsters", "Holsters", "Holsters", "Holsters", "Holsters", "Holsters", "Holsters",
                                     "Holsters", "Holsters", "Holsters"};
struct FxSound {
    std::vector<int16_t> pcm;
    std::string path;
    bool from_wav = false;
    std::vector<std::vector<int16_t>> alt;
    size_t turn = 0;
};
constexpr int kFxAltMax = 8;
FxSound g_fx[kFx];
std::atomic<bool> g_fx_ready{false}, g_fx_on{false}, g_fly_fx_on{false}, g_watch_fx_on{false}, g_knife_fx_on{false}, g_satchel_fx_on{false};
IXAudio2SourceVoice* g_fx_voice[kFxVoices] = {};
uint32_t g_fx_next = 0;
constexpr int kFxSpin = 5;
std::vector<int16_t> g_fx_scratch[kFxVoices];
uint32_t g_fx_rng = 0;
uint32_t fx_rand() {
    if (!g_fx_rng) {
        LARGE_INTEGER c{};
        QueryPerformanceCounter(&c);
        g_fx_rng = static_cast<uint32_t>(c.QuadPart ^ (c.QuadPart >> 32)) | 1u;
    }
    g_fx_rng ^= g_fx_rng << 13;
    g_fx_rng ^= g_fx_rng >> 17;
    g_fx_rng ^= g_fx_rng << 5;
    return g_fx_rng;
}
struct FxReq {
    int id;
    float gain, pan;
};
std::mutex g_fx_mu;
FxReq g_fx_q[8];
int g_fx_n = 0;
std::atomic<uint64_t> g_fx_played{0}, g_fx_dropped{0};
constexpr int kVarId = 1000;
constexpr int kVars = 3;
constexpr int kVarMax = 64;
const char* const kVarName[kVars] = {"Casings", "Spurs", "Reins"};
const char* const kVarFile[kVars] = {"RDRVR_fx_casing_%02d.wav", "RDRVR_fx_spur_%d.wav", "RDRVR_fx_reins_%d.wav"};
const char* const kVarSingle[kVars] = {nullptr, nullptr, "RDRVR_fx_reins.wav"};
std::vector<std::vector<int16_t>> g_var[kVars];
std::atomic<bool> g_var_ready{false};
std::atomic<bool> g_var_on[kVars] = {};
std::atomic<int> g_var_n[kVars] = {};
int g_var_last[kVars] = {-1, -1, -1};
std::atomic<uint64_t> g_var_played{0}, g_var_dropped{0};

struct EngineCb final : IXAudio2EngineCallback {
    void STDMETHODCALLTYPE OnProcessingPassStart() override {}
    void STDMETHODCALLTYPE OnProcessingPassEnd() override {}
    void STDMETHODCALLTYPE OnCriticalError(HRESULT) override {  // the device lost or changed: reopened on the thread
        g_lost = true;
        SetEvent(g_wake);
    }
};
struct VoiceCb final : IXAudio2VoiceCallback {
    void STDMETHODCALLTYPE OnVoiceProcessingPassStart(UINT32) override {}
    void STDMETHODCALLTYPE OnVoiceProcessingPassEnd() override {}
    void STDMETHODCALLTYPE OnStreamEnd() override {}
    void STDMETHODCALLTYPE OnBufferStart(void*) override {}
    void STDMETHODCALLTYPE OnBufferEnd(void*) override { g_ended.fetch_add(1, std::memory_order_relaxed); }
    void STDMETHODCALLTYPE OnLoopEnd(void*) override {}
    void STDMETHODCALLTYPE OnVoiceError(void*, HRESULT) override {}
};
EngineCb g_engine_cb;
VoiceCb g_voice_cb;

const char* mode_name(int m) { return m == 1 ? "buzz" : m == 2 ? "both" : m == 3 ? "off" : "sound"; }
int parse_mode(const std::string& s) { return s == "buzz" ? 1 : s == "both" ? 2 : s == "off" ? 3 : 0; }
float clamp01(float v) { return !(v >= 0.0f) ? 0.0f : v > 1.0f ? 1.0f : v; }

// A hammer falling on an empty chamber: a 4 ms high-passed noise burst and four inharmonic metal modes (2.3-7.3 kHz,
// 4-12 ms decays) with a low thump, then a smaller second strike 9 ms later (the hammer's bounce); -6 dBFS peak, 0.3 ms
// fade in, 10 ms fade out. Deterministic (a fixed noise seed).
void synth_click(std::vector<int16_t>& out) {
    std::vector<float> x(kSynthSamples, 0.0f);
    uint32_t seed = 0x2545F491u;
    auto noise = [&] {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(static_cast<int32_t>(seed)) * (1.0f / 2147483648.0f);
    };
    struct Mode {
        float f, a, tau;
    };
    const Mode ring[] = {{2350, 0.35f, 0.012f}, {3720, 0.30f, 0.009f}, {5180, 0.22f, 0.006f}, {7300, 0.12f, 0.004f}, {190, 0.25f, 0.005f}};
    auto strike = [&](int at, float gain) {
        float hp = 0, prev = 0;
        for (int i = 0; at + i < kSynthSamples; ++i) {
            const float t = static_cast<float>(i) / kRate;
            float s = 0;
            if (t < 0.004f) {  // decaying in 0.6 ms, one-pole high-passed at about 900 Hz
                const float w = noise() * std::exp(-t / 0.0006f);
                hp = 0.89f * (hp + w - prev);
                prev = w;
                s += 0.9f * hp;
            }
            for (const Mode& m : ring) s += m.a * std::sin(6.2831853f * m.f * t) * std::exp(-t / m.tau);
            x[static_cast<size_t>(at + i)] += gain * s;
        }
    };
    strike(0, 1.0f);
    strike(kRate * 9 / 1000, 0.35f);
    float peak = 1e-6f;
    for (float v : x) peak = std::max(peak, std::fabs(v));
    const int fin = kRate * 3 / 10000, fout = kRate / 100;
    out.resize(kSynthSamples);
    for (int i = 0; i < kSynthSamples; ++i) {
        float g = 0.5f / peak;
        if (i < fin) g *= static_cast<float>(i) / fin;
        if (i > kSynthSamples - fout) g *= static_cast<float>(kSynthSamples - i) / fout;
        out[static_cast<size_t>(i)] = static_cast<int16_t>(std::lrintf(std::clamp(x[static_cast<size_t>(i)] * g, -1.0f, 1.0f) * 32767.0f));
    }
}

void synth_thump(std::vector<float>& x, float f0, float f1, float dur, float tau, float noise, float ntau, float lp, uint32_t seed) {
    const int n = static_cast<int>(dur * kRate);
    if (static_cast<int>(x.size()) < n) x.resize(static_cast<size_t>(n), 0.0f);
    float ph = 0.0f, lo = 0.0f;
    for (int i = 0; i < n; ++i) {
        const float t = static_cast<float>(i) / kRate;
        const float f = f1 + (f0 - f1) * std::exp(-t / 0.04f);
        ph += 6.2831853f * f / kRate;
        const float env = (1.0f - std::exp(-t / 0.002f)) * std::exp(-t / tau);
        seed = seed * 1664525u + 1013904223u;
        const float w = static_cast<float>(static_cast<int32_t>(seed)) * (1.0f / 2147483648.0f);
        lo += lp * (w - lo);
        x[static_cast<size_t>(i)] += std::sin(ph) * env + noise * lo * std::exp(-t / ntau);
    }
}
void synth_whoosh(std::vector<float>& x, float dur, float lo_hz, float peak, float end_hz, uint32_t seed) {
    const int n = static_cast<int>(dur * kRate);
    x.assign(static_cast<size_t>(n), 0.0f);
    float low = 0.0f, band = 0.0f;
    for (int i = 0; i < n; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(n);
        const float fc = u < 0.55f ? lo_hz + (peak - lo_hz) * (u / 0.55f) : peak + (end_hz - peak) * ((u - 0.55f) / 0.45f);
        const float f = 2.0f * std::sin(3.14159265f * fc / kRate);
        seed = seed * 1664525u + 1013904223u;
        const float w = static_cast<float>(static_cast<int32_t>(seed)) * (1.0f / 2147483648.0f);
        low += f * band;
        const float high = w - low - 0.9f * band;
        band += f * high;
        const float s = std::sin(3.14159265f * u);
        x[static_cast<size_t>(i)] = band * s * s;
    }
}
void add_slap(std::vector<float>& x, float gain, float tau, uint32_t seed) {
    const int n = std::min(static_cast<int>(x.size()), static_cast<int>(tau * 8.0f * kRate));
    float hp = 0.0f, prev = 0.0f;
    for (int i = 0; i < n; ++i) {
        const float t = static_cast<float>(i) / kRate;
        seed = seed * 1664525u + 1013904223u;
        const float w = static_cast<float>(static_cast<int32_t>(seed)) * (1.0f / 2147483648.0f) * std::exp(-t / tau);
        hp = 0.85f * (hp + w - prev);
        prev = w;
        x[static_cast<size_t>(i)] += gain * hp;
    }
}
void finish(const std::vector<float>& x, float peak, std::vector<int16_t>& out) {
    float m = 1e-6f;
    for (float v : x) m = std::max(m, std::fabs(std::tanh(1.4f * v)));
    const size_t n = x.size();
    const size_t fin = kRate / 2000, fout = kRate / 100;
    out.resize(n);
    for (size_t i = 0; i < n; ++i) {
        float g = peak / m;
        if (i < fin) g *= static_cast<float>(i) / static_cast<float>(fin);
        if (i + fout > n) g *= static_cast<float>(n - i) / static_cast<float>(fout);
        out[i] = static_cast<int16_t>(std::lrintf(std::clamp(std::tanh(1.4f * x[i]) * g, -1.0f, 1.0f) * 32767.0f));
    }
}
void synth_fx(int id, std::vector<int16_t>& out) {
    std::vector<float> x;
    switch (id) {
        case 0:
            synth_whoosh(x, 0.24f, 350.0f, 1600.0f, 600.0f, 0x1B873593u);
            finish(x, 0.45f, out);
            break;
        case 1:
            synth_thump(x, 140.0f, 48.0f, 0.30f, 0.10f, 0.5f, 0.006f, 0.25f, 0x85EBCA6Bu);
            add_slap(x, 0.25f, 0.004f, 0xC2B2AE35u);
            finish(x, 0.85f, out);
            break;
        case 2:
            synth_thump(x, 110.0f, 38.0f, 0.38f, 0.13f, 0.8f, 0.030f, 0.08f, 0x27D4EB2Fu);
            finish(x, 0.90f, out);
            break;
        case 3:
            synth_thump(x, 170.0f, 70.0f, 0.18f, 0.05f, 0.6f, 0.004f, 0.35f, 0x165667B1u);
            add_slap(x, 0.35f, 0.003f, 0xD3A2646Cu);
            finish(x, 0.75f, out);
            break;
        default:
            synth_thump(x, 220.0f, 110.0f, 0.14f, 0.03f, 0.2f, 0.004f, 0.4f, 0xFD7046C5u);
            add_slap(x, 0.9f, 0.006f, 0xB55A4F09u);
            finish(x, 0.80f, out);
            break;
    }
}

// [Reload] EmptyClickWav and the families' WAVs: a RIFF WAVE of 16-bit PCM, 1 or 2 channels, 8-96 kHz; at most 2 s are
// kept.
enum class WavRead { Ok, CannotOpen, NotPcm };
WavRead read_wav(const std::wstring& path, std::vector<int16_t>& pcm, WAVEFORMATEX& wf) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return WavRead::CannotOpen;
    std::vector<uint8_t> d;
    if (std::fseek(f, 0, SEEK_END) == 0) {
        const long n = std::ftell(f);
        if (n > 12 && n < 16 * 1024 * 1024 && std::fseek(f, 0, SEEK_SET) == 0) {
            d.resize(static_cast<size_t>(n));
            if (std::fread(d.data(), 1, d.size(), f) != d.size()) d.clear();
        }
    }
    std::fclose(f);
    if (d.size() < 12 || std::memcmp(&d[0], "RIFF", 4) != 0 || std::memcmp(&d[8], "WAVE", 4) != 0) return WavRead::NotPcm;
    uint16_t tag = 0, ch = 0, bits = 0;
    uint32_t rate = 0;
    bool fmt = false;
    for (size_t p = 12; p + 8 <= d.size();) {
        uint32_t len = 0;
        std::memcpy(&len, &d[p + 4], 4);
        const size_t body = p + 8;
        if (len > d.size() - body) len = static_cast<uint32_t>(d.size() - body);
        if (std::memcmp(&d[p], "fmt ", 4) == 0 && len >= 16) {
            std::memcpy(&tag, &d[body], 2);
            std::memcpy(&ch, &d[body + 2], 2);
            std::memcpy(&rate, &d[body + 4], 4);
            std::memcpy(&bits, &d[body + 14], 2);
            if (tag == 0xFFFE && len >= 26) std::memcpy(&tag, &d[body + 24], 2);  // WAVE_FORMAT_EXTENSIBLE: the subformat
            fmt = true;
        } else if (std::memcmp(&d[p], "data", 4) == 0 && fmt) {
            if (tag != WAVE_FORMAT_PCM || bits != 16 || ch < 1 || ch > 2 || rate < 8000 || rate > 96000) return WavRead::NotPcm;
            size_t n = len / 2;
            n = std::min<size_t>(n, static_cast<size_t>(rate) * ch * 2);
            n -= n % ch;
            if (!n) return WavRead::NotPcm;
            pcm.assign(n, 0);
            std::memcpy(pcm.data(), &d[body], n * 2);
            wf = {WAVE_FORMAT_PCM, ch, rate, rate * ch * 2, static_cast<WORD>(ch * 2), 16, 0};
            return WavRead::Ok;
        }
        p = body + len + (len & 1);
    }
    return WavRead::NotPcm;
}

// A source above 48 kHz before it is decimated: a 63-tap Blackman-windowed sinc at 20 kHz (flat to 16 kHz, 64 dB or more
// down from 24 kHz and 80 from 28 kHz at 88.2 and 96 kHz), so nothing above the voices' 24 kHz folds back into the
// click. Zero phase.
void low_pass_20k(std::vector<float>& x, uint32_t rate) {
    constexpr int kHalf = 31;
    constexpr double kPi = 3.14159265358979;
    const double fc = 20000.0 / static_cast<double>(rate);  // cycles a sample
    float h[2 * kHalf + 1];
    double sum = 0;
    for (int k = -kHalf; k <= kHalf; ++k) {
        const double s = k ? std::sin(2.0 * kPi * fc * k) / (kPi * k) : 2.0 * fc;
        const double w = 0.42 + 0.5 * std::cos(kPi * k / kHalf) + 0.08 * std::cos(2.0 * kPi * k / kHalf);
        h[k + kHalf] = static_cast<float>(s * w);
        sum += s * w;
    }
    for (float& c : h) c = static_cast<float>(c / sum);  // unity at DC
    std::vector<float> pad(x.size() + 2 * kHalf, 0.0f);  // zeros beyond both ends
    std::copy(x.begin(), x.end(), pad.begin() + kHalf);
    for (size_t i = 0; i < x.size(); ++i) {
        float v = 0;
        for (int k = 0; k <= 2 * kHalf; ++k) v += h[k] * pad[i + static_cast<size_t>(k)];
        x[i] = v;
    }
}

// Any 16-bit PCM (1-2 channels, any rate) to the voices' 48 kHz mono: the channels averaged, low-passed when above
// 48 kHz, linear interpolation, the leading samples below -50 dBFS dropped (the click at once), at most 2 s kept.
void to_voice_format(const std::vector<int16_t>& in, const WAVEFORMATEX& f, std::vector<int16_t>& out, float* trim_ms) {
    const int ch = f.nChannels ? f.nChannels : 1;
    const size_t frames = in.size() / static_cast<size_t>(ch);
    std::vector<float> mono(frames);
    for (size_t i = 0; i < frames; ++i) {
        float v = 0;
        for (int c = 0; c < ch; ++c) v += in[i * ch + c];
        mono[i] = v / static_cast<float>(ch);
    }
    if (f.nSamplesPerSec > static_cast<DWORD>(kRate)) low_pass_20k(mono, f.nSamplesPerSec);
    size_t first = 0;
    while (first < frames && std::fabs(mono[first]) < 104.0f) ++first;  // -50 dBFS of 32767
    if (first == frames) first = 0;
    if (trim_ms) *trim_ms = 1000.0f * static_cast<float>(first) / static_cast<float>(f.nSamplesPerSec ? f.nSamplesPerSec : 1);
    const double step = static_cast<double>(f.nSamplesPerSec) / static_cast<double>(kRate);
    out.clear();
    for (double t = static_cast<double>(first); t + 1.0 < static_cast<double>(frames) && out.size() < static_cast<size_t>(kRate) * 2; t += step) {
        const size_t i = static_cast<size_t>(t);
        const float a = static_cast<float>(t - static_cast<double>(i));
        const float v = mono[i] * (1.0f - a) + mono[i + 1] * a;
        out.push_back(static_cast<int16_t>(std::lrintf(std::clamp(v, -32768.0f, 32767.0f))));
    }
}

// A path from the ini, made wide (its bytes as UTF-8, else in the ANSI code page): absolute, or a name next to RDR.exe
// (the deploy's folder). Never narrowed: the game's folder may hold any character.
std::wstring resolve(const std::string& p) {
    auto widen = [&p](UINT cp, DWORD flags) {
        const int n = MultiByteToWideChar(cp, flags, p.data(), static_cast<int>(p.size()), nullptr, 0);
        std::wstring w(n > 0 ? static_cast<size_t>(n) : 0, L'\0');
        if (n > 0) MultiByteToWideChar(cp, flags, p.data(), static_cast<int>(p.size()), w.data(), n);
        return w;
    };
    std::wstring w = widen(CP_UTF8, MB_ERR_INVALID_CHARS);
    if (w.empty()) w = widen(CP_ACP, 0);
    if (w.empty() || (w.size() > 1 && w[1] == L':') || w[0] == L'\\' || w[0] == L'/') return w;
    wchar_t buf[MAX_PATH];
    return log::path_in_game_dir(w.c_str(), buf, MAX_PATH);
}

void engine_close() {
    g_ready = false;
    for (auto& v : g_voice)
        if (v) {
            v->DestroyVoice();
            v = nullptr;
        }
    for (auto& v : g_fx_voice)
        if (v) {
            v->DestroyVoice();
            v = nullptr;
        }
    if (g_master) {
        g_master->DestroyVoice();
        g_master = nullptr;
    }
    if (g_xa) {
        g_xa->Release();
        g_xa = nullptr;
    }
}

bool fail(const char* what, HRESULT hr) {
    engine_close();
    if (g_fail_what.load() != what || g_fail_hr.load() != hr)  // once per failure, not at every retry
        log::warn("[audio] %s failed (0x%08lx): no click sound until it opens", what, static_cast<unsigned long>(hr));
    g_fail_what = what;
    g_fail_hr = hr;
    return false;
}

// The game's own way (FUN_140f69f10): xaudio2_9.dll from System32, the default device, the GameEffects category.
bool engine_open() {
    static HMODULE m = LoadLibraryExW(L"xaudio2_9.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    using CreateV = HRESULT(WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR, DWORD);
    using Create = HRESULT(WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR);
    HRESULT hr = E_FAIL;
    if (auto cv = m ? reinterpret_cast<CreateV>(GetProcAddress(m, "XAudio2CreateWithVersionInfo")) : nullptr)
        hr = cv(&g_xa, 0, XAUDIO2_DEFAULT_PROCESSOR, 0x0A000008);
    else if (auto c = m ? reinterpret_cast<Create>(GetProcAddress(m, "XAudio2Create")) : nullptr)
        hr = c(&g_xa, 0, XAUDIO2_DEFAULT_PROCESSOR);
    if (FAILED(hr) || !g_xa) return fail(m ? "XAudio2Create" : "loading xaudio2_9.dll", FAILED(hr) ? hr : E_FAIL);
    g_xa->RegisterForCallbacks(&g_engine_cb);
    hr = g_xa->CreateMasteringVoice(&g_master, XAUDIO2_DEFAULT_CHANNELS, XAUDIO2_DEFAULT_SAMPLERATE, 0, nullptr, nullptr,
                                    AudioCategory_GameEffects);
    if (FAILED(hr)) return fail("CreateMasteringVoice", hr);
    XAUDIO2_VOICE_DETAILS vd{};
    g_master->GetVoiceDetails(&vd);
    g_channels = vd.InputChannels;
    g_out_rate = vd.InputSampleRate;
    for (auto& v : g_voice)
        if (FAILED(hr = g_xa->CreateSourceVoice(&v, &g_wf, 0, XAUDIO2_DEFAULT_FREQ_RATIO, &g_voice_cb))) return fail("CreateSourceVoice", hr);
    for (auto& v : g_fx_voice)
        if (FAILED(hr = g_xa->CreateSourceVoice(&v, &g_wf, 0, XAUDIO2_DEFAULT_FREQ_RATIO, &g_voice_cb))) return fail("CreateSourceVoice (strike)", hr);
    g_fail_what = nullptr;
    g_fail_hr = 0;
    g_ready = true;
    log::info("[audio] ready: the default device, %u channels at %u Hz, %d click voices", vd.InputChannels, vd.InputSampleRate, kVoices);
    return true;
}

void play_one() {
    if (!g_ready.load()) {
        g_dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const float pan = std::bit_cast<float>(g_pan_bits.load(std::memory_order_relaxed));
    const float a = (pan + 1.0f) * 0.78539816f;  // constant power: cos/sin over 0..pi/2
    int si = g_req_sound.load(std::memory_order_relaxed);
    si = si < 0 || si >= kSounds || g_snd[si].pcm.empty() || g_override ? 0 : si;
    // a sound from 2 channels (averaged) gets the stereo voice's sqrt 2 back in the matrix, not in its samples (they
    // would clip): a file with L = R plays at unity on each side when centred, as before the voices were mono
    const float g = g_snd[si].from_wav && g_snd[si].src_ch == 2 ? 1.41421356f : 1.0f;
    const UINT32 dc = g_channels.load();
    for (int k = 0; k < kVoices; ++k) {
        IXAudio2SourceVoice* v = g_voice[g_next++ % kVoices];
        XAUDIO2_VOICE_STATE s{};
        v->GetState(&s, XAUDIO2_VOICE_NOSAMPLESPLAYED);
        if (s.BuffersQueued) continue;  // still sounding
        float lv[8] = {};               // the mono voice (g_wf) to each output channel
        if (dc == 1) {
            lv[0] = 1.0f;  // the average: what the stereo voice's 0.5 + 0.5 gave
        } else {
            lv[0] = std::cos(a) * g;
            lv[1] = std::sin(a) * g;
        }
        if (dc >= 1 && dc <= 8) v->SetOutputMatrix(nullptr, 1, dc, lv);
        v->SetVolume(g_volume.load());
        XAUDIO2_BUFFER b{};
        b.Flags = XAUDIO2_END_OF_STREAM;
        const std::vector<int16_t>& pcm = g_snd[si].pcm;
        b.AudioBytes = static_cast<UINT32>(pcm.size() * sizeof(int16_t));
        b.pAudioData = reinterpret_cast<const BYTE*>(pcm.data());
        if (SUCCEEDED(v->SubmitSourceBuffer(&b)) && SUCCEEDED(v->Start(0))) {
            g_played.fetch_add(1, std::memory_order_relaxed);
            g_family_played[si].fetch_add(1, std::memory_order_relaxed);
            log::info("[audio] click: the %s's (%s, pan %+.2f), %.1f ms after the trigger", kFamilyName[si],
                      g_snd[si].from_wav ? g_snd[si].path.c_str() : "synthesised", pan, log::now_ms() - g_req_ms.load(std::memory_order_relaxed));
        } else {
            g_dropped.fetch_add(1, std::memory_order_relaxed);
        }
        return;
    }
    g_dropped.fetch_add(1, std::memory_order_relaxed);
}

void play_fx(const FxReq& q) {
    if (!g_ready.load() || !g_fx_ready.load(std::memory_order_acquire) || q.id < 0 || q.id >= kFx || g_fx[q.id].pcm.empty()) {
        g_fx_dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const float a = (std::clamp(q.pan, -1.0f, 1.0f) + 1.0f) * 0.78539816f;
    const UINT32 dc = g_channels.load();
    for (int k = 0; k < kFxVoices; ++k) {
        const uint32_t vi = g_fx_next++ % kFxVoices;
        IXAudio2SourceVoice* v = g_fx_voice[vi];
        if (!v) break;
        XAUDIO2_VOICE_STATE s{};
        v->GetState(&s, XAUDIO2_VOICE_NOSAMPLESPLAYED);
        if (s.BuffersQueued) continue;
        float lv[8] = {};
        if (dc == 1) {
            lv[0] = 1.0f;
        } else {
            lv[0] = std::cos(a);
            lv[1] = std::sin(a);
        }
        if (dc >= 1 && dc <= 8) v->SetOutputMatrix(nullptr, 1, dc, lv);
        v->SetVolume(std::clamp(q.gain, 0.0f, 1.0f));
        XAUDIO2_BUFFER b{};
        b.Flags = XAUDIO2_END_OF_STREAM;
        FxSound& fs = g_fx[q.id];
        const size_t takes = 1 + fs.alt.size();
        const size_t t = fs.turn++ % takes;
        const std::vector<int16_t>& pcm = t == 0 ? fs.pcm : fs.alt[t - 1];
        const int16_t* data = pcm.data();
        size_t n = pcm.size();
        if (q.id == kFxSpin && n >= 960) {
            const size_t len = n / 2;
            const size_t start = static_cast<size_t>(fx_rand() % static_cast<uint32_t>(n - len + 1));
            std::vector<int16_t>& sc = g_fx_scratch[vi];
            sc.assign(pcm.begin() + static_cast<std::ptrdiff_t>(start), pcm.begin() + static_cast<std::ptrdiff_t>(start + len));
            const size_t fade = std::min<size_t>(384, len / 4);
            for (size_t i = 0; i < fade; ++i) {
                const float g = static_cast<float>(i) / static_cast<float>(fade);
                sc[i] = static_cast<int16_t>(static_cast<float>(sc[i]) * g);
                sc[len - 1 - i] = static_cast<int16_t>(static_cast<float>(sc[len - 1 - i]) * g);
            }
            data = sc.data();
            n = len;
        }
        b.AudioBytes = static_cast<UINT32>(n * sizeof(int16_t));
        b.pAudioData = reinterpret_cast<const BYTE*>(data);
        if (SUCCEEDED(v->SubmitSourceBuffer(&b)) && SUCCEEDED(v->Start(0))) g_fx_played.fetch_add(1, std::memory_order_relaxed);
        else g_fx_dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    g_fx_dropped.fetch_add(1, std::memory_order_relaxed);
}

void load_vars() {
    char name[48];
    for (int f = 0; f < kVars; ++f) {
        auto add = [&](const char* nm) {
            std::vector<int16_t> pcm, out;
            WAVEFORMATEX wf{};
            const WavRead r = read_wav(resolve(nm), pcm, wf);
            if (r == WavRead::NotPcm) log::warn("[audio] [%s] %s: not a 16-bit PCM WAV of 1-2 channels at 8-96 kHz; skipped", kVarName[f], nm);
            if (r != WavRead::Ok) return;
            to_voice_format(pcm, wf, out, nullptr);
            if (!out.empty()) g_var[f].push_back(std::move(out));
        };
        if (kVarSingle[f]) add(kVarSingle[f]);
        for (int i = 1; i <= kVarMax; ++i) {
            std::snprintf(name, sizeof name, kVarFile[f], i);
            add(name);
        }
        g_var_n[f].store(static_cast<int>(g_var[f].size()), std::memory_order_relaxed);
        log::info("[audio] [%s] %zu sounds (%s)%s", kVarName[f], g_var[f].size(), kVarFile[f], g_var[f].empty() ? ": none, silent" : "");
    }
    g_var_ready.store(true, std::memory_order_release);
}

void play_var(const FxReq& q) {
    const int f = q.id - kVarId;
    const int n = (f >= 0 && f < kVars) ? static_cast<int>(g_var[f].size()) : 0;
    if (!g_ready.load() || !g_var_ready.load(std::memory_order_acquire) || n == 0) {
        g_var_dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    int pick = static_cast<int>(fx_rand() % static_cast<uint32_t>(n));
    if (n > 1 && pick == g_var_last[f]) pick = (pick + 1 + static_cast<int>(fx_rand() % static_cast<uint32_t>(n - 1))) % n;
    const float gain = std::clamp(q.gain, 0.0f, 1.0f) * (0.7f + 0.3f * static_cast<float>(fx_rand() % 1001u) / 1000.0f);
    const float a = (std::clamp(q.pan, -1.0f, 1.0f) + 1.0f) * 0.78539816f;
    const UINT32 dc = g_channels.load();
    for (int k = 0; k < kFxVoices; ++k) {
        const uint32_t vi = g_fx_next++ % kFxVoices;
        IXAudio2SourceVoice* v = g_fx_voice[vi];
        if (!v) break;
        XAUDIO2_VOICE_STATE s{};
        v->GetState(&s, XAUDIO2_VOICE_NOSAMPLESPLAYED);
        if (s.BuffersQueued) continue;
        float lv[8] = {};
        if (dc == 1) {
            lv[0] = 1.0f;
        } else {
            lv[0] = std::cos(a);
            lv[1] = std::sin(a);
        }
        if (dc >= 1 && dc <= 8) v->SetOutputMatrix(nullptr, 1, dc, lv);
        v->SetVolume(gain);
        XAUDIO2_BUFFER b{};
        b.Flags = XAUDIO2_END_OF_STREAM;
        const std::vector<int16_t>& pcm = g_var[f][static_cast<size_t>(pick)];
        b.AudioBytes = static_cast<UINT32>(pcm.size() * sizeof(int16_t));
        b.pAudioData = reinterpret_cast<const BYTE*>(pcm.data());
        if (SUCCEEDED(v->SubmitSourceBuffer(&b)) && SUCCEEDED(v->Start(0))) {
            g_var_last[f] = pick;
            g_var_played.fetch_add(1, std::memory_order_relaxed);
        } else {
            g_var_dropped.fetch_add(1, std::memory_order_relaxed);
        }
        return;
    }
    g_var_dropped.fetch_add(1, std::memory_order_relaxed);
}

DWORD WINAPI audio_thread(void*) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);  // this thread only
    for (int si = 0; si < kSounds; ++si) {  // the default (0), then the families' (1-3)
        Sound& snd = g_snd[si];
        snd.path = si == 0 ? g_wav_path : g_family_path[si];
        std::vector<int16_t> pcm;
        WAVEFORMATEX wf{};
        bool wav = false;
        if (!snd.path.empty()) {  // the configured name in the log lines (the wide path may not print)
            const WavRead r = read_wav(resolve(snd.path), pcm, wf);
            wav = r == WavRead::Ok;
            const char* instead = si == 0 ? "synthesised click" : "default click";
            if (r == WavRead::CannotOpen)
                log::warn("[audio] %s: cannot open %s; the %s", kFamilyKey[si], snd.path.c_str(), instead);
            else if (r == WavRead::NotPcm)
                log::warn("[audio] %s %s: not a 16-bit PCM WAV of 1-2 channels at 8-96 kHz; the %s", kFamilyKey[si], snd.path.c_str(), instead);
        }
        if (wav) {
            to_voice_format(pcm, wf, snd.pcm, &snd.trim_ms);
            snd.src_rate = wf.nSamplesPerSec;
            snd.src_ch = wf.nChannels;
            snd.from_wav = !snd.pcm.empty();
            log::info("[audio] the %s's click from %s (%u Hz, %u channels; %zu samples at 48 kHz mono, %.1f ms of silence trimmed)",
                      kFamilyName[si], snd.path.c_str(), snd.src_rate, snd.src_ch, snd.pcm.size(), snd.trim_ms);
        }
        if (si == 0 && !snd.from_wav) synth_click(snd.pcm);  // 48 kHz mono already
    }
    g_from_wav = g_snd[0].from_wav;
    g_override = g_from_wav;  // EmptyClickWav, when set, plays for every family
    g_pcm_ready.store(true, std::memory_order_release);
    for (int i = 0; i < kFx; ++i) {
        FxSound& s = g_fx[i];
        std::vector<int16_t> pcm;
        WAVEFORMATEX wf{};
        const bool is_default = s.path == std::string("RDRVR_fx_") + kFxName[i] + ".wav";
        if (!s.path.empty()) {
            const WavRead r = read_wav(resolve(s.path), pcm, wf);
            if (r == WavRead::Ok) {
                to_voice_format(pcm, wf, s.pcm, nullptr);
                s.from_wav = !s.pcm.empty();
            } else if (!is_default || r == WavRead::NotPcm) {
                log::warn("[audio] [%s] %s %s: %s; %s instead", kFxSection[i], kFxKey[i], s.path.c_str(),
                          r == WavRead::CannotOpen ? "cannot open" : "not a 16-bit PCM WAV of 1-2 channels at 8-96 kHz",
                          i < kFxSynth ? "synthesised" : "silent");
            }
        }
        if (!s.from_wav && i < kFxSynth) synth_fx(i, s.pcm);
        if (!s.from_wav && i >= kFxSatchel) {
            pcm.clear();
            if (read_wav(resolve(std::string("RDRVR_fx_") + kFxStandIn[i - kFxSatchel] + ".wav"), pcm, wf) == WavRead::Ok) to_voice_format(pcm, wf, s.pcm, nullptr);
        }
        const size_t dot = s.path.rfind('.');
        if (s.from_wav && dot != std::string::npos) {
            for (int k = 2; k <= kFxAltMax; ++k) {
                const std::string ap = s.path.substr(0, dot) + "_" + std::to_string(k) + s.path.substr(dot);
                std::vector<int16_t> apcm, aout;
                WAVEFORMATEX awf{};
                const WavRead ar = read_wav(resolve(ap), apcm, awf);
                if (ar == WavRead::NotPcm)
                    log::warn("[audio] [%s] %s: not a 16-bit PCM WAV of 1-2 channels at 8-96 kHz; skipped", kFxSection[i], ap.c_str());
                if (ar != WavRead::Ok) break;
                to_voice_format(apcm, awf, aout, nullptr);
                if (aout.empty()) break;
                s.alt.push_back(std::move(aout));
            }
            if (!s.alt.empty())
                log::info("[audio] [%s] %s: %zu takes in turn (%s and %s_2..%zu)", kFxSection[i], kFxName[i], 1 + s.alt.size(), s.path.c_str(),
                          s.path.substr(0, dot).c_str(), 1 + s.alt.size());
        }
    }
    g_fx_ready.store(true, std::memory_order_release);
    log::info("[audio] [Strike] sounds: whoosh %s, kick %s, stomp %s, punch %s, chop %s", g_fx[0].from_wav ? g_fx[0].path.c_str() : "synthesised",
              g_fx[1].from_wav ? g_fx[1].path.c_str() : "synthesised", g_fx[2].from_wav ? g_fx[2].path.c_str() : "synthesised",
              g_fx[3].from_wav ? g_fx[3].path.c_str() : "synthesised", g_fx[4].from_wav ? g_fx[4].path.c_str() : "synthesised");
    log::info("[audio] [Flywheel] sounds: spin %s, catch %s", g_fx[5].from_wav ? g_fx[5].path.c_str() : "none (no WAV: silent)",
              g_fx[6].from_wav ? g_fx[6].path.c_str() : "none (no WAV: silent)");
    log::info("[audio] [Holsters] the pocket watch's tick: %s", g_fx[7].from_wav ? g_fx[7].path.c_str() : "none (no WAV: silent)");
    {
        int have = 0;
        for (int i = kFxKnife; i < kFxSatchel; ++i) have += g_fx[i].from_wav ? 1 : 0;
        log::info("[audio] [Knife] sounds: %d of %d WAVs found (a missing one is silent)", have, kFxSatchel - kFxKnife);
        have = 0;
        for (int i = kFxSatchel; i < kFx; ++i) have += g_fx[i].from_wav ? 1 : 0;
        log::info("[audio] the satchel's and the map's sounds: %d of %d of their own (a missing one: another recording in its place)", have, kFx - kFxSatchel);
    }
    load_vars();
    uint32_t seen = g_req.load(std::memory_order_acquire);
    for (;;) {
        const int m = g_mode.load();
        bool var_on = false;
        for (int f = 0; f < kVars; ++f) var_on = var_on || g_var_on[f].load(std::memory_order_relaxed);
        const bool want = m == 0 || m == 2 || g_fx_on.load(std::memory_order_relaxed) || g_fly_fx_on.load(std::memory_order_relaxed) ||
                          g_watch_fx_on.load(std::memory_order_relaxed) || g_knife_fx_on.load(std::memory_order_relaxed) ||
                          g_satchel_fx_on.load(std::memory_order_relaxed) || var_on;
        if (g_lost.exchange(false)) {
            engine_close();
            if (want) log::warn("[audio] the device was lost or changed: reopening");
        }
        if (!want && g_xa) {
            engine_close();
            log::info("[audio] closed (the empty gun does not click a sound)");
        }
        if (want && !g_ready.load()) engine_open();  // tried again at each wake while it fails
        const uint32_t cur = g_req.load(std::memory_order_acquire);
        for (uint32_t k = 0; k < cur - seen; ++k) {
            if (k < kVoices)
                play_one();
            else
                g_dropped.fetch_add(1, std::memory_order_relaxed);
        }
        seen = cur;
        {
            FxReq q[8];
            int n = 0;
            {
                std::lock_guard lk(g_fx_mu);
                n = g_fx_n;
                std::copy(g_fx_q, g_fx_q + n, q);
                g_fx_n = 0;
            }
            for (int i = 0; i < n; ++i) {
                if (q[i].id >= kVarId)
                    play_var(q[i]);
                else
                    play_fx(q[i]);
            }
        }
        if (g_xa) {
            XAUDIO2_PERFORMANCE_DATA pd{};
            g_xa->GetPerformanceData(&pd);
            g_latency = pd.CurrentLatencyInSamples;
            g_glitches = pd.GlitchesSinceEngineStarted;
        }
        WaitForSingleObject(g_wake, 5000);
    }
}

void request(float pan, int sound = 0) {
    g_req_sound.store(sound, std::memory_order_relaxed);
    g_req_ms.store(log::now_ms(), std::memory_order_relaxed);
    g_pan_bits.store(std::bit_cast<uint32_t>(pan), std::memory_order_relaxed);
    g_requested.fetch_add(1, std::memory_order_relaxed);
    g_req.fetch_add(1, std::memory_order_release);
    if (g_wake) SetEvent(g_wake);
}

// The gun hand's side of the head (both in the OpenXR LOCAL space), up to EmptyClickPan.
float click_pan(int h) {
    const float pm = g_pan_max.load(std::memory_order_relaxed);
    xr::EyeView ev[2];
    const hands::Hand hd = hands::get(h);
    if (hd.valid && xr::eye_views_peek(ev)) {
        const float* q = ev[0].orientation;  // x y z w; the head's right: the rotation's first column
        const float r[3] = {1 - 2 * (q[1] * q[1] + q[2] * q[2]), 2 * (q[0] * q[1] + q[3] * q[2]), 2 * (q[0] * q[2] - q[3] * q[1])};
        float x = 0;
        for (int k = 0; k < 3; ++k) x += (hd.pos[k] - 0.5f * (ev[0].position[k] + ev[1].position[k])) * r[k];
        return std::clamp(x / 0.35f, -1.0f, 1.0f) * pm;
    }
    return (h == 1 ? 1.0f : -1.0f) * pm;
}

}  // namespace

void init() {
    g_mode = parse_mode(config::get_string("Reload", "EmptyClick", "sound"));
    g_volume = clamp01(config::get_float("Reload", "EmptyClickVolume", 0.6f));
    g_pan_max = clamp01(config::get_float("Reload", "EmptyClickPan", 0.5f));
    g_wav_path = config::get_string("Reload", "EmptyClickWav", "");
    for (int si = 1; si < kSounds; ++si) g_family_path[si] = config::get_string("Reload", kFamilyKey[si], kFamilyFile[si]);
    for (int i = 0; i < kFx; ++i)
        g_fx[i].path = config::get_string(kFxSection[i], kFxKey[i], (std::string("RDRVR_fx_") + kFxName[i] + ".wav").c_str());
    g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    bool started = false;
    if (g_wake)
        if (HANDLE t = CreateThread(nullptr, 0, audio_thread, nullptr, 0, nullptr)) {
            SetThreadDescription(t, L"RDRVR audio");
            CloseHandle(t);
            started = true;
        }
    log::info("[audio] empty gun: %s (volume %.2f, pan %.2f)%s", mode_name(g_mode.load()), g_volume.load(), g_pan_max.load(),
              started ? "" : "; NO AUDIO THREAD: the buzz only");
}

void fx(Fx f, float gain, float pan) {
    const int id = static_cast<int>(f);
    if (id < 0 || id >= kFx || !(gain > 0.0f)) return;
    {
        std::lock_guard lk(g_fx_mu);
        if (g_fx_n >= 8) {
            g_fx_dropped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        g_fx_q[g_fx_n++] = {id, gain, pan};
    }
    if (g_wake) SetEvent(g_wake);
}
void set_fx_enabled(bool on) {
    if (g_fx_on.exchange(on) != on) log::info("[audio] [Strike] sounds %s", on ? "on" : "off");
    if (g_wake) SetEvent(g_wake);
}
void set_flywheel_fx_enabled(bool on) {
    if (g_fly_fx_on.exchange(on) != on) log::info("[audio] [Flywheel] sounds %s", on ? "on" : "off");
    if (g_wake) SetEvent(g_wake);
}
void set_watch_fx_enabled(bool on) {
    if (g_watch_fx_on.exchange(on) != on) log::info("[audio] [Holsters] the pocket watch's tick %s", on ? "on" : "off");
    if (g_wake) SetEvent(g_wake);
}
void set_satchel_fx_enabled(bool on) {
    g_satchel_fx_on = on;
    if (g_wake) SetEvent(g_wake);
}
void set_knife_fx_enabled(bool on) {
    if (g_knife_fx_on.exchange(on) != on) log::info("[audio] [Knife] sounds %s", on ? "on" : "off");
    if (g_wake) SetEvent(g_wake);
}
float fx_seconds(Fx f) {
    const int id = static_cast<int>(f);
    if (id < 0 || id >= kFx || !g_fx_ready.load(std::memory_order_acquire)) return 0.0f;
    return static_cast<float>(g_fx[id].pcm.size()) / 48000.0f;
}
void var(Var v, float gain, float pan) {
    const int f = static_cast<int>(v);
    if (f < 0 || f >= kVars || !(gain > 0.0f) || !g_var_on[f].load(std::memory_order_relaxed)) return;
    {
        std::lock_guard lk(g_fx_mu);
        if (g_fx_n >= 8) {
            g_var_dropped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        g_fx_q[g_fx_n++] = {kVarId + f, gain, pan};
    }
    if (g_wake) SetEvent(g_wake);
}
void set_var_enabled(Var v, bool on) {
    const int f = static_cast<int>(v);
    if (f < 0 || f >= kVars) return;
    if (g_var_on[f].exchange(on) != on) log::info("[audio] [%s] sounds %s", kVarName[f], on ? "on" : "off");
    if (g_wake) SetEvent(g_wake);
}
int var_count(Var v) {
    const int f = static_cast<int>(v);
    return (f >= 0 && f < kVars) ? g_var_n[f].load(std::memory_order_relaxed) : 0;
}
void casing(float gain, float pan) { var(Var::Casing, gain, pan); }
void set_casings_enabled(bool on) { set_var_enabled(Var::Casing, on); }
int casing_variants() { return var_count(Var::Casing); }

int click_family(int w) {
    if (w >= 0 && w <= 7) return 1;                                     // revolvers and pistols
    if ((w >= 8 && w <= 14) || w == 19 || w == 20 || w == 31) return 2;  // repeaters and rifles, the explosive rifle
    if ((w >= 15 && w <= 18) || w == 34) return 3;                      // shotguns, the blunderbuss
    return 0;
}

void empty_click(int h, int weapon) {
    const int m = g_mode.load(std::memory_order_relaxed);
    if (m == 1 || m == 2) controllers::pulse(h, 0.6f, 12);  // the buzz
    if (m == 0 || m == 2) request(click_pan(h), click_family(weapon));
}

void preview(int weapon) {
    const int f = click_family(weapon);
    request(click_pan(1), f ? f : 1);  // the right hand's side, as "sound click"
}

ClickMode empty_click_mode() { return static_cast<ClickMode>(g_mode.load()); }
void set_empty_click_mode(ClickMode m) {
    const int v = static_cast<int>(m);
    if (g_mode.exchange(v) != v) log::info("[audio] empty gun: %s", mode_name(v));
    config::set("Reload", "EmptyClick", mode_name(v));
    if (g_wake) SetEvent(g_wake);
}
float click_volume() { return g_volume.load(); }
void set_click_volume(float v, bool save) {
    g_volume = clamp01(v);
    if (save) {
        char s[16];
        std::snprintf(s, sizeof(s), "%.2f", g_volume.load());
        config::set("Reload", "EmptyClickVolume", s);
    }
}

std::string command(const std::string& line) {
    std::istringstream in(line);
    std::string c, v;
    in >> c >> v;
    if (v == "click") {
        std::string side, fam;
        in >> side >> fam;
        const int si = fam == "revolver" ? 1 : fam == "rifle" ? 2 : fam == "shotgun" ? 3 : 0;
        request(click_pan(side == "left" ? 0 : 1), si);
    } else if (v == "mode") {  // the session only (the menu writes the user ini)
        std::string m;
        in >> m;
        g_mode = parse_mode(m);
        if (g_wake) SetEvent(g_wake);
    } else if (v == "volume") {
        float x = 0.6f;
        in >> x;
        g_volume = clamp01(x);
    } else if (v == "pan") {
        float x = 0.5f;
        in >> x;
        g_pan_max = clamp01(x);
    } else if (v == "reset") {
        g_lost = true;
        if (g_wake) SetEvent(g_wake);
    } else if (v == "fx" || v == "fxdump") {
        std::string nm, arg;
        in >> nm >> arg;
        int id = -1;
        for (int i = 0; i < kFx; ++i)
            if (nm == kFxName[i]) id = i;
        if (id < 0) return "ERROR usage: sound fx <whoosh|kick|stomp|punch|chop> [gain] | sound fxdump <name> <file.wav>";
        if (v == "fx") {
            const float g = arg.empty() ? 0.8f : static_cast<float>(std::atof(arg.c_str()));
            fx(static_cast<Fx>(id), g, 0.0f);
            return std::string("played the ") + kFxName[id] + (g_fx_ready.load() ? "" : " (not made yet)");
        }
        if (!g_fx_ready.load(std::memory_order_acquire)) return "ERROR the strike sounds are not made yet";
        FILE* f = nullptr;
        if (arg.empty() || fopen_s(&f, arg.c_str(), "wb") != 0 || !f) return "ERROR cannot write " + arg;
        const std::vector<int16_t>& pcm = g_fx[id].pcm;
        const uint32_t data = static_cast<uint32_t>(pcm.size() * 2), riff = 36 + data, fmt_len = 16;
        const uint16_t pcm_tag = WAVE_FORMAT_PCM;
        std::fwrite("RIFF", 1, 4, f);
        std::fwrite(&riff, 4, 1, f);
        std::fwrite("WAVEfmt ", 1, 8, f);
        std::fwrite(&fmt_len, 4, 1, f);
        std::fwrite(&pcm_tag, 2, 1, f);
        std::fwrite(&g_wf.nChannels, 2, 1, f);
        std::fwrite(&g_wf.nSamplesPerSec, 4, 1, f);
        std::fwrite(&g_wf.nAvgBytesPerSec, 4, 1, f);
        std::fwrite(&g_wf.nBlockAlign, 2, 1, f);
        std::fwrite(&g_wf.wBitsPerSample, 2, 1, f);
        std::fwrite("data", 1, 4, f);
        std::fwrite(&data, 4, 1, f);
        std::fwrite(pcm.data(), 2, pcm.size(), f);
        std::fclose(f);
        return "wrote " + arg;
    } else if (v == "dump") {
        std::string path;
        in >> path;
        if (!g_pcm_ready.load(std::memory_order_acquire)) return "ERROR the click is not made yet";
        FILE* f = nullptr;
        if (path.empty() || fopen_s(&f, path.c_str(), "wb") != 0 || !f) return "ERROR cannot write " + path;
        const uint32_t data = static_cast<uint32_t>(g_pcm.size() * 2), riff = 36 + data, fmt_len = 16;
        const uint16_t pcm_tag = WAVE_FORMAT_PCM;
        std::fwrite("RIFF", 1, 4, f);
        std::fwrite(&riff, 4, 1, f);
        std::fwrite("WAVEfmt ", 1, 8, f);
        std::fwrite(&fmt_len, 4, 1, f);
        std::fwrite(&pcm_tag, 2, 1, f);
        std::fwrite(&g_wf.nChannels, 2, 1, f);
        std::fwrite(&g_wf.nSamplesPerSec, 4, 1, f);
        std::fwrite(&g_wf.nAvgBytesPerSec, 4, 1, f);
        std::fwrite(&g_wf.nBlockAlign, 2, 1, f);
        std::fwrite(&g_wf.wBitsPerSample, 2, 1, f);
        std::fwrite("data", 1, 4, f);
        std::fwrite(&data, 4, 1, f);
        std::fwrite(g_pcm.data(), 2, g_pcm.size(), f);
        std::fclose(f);
        return "wrote " + path;
    }
    const char* fw = g_fail_what.load();
    std::string fams;
    if (g_pcm_ready.load(std::memory_order_acquire))
        for (int si = 1; si < kSounds; ++si) {
            char fb[120];
            std::snprintf(fb, sizeof(fb), " | %s: %s (played %llu)", kFamilyName[si],
                          g_override ? "EmptyClickWav's" : g_snd[si].from_wav ? g_snd[si].path.c_str() : "the default",
                          static_cast<unsigned long long>(g_family_played[si].load()));
            fams += fb;
        }
    char b[420];
    std::snprintf(b, sizeof(b),
                  "sound: mode %s, volume %.2f, pan %.2f, ready %d (%u channels, %u Hz), voices %d, requested %llu, played %llu, ended %llu, "
                  "dropped %llu, latency %u samples, glitches %u, click %s (%zu samples, %u Hz, %u ch)%s%s",
                  mode_name(g_mode.load()), g_volume.load(), g_pan_max.load(), g_ready.load() ? 1 : 0, g_channels.load(), g_out_rate.load(),
                  kVoices, static_cast<unsigned long long>(g_requested.load()), static_cast<unsigned long long>(g_played.load()),
                  static_cast<unsigned long long>(g_ended.load()), static_cast<unsigned long long>(g_dropped.load()), g_latency.load(),
                  g_glitches.load(), g_pcm_ready.load() ? (g_from_wav ? "from the WAV" : "synthesised") : "not made",
                  g_pcm_ready.load() ? g_pcm.size() / (g_wf.nChannels ? g_wf.nChannels : 1) : 0, g_pcm_ready.load() ? static_cast<unsigned>(g_wf.nSamplesPerSec) : 0u,
                  g_pcm_ready.load() ? static_cast<unsigned>(g_wf.nChannels) : 0u, fw ? ", failed: " : "", fw ? fw : "");
    return std::string(b) + fams;
}

}  // namespace rdrvr::audio
