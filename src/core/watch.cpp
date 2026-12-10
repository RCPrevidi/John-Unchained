#include "core/watch.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#include "core/api.h"
#include "core/audio.h"
#include "core/body.h"
#include "core/config.h"
#include "core/controllers.h"
#include "core/held_prop.h"
#include "core/log.h"

namespace rdrvr::watch {
namespace {

constexpr uint32_t kGetTimeOfDay = 0x4E1DE7A5;
constexpr uint32_t kGetHour = 0x2765C37E;
constexpr uint32_t kGetMinute = 0x1020BF6D;

constexpr int kChestBone = 4;
constexpr float kTwoPi = 6.28318530718f;

std::atomic<bool> g_on{true};
std::string g_model;
float g_off[3] = {-0.06f, -0.12f, 0.14f};
float g_pocket[3] = {-0.12f, -0.04f, 0.0f};
float g_reach = 0.08f;
float g_len = 0.90f;
float g_snap = 0.0f;
bool g_reel = true;
float g_reel_slack = 0.02f;
constexpr double kReelInMs = 250.0;
float g_pitch = 0.0029f;
float g_bow = 0.0345f;
float g_dial_z = 0.00228f;
float g_dial_r = 0.01982f;
float g_glass_h = 0.00393f;
constexpr float kHook = 0.00372f;
float g_swing = 1.0f;

std::mutex g_mu;
Draw g_ring[4]{};
int g_ring_n = 0, g_ring_head = 0;
bool g_draw_ok = false;

std::atomic<int> g_holder{-1};
std::atomic<int> g_holder_jh{-1};
std::mutex g_dmu;
float g_drawn[12] = {};
int g_drawn_joint = -1;
double g_drawn_ms = -1e12;
std::atomic<uint64_t> g_drawn_used{0}, g_est_used{0};
std::atomic<bool> g_near[2] = {false, false};
float g_centre[3] = {};
bool g_centre_ok = false;
float g_point[3] = {};
float g_right[3] = {1, 0, 0}, g_fwd[3] = {0, 0, -1};

int g_place_h = -1;
float g_place_from[3] = {};
float g_last_grab[2][3] = {};

float g_mid[3] = {}, g_mid_v[3] = {};
bool g_mid_ok = false;
double g_last_ms = 0.0;

float g_last_held[12] = {};
bool g_last_held_ok = false;
bool g_reelin_pending = false, g_reelin = false;
double g_reelin_ms = 0.0;
float g_reelin_rel[3] = {}, g_reelin_y[3] = {}, g_reelin_f[3] = {};

uint64_t g_req_tod = 0, g_req_h = 0, g_req_m = 0;
double g_req_ms = 0.0;
int g_tod = 0, g_got_h = -1, g_got_m = -1;
std::atomic<int> g_hour{-1}, g_minute{-1};
uint64_t g_clock_reads = 0;

std::atomic<uint64_t> g_takes{0}, g_puts{0}, g_snaps{0}, g_moves{0};

std::atomic<bool> g_summon{true};
std::atomic<uint64_t> g_summons{0};
std::atomic<bool> g_buttons{true};
float g_tick_gain = 0.5f;
constexpr double kClockHeldMs = 250.0, kClockMs = 1000.0;

std::atomic<bool> g_money_on{true};
constexpr int kStatsGlobal = 0xd346;
using GetGlobalPtrFn = uint64_t* (*)(int);
using GetGlobalBaseFn = uintptr_t (*)();
GetGlobalPtrFn g_get_global = nullptr;
GetGlobalBaseFn g_get_base = nullptr;
double g_money_try_ms = -1e12;
bool g_money_diag = false;
bool global_addr(int idx, uintptr_t* out) {
    if (g_get_global) {
        uint64_t* p = g_get_global(idx);
        *out = reinterpret_cast<uintptr_t>(p);
        return p != nullptr;
    }
    if (g_get_base) {
        const uintptr_t b = g_get_base();
        *out = b + static_cast<uintptr_t>(idx) * 8;
        return b != 0;
    }
    return false;
}
std::atomic<float> g_money{-1.0f};
float g_money_logged = -2.0f;
uint64_t g_money_reads = 0;

bool raw_read(uintptr_t a, void* out, size_t n) {
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(a), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void money_tick(double now) {
    if (!g_money_on.load(std::memory_order_relaxed)) {
        g_money.store(-1.0f, std::memory_order_relaxed);
        return;
    }
    if (!g_get_global && !g_get_base) {
        if (now - g_money_try_ms < 5000.0) return;
        g_money_try_ms = now;
        if (HMODULE m = GetModuleHandleW(L"ScriptHookRDR.dll"))
            g_get_global = reinterpret_cast<GetGlobalPtrFn>(GetProcAddress(m, "?getGlobalPtr@@YAPEA_KH@Z"));
        if (!g_get_global)
            if (HMODULE m = GetModuleHandleW(L"RedHook.dll"))
                g_get_base = reinterpret_cast<GetGlobalBaseFn>(GetProcAddress(m, "?GetGlobalPtr@@YA_KXZ"));
        if (g_get_global || g_get_base)
            log::info("[watch] the money window: the script globals from %s", g_get_global ? "ScriptHookRDR.dll's getGlobalPtr(i)" :
                                                                               "RedHook.dll's GetGlobalPtr() (base + i * 8)");
        else
            log::limited("watch.money.nohook", 3, "[watch] the money window: neither ScriptHookRDR.dll nor RedHook.dll's global export (yet): "
                                                  "no money shown");
        if (!g_get_global && !g_get_base) return;
    }
    uintptr_t size_a = 0, a = 0;
    uint64_t raw = 0, size = 0;
    if (!global_addr(kStatsGlobal, &size_a) || !global_addr(kStatsGlobal + 1, &a) || !raw_read(a, &raw, sizeof(raw)) ||
        !raw_read(size_a, &size, sizeof(size))) {
        g_money.store(-1.0f, std::memory_order_relaxed);
        return;
    }
    void* p = reinterpret_cast<void*>(a);
    float v = 0.0f;
    const uint32_t lo = static_cast<uint32_t>(raw);
    std::memcpy(&v, &lo, sizeof(v));
    const uint32_t sz = static_cast<uint32_t>(size);
    const bool ok = sz > 0 && sz < 4096 && std::isfinite(v) && v >= 0.0f && v < 1.0e8f;
    if (!ok && !g_money_diag && g_get_base && g_money_reads > 20) {
        g_money_diag = true;
        const uintptr_t b = g_get_base();
        uint32_t s4 = 0, m4 = 0;
        raw_read(b + kStatsGlobal * 4u, &s4, sizeof(s4));
        raw_read(b + (kStatsGlobal + 1) * 4u, &m4, sizeof(m4));
        float f4 = 0.0f;
        std::memcpy(&f4, &m4, sizeof(f4));
        log::info("[watch] the money: no value at the 8-byte stride (size slot 0x%016llx, money slot 0x%016llx); at 4 bytes: size %u, "
                  "money 0x%08x = %.2f (base %p)", static_cast<unsigned long long>(size), static_cast<unsigned long long>(raw), s4, m4, f4,
                  reinterpret_cast<void*>(b));
    }
    g_money.store(ok ? std::floor(v) : -1.0f, std::memory_order_relaxed);
    ++g_money_reads;
    if (ok && std::floor(v) != g_money_logged) {
        const bool first = g_money_logged < -1.5f;
        g_money_logged = std::floor(v);
        log::limited("watch.money", 30, "[watch] the money (stat 0, global 0x%x + 1 at %p, the array's size %llu): raw 0x%016llx = %.2f%s",
                     kStatsGlobal, static_cast<void*>(p), static_cast<unsigned long long>(size), static_cast<unsigned long long>(raw), v,
                     first ? " (the first read: compare with the pause menu's money; shown as cents)" : "");
    } else if (!ok && g_money_logged > -1.5f && g_money_reads % 60 == 1) {
        log::limited("watch.money.bad", 5, "[watch] the money: not a value now (raw 0x%016llx, size %llu): the window hidden",
                     static_cast<unsigned long long>(raw), static_cast<unsigned long long>(size));
    }
}

inline float dot3(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline float len3(const float* a) { return std::sqrt(dot3(a, a)); }
inline float dist3(const float* a, const float* b) {
    const float d[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    return len3(d);
}
inline void cross3(const float* a, const float* b, float* o) {
    o[0] = a[1] * b[2] - a[2] * b[1];
    o[1] = a[2] * b[0] - a[0] * b[2];
    o[2] = a[0] * b[1] - a[1] * b[0];
}
inline bool norm3(float* a) {
    const float l = len3(a);
    if (!(l > 1e-6f)) return false;
    for (int k = 0; k < 3; ++k) a[k] /= l;
    return true;
}

bool get3(const char* key, float out[3]) {
    const std::string s = config::get_string("Holsters", key, "");
    float v[3];
    if (s.empty() || sscanf_s(s.c_str(), "%f %f %f", &v[0], &v[1], &v[2]) != 3) return false;
    for (int k = 0; k < 3; ++k) out[k] = v[k];
    return true;
}

inline void quad(const float* a, const float* m, const float* b, float t, float* out) {
    const float u = 1.0f - t;
    for (int c = 0; c < 3; ++c) out[c] = u * u * a[c] + 2.0f * u * t * m[c] + t * t * b[c];
}
float quad_length(const float* a, const float* m, const float* b) {
    float p[3], q[3], L = 0.0f;
    std::memcpy(p, a, sizeof(p));
    for (int i = 1; i <= 16; ++i) {
        quad(a, m, b, i / 16.0f, q);
        L += dist3(p, q);
        std::memcpy(p, q, sizeof(p));
    }
    return L;
}
void sag_control(const float* a, const float* b, float L, float* m) {
    for (int c = 0; c < 3; ++c) m[c] = (a[c] + b[c]) * 0.5f;
    if (dist3(a, b) >= L) return;
    float lo = 0.0f, hi = L;
    for (int it = 0; it < 14; ++it) {
        const float s = 0.5f * (lo + hi);
        float t[3] = {m[0], m[1] - 2.0f * s, m[2]};
        if (quad_length(a, t, b) < L) lo = s;
        else hi = s;
    }
    m[1] -= 2.0f * lo;
}

bool make_pose(const float* Y0, const float* F, const float* centre, float* pose) {
    float Z[3] = {-F[0], -F[1], -F[2]}, Y[3], X[3];
    if (!norm3(Z)) return false;
    const float yz = dot3(Y0, Z);
    for (int k = 0; k < 3; ++k) Y[k] = Y0[k] - yz * Z[k];
    if (!norm3(Y)) return false;
    cross3(Y, Z, X);
    for (int k = 0; k < 3; ++k) {
        pose[k] = X[k];
        pose[3 + k] = Y[k];
        pose[6 + k] = Z[k];
        pose[9 + k] = centre[k] + Y[k] * g_bow + Z[k] * g_dial_z;
    }
    return true;
}

void clock_tick(double now) {
    RdrvrNativeResult r{};
    if (g_req_tod && api::wait_native(g_req_tod, &r, 0)) {
        g_req_tod = 0;
        g_tod = static_cast<int>(static_cast<uint32_t>(r.value));
        const uint64_t a[1] = {static_cast<uint64_t>(static_cast<uint32_t>(g_tod))};
        g_req_h = api::queue_native(kGetHour, a, 1);
        g_req_m = api::queue_native(kGetMinute, a, 1);
        g_got_h = g_got_m = -1;
    }
    if (g_req_h && api::wait_native(g_req_h, &r, 0)) {
        g_req_h = 0;
        g_got_h = static_cast<int>(static_cast<uint32_t>(r.value));
    }
    if (g_req_m && api::wait_native(g_req_m, &r, 0)) {
        g_req_m = 0;
        g_got_m = static_cast<int>(static_cast<uint32_t>(r.value));
    }
    if (!g_req_h && !g_req_m && g_got_h >= 0 && g_got_m >= 0) {
        const int h = g_got_h, m = g_got_m;
        g_got_h = g_got_m = -1;
        if (h < 24 && m < 60) {
            const int was = g_minute.load(std::memory_order_relaxed), wash = g_hour.load(std::memory_order_relaxed);
            g_hour.store(h, std::memory_order_relaxed);
            g_minute.store(m, std::memory_order_relaxed);
            ++g_clock_reads;
            if (wash < 0 || (h != wash && was >= 0))
                log::limited("watch.clock", 40, "[watch] the in-game clock: %02d:%02d (time of day %d, read %llu)", h, m, g_tod,
                             static_cast<unsigned long long>(g_clock_reads));
            const int th = g_holder.load(std::memory_order_relaxed);
            if (was >= 0 && m != was && th >= 0 && g_tick_gain > 0.0f) {
                audio::fx(audio::Fx::WatchTick, g_tick_gain, th ? 0.35f : -0.35f);
                log::limited("watch.tick", 6, "[watch] the minute changed (%02d:%02d -> %02d:%02d) with the watch in hand: a tick", wash, was, h, m);
            }
        } else {
            log::limited("watch.clockbad", 5, "[watch] the clock natives gave hour %d minute %d (time of day %d): not a time, ignored", h, m, g_tod);
        }
    }
    if (!g_req_tod && !g_req_h && !g_req_m && now - g_req_ms >= (g_holder.load(std::memory_order_relaxed) >= 0 ? kClockHeldMs : kClockMs)) {
        g_req_ms = now;
        g_req_tod = api::queue_native(kGetTimeOfDay, nullptr, 0);
    }
    if ((g_req_tod || g_req_h || g_req_m) && now - g_req_ms > 5000.0) {
        for (uint64_t id : {g_req_tod, g_req_h, g_req_m})
            if (id) api::cancel_op(id);
        g_req_tod = g_req_h = g_req_m = 0;
    }
    static double s_money_ms = -1e12;
    if (now - s_money_ms >= 1000.0) {
        s_money_ms = now;
        money_tick(now);
    }
}

void build_chain(const float* A, const float* B, float len, double now, Draw& d) {
    float m[3];
    sag_control(A, B, len, m);
    const float dt = static_cast<float>(std::clamp((now - g_last_ms) / 1000.0, 0.0, 0.05));
    if (g_swing > 0.0f && g_mid_ok && dt > 0.0f) {
        const float k = 60.0f * g_swing, c = 2.0f * std::sqrt(k) * 0.35f;
        for (int i = 0; i < 3; ++i) {
            const float a = k * (m[i] - g_mid[i]) - c * g_mid_v[i];
            g_mid_v[i] += a * dt;
            g_mid[i] += g_mid_v[i] * dt;
        }
        if (dist3(g_mid, m) > 0.25f) std::memcpy(g_mid, m, sizeof(g_mid));
    } else {
        std::memcpy(g_mid, m, sizeof(g_mid));
        g_mid_v[0] = g_mid_v[1] = g_mid_v[2] = 0.0f;
    }
    g_mid_ok = true;
    constexpr int kS = 48;
    float P[kS + 1][3], S[kS + 1];
    S[0] = 0.0f;
    quad(A, g_mid, B, 0.0f, P[0]);
    for (int i = 1; i <= kS; ++i) {
        quad(A, g_mid, B, static_cast<float>(i) / kS, P[i]);
        S[i] = S[i - 1] + dist3(P[i], P[i - 1]);
    }
    const float arc = S[kS];
    int n = static_cast<int>(std::lround(std::max(len, arc) / std::max(0.002f, g_pitch)));
    n = std::clamp(n, 2, kMaxLinks);
    const float step = arc / n;
    d.links = 0;
    int j = 0;
    for (int i = 0; i < n; ++i) {
        const float s = (i + 0.5f) * step;
        while (j < kS - 1 && S[j + 1] < s) ++j;
        const float seg = std::max(1e-6f, S[j + 1] - S[j]), t = (s - S[j]) / seg;
        float X[3] = {P[j + 1][0] - P[j][0], P[j + 1][1] - P[j][1], P[j + 1][2] - P[j][2]};
        if (!norm3(X)) continue;
        float up[3] = {0.0f, 1.0f, 0.0f};
        if (std::fabs(X[1]) > 0.95f) {
            up[1] = 0.0f;
            up[2] = 1.0f;
        }
        float Z[3], Y[3];
        cross3(X, up, Z);
        if (!norm3(Z)) continue;
        cross3(Z, X, Y);
        float* L = d.link[d.links];
        if (i & 1) {
            for (int k = 0; k < 3; ++k) {
                const float y = Y[k];
                Y[k] = Z[k];
                Z[k] = -y;
            }
        }
        for (int k = 0; k < 3; ++k) {
            L[k] = X[k];
            L[3 + k] = Y[k];
            L[6 + k] = Z[k];
            L[9 + k] = P[j][k] + (P[j + 1][k] - P[j][k]) * t;
        }
        ++d.links;
    }
    d.link_pitch = g_pitch;
}

void put_back(const char* why, bool reel_in = true) {
    const int h = g_holder.exchange(-1);
    g_holder_jh.store(-1);
    if (h >= 0) {
        g_reelin_pending = reel_in && g_reel && g_last_held_ok;
        g_last_held_ok = false;
        g_puts.fetch_add(1, std::memory_order_relaxed);
        controllers::pulse(h, 0.25f, 15);
        log::info("[watch] the watch back in the pocket (the %s hand: %s)", h ? "right" : "left", why);
    }
}

}

void init() {
    g_on = config::get_bool("Holsters", "PocketWatch", true);
    g_model = config::get_string("Holsters", "WatchModel", "p_test_cube01x");
    get3("WatchOffset", g_off);
    get3("WatchPocket", g_pocket);
    g_reach = std::clamp(config::get_float("Holsters", "WatchReach", g_reach), 0.03f, 0.25f);
    g_len = std::clamp(config::get_float("Holsters", "WatchChainLength", g_len), 0.08f, 1.2f);
    g_snap = std::clamp(config::get_float("Holsters", "WatchChainSnap", g_snap), 0.0f, 5.0f);
    g_reel = config::get_bool("Holsters", "WatchChainReel", g_reel);
    g_reel_slack = std::clamp(config::get_float("Holsters", "WatchReelSlack", g_reel_slack), 0.0f, 0.5f);
    g_pitch = std::clamp(config::get_float("Holsters", "WatchLinkPitch", g_pitch), 0.002f, 0.05f);
    g_bow = std::clamp(config::get_float("Holsters", "WatchBowToCentre", g_bow), 0.0f, 0.1f);
    float dial[3] = {g_dial_z, g_dial_r, g_glass_h};
    if (get3("WatchDial", dial)) {
        g_dial_z = std::clamp(dial[0], -0.03f, 0.03f);
        g_dial_r = std::clamp(dial[1], 0.005f, 0.05f);
        g_glass_h = std::clamp(dial[2], 0.0f, 0.02f);
    }
    g_swing = std::clamp(config::get_float("Holsters", "WatchChainSwing", g_swing), 0.0f, 4.0f);
    g_summon = config::get_bool("Holsters", "WatchSummon", true);
    g_money_on = config::get_bool("Holsters", "WatchMoney", true);
    g_buttons = config::get_bool("Holsters", "WatchButtons", true);
    g_tick_gain = std::clamp(config::get_float("Holsters", "WatchTickVolume", g_tick_gain), 0.0f, 1.0f);
    audio::set_watch_fx_enabled(g_on.load() && g_tick_gain > 0.0f);
    log::info("[watch] WatchSummon %d (a palm-up grip with no weapon in either hand brings the watch to that hand; the let-go reels it "
              "back), WatchMoney %d (John's money in a window on the dial), WatchButtons %d (held: A / X the map, B / Y the satchel)",
              g_summon.load() ? 1 : 0, g_money_on.load() ? 1 : 0, g_buttons.load() ? 1 : 0);
    log::info("[watch] PocketWatch %d: model '%s', point (%.3f %.3f %.3f) from the chest, pocket (%.3f %.3f %.3f), reach %.2f m, "
              "chain %.2f m (%s, links %.1f mm, back to the pocket past %.1fx (0 never), swing %.1f), dial r %.1f mm",
              g_on.load() ? 1 : 0, g_model.c_str(), g_off[0], g_off[1], g_off[2], g_pocket[0], g_pocket[1], g_pocket[2], g_reach, g_len,
              g_reel ? "on a spring reel" : "all of it out", g_pitch * 1000.0f, g_snap, g_swing, g_dial_r * 1000.0f);
    if (g_reel) log::info("[watch] the reel: out only as far as the hand, %.0f %% slack (+1.5 cm near the pocket); a let-go pulls it "
                          "back in %.0f ms", g_reel_slack * 100.0f, kReelInMs);
}

bool enabled() { return g_on.load(std::memory_order_relaxed); }

void set_enabled(bool on, bool save) {
    if (g_on.exchange(on) != on) log::info("[watch] the pocket watch: %s", on ? "on" : "off");
    if (save) config::set("Holsters", "PocketWatch", on ? "1" : "0");
}

void frame(const body::BodyPoints* bp, const float right[3], const float fwd[3], const float gb[2][3]) {
    const double now = log::now_ms();
    if (!bp || !g_on.load(std::memory_order_relaxed) || !bp->bone_ok[kChestBone]) {
        if (g_holder.load() >= 0) put_back(!bp ? "out of first person" : !g_on.load() ? "PocketWatch off" : "no chest", false);
        g_reelin_pending = g_reelin = false;
        g_last_held_ok = false;
        g_place_h = -1;
        g_near[0] = g_near[1] = false;
        g_centre_ok = false;
        g_mid_ok = false;
        held_prop::want(kSlot, nullptr, nullptr);
        std::lock_guard lock(g_mu);
        g_draw_ok = false;
        g_ring_n = 0;
        return;
    }
    clock_tick(now);
    const float up[3] = {0.0f, 1.0f, 0.0f};
    std::memcpy(g_right, right, sizeof(g_right));
    std::memcpy(g_fwd, fwd, sizeof(g_fwd));
    for (int j = 0; j < 2; ++j) std::memcpy(g_last_grab[j], gb[j], sizeof(g_last_grab[j]));
    const float* C = bp->bone[kChestBone];
    for (int k = 0; k < 3; ++k) {
        g_point[k] = C[k] + right[k] * g_off[0] + up[k] * g_off[1] + fwd[k] * g_off[2];
        g_centre[k] = g_point[k] + right[k] * g_pocket[0] + up[k] * g_pocket[1] + fwd[k] * g_pocket[2];
    }
    g_centre_ok = true;
    for (int h = 0; h < 2; ++h) {
        const int jh = bp->ctrl[0] == h ? 0 : 1;
        g_near[h] = g_holder.load() < 0 && bp->hand_ok[jh] && dist3(gb[jh], g_centre) <= g_reach;
    }
    Draw d{};
    const int h = g_holder.load();
    const int hj = g_holder_jh.load();
    bool ok = false;
    if (h >= 0 && hj >= 0 && bp->hand_ok[hj]) {
        {
            std::lock_guard lock(g_dmu);
            if (g_drawn_joint == hj && now - g_drawn_ms < 100.0) {
                std::memcpy(d.pose, g_drawn, sizeof(d.pose));
                ok = true;
            }
        }
        if (ok) {
            g_drawn_used.fetch_add(1, std::memory_order_relaxed);
        } else {
            const float* R = bp->target_rot[hj];
            const float bt[3] = {0.0f, 0.174f, -0.985f};
            float Y0[3], F[3] = {R[1], R[4], R[7]}, c[3];
            for (int k = 0; k < 3; ++k) Y0[k] = R[k * 3] * bt[0] + R[k * 3 + 1] * bt[1] + R[k * 3 + 2] * bt[2];
            for (int k = 0; k < 3; ++k) c[k] = gb[hj][k] + F[k] * 0.02f;
            ok = make_pose(Y0, F, c, d.pose);
            g_est_used.fetch_add(1, std::memory_order_relaxed);
        }
        d.anchored = false;
        if (ok) {
            std::memcpy(g_last_held, d.pose, sizeof(g_last_held));
            g_last_held_ok = true;
            g_reelin_pending = g_reelin = false;
        }
        if (ok && g_snap > 0.0f && dist3(d.pose + 9, g_point) > g_len * g_snap) {
            g_snaps.fetch_add(1, std::memory_order_relaxed);
            put_back("pulled past the chain's length");
            ok = false;
        }
    }
    bool reeling = false;
    if (!ok && g_holder.load() < 0) {
        if (g_reelin_pending) {
            const float* P = g_last_held;
            for (int k = 0; k < 3; ++k) {
                g_reelin_y[k] = P[3 + k];
                g_reelin_f[k] = -P[6 + k];
                g_reelin_rel[k] = P[9 + k] - P[3 + k] * g_bow - P[6 + k] * g_dial_z - g_centre[k];
            }
            g_reelin_pending = false;
            g_reelin = true;
            g_reelin_ms = now;
        }
        if (g_reelin) {
            const float t = static_cast<float>(std::clamp((now - g_reelin_ms) / kReelInMs, 0.0, 1.0)), s = t * t;
            if (t < 1.0f) {
                float Y0[3], F[3], c[3];
                for (int k = 0; k < 3; ++k) {
                    Y0[k] = g_reelin_y[k] + (up[k] - g_reelin_y[k]) * s;
                    F[k] = g_reelin_f[k] + (fwd[k] - g_reelin_f[k]) * s;
                    c[k] = g_centre[k] + g_reelin_rel[k] * (1.0f - s);
                }
                reeling = make_pose(Y0, F, c, d.pose);
            }
            if (!reeling) g_reelin = false;
        }
        ok = reeling || make_pose(up, fwd, g_centre, d.pose);
        const float* anc = bp->bone_ok[body::kPelvisPoint] ? bp->bone[body::kPelvisPoint] : bp->root;
        d.anchored = true;
        std::memcpy(d.anchor, anc, sizeof(d.anchor));
    }
    if (!ok) {
        held_prop::want(kSlot, nullptr, nullptr);
        std::lock_guard lock(g_mu);
        g_draw_ok = false;
        g_ring_n = 0;
        g_last_ms = now;
        return;
    }
    for (int k = 0; k < 3; ++k) {
        d.dial_n[k] = -d.pose[6 + k];
        d.dial_up[k] = d.pose[3 + k];
        d.dial_c[k] = d.pose[9 + k] - d.pose[3 + k] * g_bow - d.pose[6 + k] * g_dial_z;
    }
    d.dial_r = g_dial_r;
    d.glass_h = g_glass_h;
    const int hh = g_hour.load(std::memory_order_relaxed), mm = g_minute.load(std::memory_order_relaxed);
    d.clock_ok = hh >= 0 && mm >= 0;
    const int H = d.clock_ok ? hh : 10, M = d.clock_ok ? mm : 10;
    d.hour_turns = ((H % 12) + M / 60.0f) / 12.0f;
    d.min_turns = M / 60.0f;
    d.money = g_money.load(std::memory_order_relaxed);
    float hook[3];
    for (int k = 0; k < 3; ++k) hook[k] = d.pose[9 + k] + d.pose[3 + k] * kHook;
    const float span = dist3(g_point, hook);
    float len = g_len;
    if (d.anchored && !reeling) len = std::min(g_len, span * 1.3f + 0.02f);
    else if (g_reel) len = std::min(g_len, std::max(span * (1.0f + g_reel_slack), span + 0.015f));
    build_chain(g_point, hook, len, now, d);
    {
        float X[3] = {0.0f, -1.0f, 0.0f}, Y[3] = {right[0], right[1], right[2]}, Z[3];
        if (d.links > 0) std::memcpy(X, d.link[0], sizeof(X));
        const float xy = dot3(X, Y);
        for (int k = 0; k < 3; ++k) X[k] -= xy * Y[k];
        if (!norm3(X)) X[0] = 0.0f, X[1] = -1.0f, X[2] = 0.0f;
        cross3(X, Y, Z);
        for (int k = 0; k < 3; ++k) {
            d.tbar[k] = X[k];
            d.tbar[3 + k] = Y[k];
            d.tbar[6 + k] = Z[k];
            d.tbar[9 + k] = g_point[k];
        }
    }
    d.ms = now;
    d.frame = bp->frame;
    g_last_ms = now;
    held_prop::want(kSlot, g_model.empty() ? nullptr : g_model.c_str(), g_model.empty() ? nullptr : d.pose,
                    d.anchored ? d.anchor : nullptr);
    std::lock_guard lock(g_mu);
    if (g_ring_n > 0 && g_ring[g_ring_head].frame == d.frame) {
        g_ring[g_ring_head] = d;
    } else {
        g_ring_head = (g_ring_head + 1) & 3;
        g_ring[g_ring_head] = d;
        g_ring_n = std::min(g_ring_n + 1, 4);
    }
    g_draw_ok = true;
}

bool in_reach(int h) { return h >= 0 && h < 2 && g_near[h].load(std::memory_order_relaxed); }

bool take(int h, int jh, bool hand_free, float zone_d) {
    if (h < 0 || h > 1 || jh < 0 || jh > 1 || !g_on.load() || !hand_free || !in_reach(h) || g_holder.load() >= 0) return false;
    if (zone_d < dist3(g_last_grab[jh], g_centre)) return false;
    g_holder_jh.store(jh);
    g_holder = h;
    g_mid_ok = false;
    g_takes.fetch_add(1, std::memory_order_relaxed);
    controllers::pulse(h, 0.35f, 20);
    log::info("[watch] the %s hand took the watch out of the pocket (%llu)", h ? "right" : "left",
              static_cast<unsigned long long>(g_takes.load()));
    return true;
}

bool summon_enabled() { return g_on.load(std::memory_order_relaxed) && g_summon.load(std::memory_order_relaxed); }
bool buttons_enabled() { return g_on.load(std::memory_order_relaxed) && g_buttons.load(std::memory_order_relaxed); }

bool summon(int h, int jh) {
    if (h < 0 || h > 1 || jh < 0 || jh > 1 || !summon_enabled() || !g_centre_ok || g_holder.load() >= 0 || g_place_h >= 0) return false;
    const float d = dist3(g_last_grab[jh], g_centre);
    g_holder_jh.store(jh);
    g_holder = h;
    g_mid_ok = false;
    g_reelin_pending = g_reelin = false;
    g_takes.fetch_add(1, std::memory_order_relaxed);
    g_summons.fetch_add(1, std::memory_order_relaxed);
    controllers::pulse(h, 0.35f, 20);
    log::info("[watch] the %s hand's palm-up grip brought the watch out of the pocket (%.2f m from it; WatchSummon, %llu)", h ? "right" : "left",
              d, static_cast<unsigned long long>(g_summons.load()));
    return true;
}

bool held(int h) { return h >= 0 && g_holder.load(std::memory_order_relaxed) == h; }
int holder() { return g_holder.load(std::memory_order_relaxed); }
int holder_joint() { return g_holder.load(std::memory_order_relaxed) >= 0 ? g_holder_jh.load(std::memory_order_relaxed) : -1; }

void set_drawn_pose(int joint, const float pose[12]) {
    if (joint < 0 || joint > 1 || !pose) return;
    for (int k = 0; k < 12; ++k)
        if (!std::isfinite(pose[k])) return;
    std::lock_guard lock(g_dmu);
    std::memcpy(g_drawn, pose, sizeof(g_drawn));
    g_drawn_joint = joint;
    g_drawn_ms = log::now_ms();
}

void release(int h) {
    if (held(h)) put_back("let go");
}

bool place_press(int h, const float grab[3]) {
    if (h < 0 || h > 1 || !g_on.load() || !g_centre_ok || g_place_h >= 0 || dist3(grab, g_centre) > g_reach) return false;
    g_place_h = h;
    std::memcpy(g_place_from, grab, sizeof(g_place_from));
    controllers::pulse(h, 0.3f, 15);
    log::info("[watch] placing the watch's point by hand (the %s hand)", h ? "right" : "left");
    return true;
}

bool placing(int h) { return h >= 0 && g_place_h == h; }

void place_move(int h, const float grab[3]) {
    if (!placing(h)) return;
    const float d[3] = {grab[0] - g_place_from[0], grab[1] - g_place_from[1], grab[2] - g_place_from[2]};
    g_off[0] = std::clamp(g_off[0] + dot3(d, g_right), -0.6f, 0.6f);
    g_off[1] = std::clamp(g_off[1] + d[1], -0.8f, 0.4f);
    g_off[2] = std::clamp(g_off[2] + dot3(d, g_fwd), -0.4f, 0.5f);
    std::memcpy(g_place_from, grab, sizeof(g_place_from));
}

void place_release(int h) {
    if (!placing(h)) return;
    g_place_h = -1;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.3f %.3f %.3f", g_off[0], g_off[1], g_off[2]);
    config::set("Holsters", "WatchOffset", buf);
    g_moves.fetch_add(1, std::memory_order_relaxed);
    controllers::pulse(h, 0.3f, 15);
    log::info("[watch] the watch's point placed: (%s) from the chest (torso right, up, forward), saved", buf);
}

bool draw_data(Draw* out, uint64_t frame) {
    std::lock_guard lock(g_mu);
    if (!g_draw_ok || g_ring_n == 0 || log::now_ms() - g_ring[g_ring_head].ms > 250.0) return false;
    int pick = g_ring_head;
    for (int i = 0; i < g_ring_n; ++i) {
        const int j = (g_ring_head - i) & 3;
        if (g_ring[j].frame <= frame) {
            pick = j;
            break;
        }
    }
    if (out) *out = g_ring[pick];
    return true;
}

bool drawing() { return draw_data(nullptr, ~0ull); }

std::string status() {
    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "watch: %s, holder %d, clock %02d:%02d (%llu reads), takes %llu (summoned %llu), puts %llu, snaps %llu, placed %llu, held "
                  "frames drawn %llu / estimated %llu, money %.0f (%llu reads, the globals %s)",
                  g_on.load() ? "on" : "off", g_holder.load(), g_hour.load(), g_minute.load(),
                  static_cast<unsigned long long>(g_clock_reads), static_cast<unsigned long long>(g_takes.load()),
                  static_cast<unsigned long long>(g_summons.load()), static_cast<unsigned long long>(g_puts.load()),
                  static_cast<unsigned long long>(g_snaps.load()), static_cast<unsigned long long>(g_moves.load()),
                  static_cast<unsigned long long>(g_drawn_used.load()), static_cast<unsigned long long>(g_est_used.load()),
                  g_money.load(), static_cast<unsigned long long>(g_money_reads),
                  g_get_global ? "ScriptHookRDR" : g_get_base ? "RedHook" : "not found");
    return buf;
}

}
