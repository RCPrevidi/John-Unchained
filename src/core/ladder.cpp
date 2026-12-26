#include "core/ladder.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "core/anchors.h"
#include "core/config.h"
#include "core/locate.h"
#include "core/log.h"

namespace rdrvr::ladder {
namespace {

bool raw(uintptr_t a, void* out, size_t n) {
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(a), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
template <class T>
bool rd(uintptr_t a, T* out) {
    return a && raw(a, out, sizeof(T));
}

using locate::What;
const uint8_t kNearestHead[] = {0x48, 0x89, 0x4c, 0x24, 0x08, 0x53, 0x55, 0x57, 0x48, 0x81, 0xec, 0x90, 0x00, 0x00, 0x00, 0x48};
const uint8_t kEvalHead[] = {0x4c, 0x89, 0x74, 0x24, 0x20, 0x41, 0x57, 0x48, 0x83, 0xec, 0x50, 0x0f, 0x57, 0xc0, 0x0f, 0x29};
const uint8_t kNormalHead[] = {0x48, 0x8b, 0xc4, 0x48, 0x89, 0x58, 0x08, 0x48, 0x89, 0x70, 0x10, 0x48, 0x89, 0x78, 0x18, 0x4c};

struct NearestOut {
    uintptr_t curve = 0;
    float t = 0.0f;
    float d2 = FLT_MAX;
    int32_t kind = 0;
    int32_t pad = 0;
};
static_assert(sizeof(NearestOut) == 24);
using Nearest_t = void(__fastcall*)(uintptr_t, uintptr_t, const float*, NearestOut*, uint8_t, uintptr_t, uintptr_t, uint8_t, uint8_t);
using Eval_t = void*(__fastcall*)(uintptr_t, float*, float);
using Normal_t = float*(__fastcall*)(uintptr_t, float*, uintptr_t);
Nearest_t f_nearest = nullptr;
Eval_t f_eval = nullptr;
Normal_t f_normal = nullptr;

bool call_nearest(uintptr_t owner, uintptr_t root, const float* sphere, NearestOut* out) {
    __try {
        f_nearest(owner, root, sphere, out, 0, 0, 0, 1, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool call_eval(uintptr_t curve, float t, float out[4]) {
    __try {
        f_eval(curve, out, t);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool call_normal(uintptr_t mover, uintptr_t curve, float out[4]) {
    __try {
        f_normal(mover, out, curve);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

constexpr float kLook = 2.5f;
constexpr float kForget = 4.0f;
constexpr float kSide = 0.38f;
constexpr float kDepth = 0.30f;
constexpr float kSideHold = 0.20f;
constexpr int kMaxLists = 256, kMaxCurves = 512;

struct Ladder {
    bool ok = false;
    float lo[3] = {}, hi[3] = {};
    float up[3] = {};
    float len = 0.0f;
    bool from_top = false;
    float spacing = 0.4f;
    bool n_ok = false;
    float n[3] = {};
    double ms = 0.0;
};

std::atomic<bool> g_on{false};
std::mutex g_mx;
Ladder g_ladder;
bool g_broken = false;
double g_tick_ms = -1e12;
std::atomic<uint64_t> g_ticks{0}, g_found{0}, g_at{0};
std::atomic<float> g_tick_us_max{0.0f};

float dot(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
float dist2_to(const float p[3], const float a[3], const float b[3]) {
    float d[3], v[3];
    for (int k = 0; k < 3; ++k) d[k] = b[k] - a[k], v[k] = p[k] - a[k];
    const float l2 = dot(d, d);
    const float t = l2 > 1e-6f ? std::fmin(1.0f, std::fmax(0.0f, dot(v, d) / l2)) : 0.0f;
    for (int k = 0; k < 3; ++k) v[k] -= d[k] * t;
    return dot(v, v);
}
bool ends_of(uintptr_t curve, float a[3], float b[3]) {
    alignas(16) float p[4] = {}, q[4] = {};
    if (!call_eval(curve, 0.0f, p) || !call_eval(curve, 1.0f, q)) {
        g_broken = true;
        return false;
    }
    for (int k = 0; k < 3; ++k) {
        if (!std::isfinite(p[k]) || !std::isfinite(q[k])) return false;
        a[k] = p[k], b[k] = q[k];
    }
    return true;
}
uintptr_t nearest(const float pos[3], float a[3], float b[3]) {
    uintptr_t world = 0, root = 0, list = 0, best = 0;
    if (!rd(locate::addr(What::World), &world) || !world) return 0;
    float best_d2 = kLook * kLook;
    uint32_t flags = 0;
    if (rd(world + 0x1c794, &flags) && (flags & 0x30000020u) == 0x30000000u && rd(world + 0x1c788, &root) && root) {
        alignas(16) const float sphere[4] = {pos[0], pos[1], pos[2], kLook};
        alignas(16) NearestOut out;
        if (!call_nearest(world + 8, root, sphere, &out)) {
            g_broken = true;
            return 0;
        }
        float p[3], q[3];
        if (out.curve && ends_of(out.curve, p, q)) {
            const float d2 = dist2_to(pos, p, q);
            if (d2 < best_d2) {
                best = out.curve, best_d2 = d2;
                std::memcpy(a, p, sizeof(p)), std::memcpy(b, q, sizeof(q));
            }
        }
    }
    rd(world + 0x1d8b8, &list);
    for (int i = 0; list && i < kMaxLists && !g_broken; ++i) {
        uintptr_t curves = 0, next = 0;
        uint16_t count = 0;
        if (!rd(list + 0x20, &curves) || !rd(list + 0x28, &count) || !rd(list + 0x30, &next)) break;
        for (int j = 0; curves && j < count && j < kMaxCurves; ++j) {
            const uintptr_t c = curves + static_cast<uintptr_t>(j) * 0x80;
            uint8_t live = 0;
            float box[8];
            if (!rd(c + 0x69, &live) || !live || !raw(c + 0x40, box, sizeof(box))) continue;
            float d2 = 0.0f;
            for (int k = 0; k < 3; ++k) {
                const float m = 0.5f * (box[k] + box[4 + k]) - pos[k];
                d2 += m * m;
            }
            const float r = box[3] + kLook;
            if (!(d2 <= r * r)) continue;
            float p[3], q[3];
            if (!ends_of(c, p, q)) continue;
            const float e2 = dist2_to(pos, p, q);
            if (e2 < best_d2) {
                best = c, best_d2 = e2;
                std::memcpy(a, p, sizeof(p)), std::memcpy(b, q, sizeof(q));
            }
        }
        list = next;
    }
    return best;
}
bool head_is(What w, const uint8_t* want, size_t n) {
    uint8_t h[16] = {};
    return n <= sizeof(h) && locate::rva(w) && raw(locate::addr(w), h, n) && std::memcmp(h, want, n) == 0;
}

}

void install() {
    if (!config::get_bool("Controls", "HandLadders", true) || !config::get_bool("Controls", "Climb", true)) {
        log::info("[ladder] [Controls] HandLadders 0 (or Climb 0): off");
        return;
    }
    if (!head_is(What::LadderNearest, kNearestHead, sizeof(kNearestHead)) || !head_is(What::CurveEval, kEvalHead, sizeof(kEvalHead)) ||
        !head_is(What::LadderNormal, kNormalHead, sizeof(kNormalHead)) || !locate::rva(What::World) || !locate::rva(What::LadderLists)) {
        log::warn("[ladder] [Controls] HandLadders: not the known code: off (ladders are climbed by the climb's rays)");
        return;
    }
    f_nearest = reinterpret_cast<Nearest_t>(locate::addr(What::LadderNearest));
    f_eval = reinterpret_cast<Eval_t>(locate::addr(What::CurveEval));
    f_normal = reinterpret_cast<Normal_t>(locate::addr(What::LadderNormal));
    g_on = true;
    log::info("[ladder] [Controls] HandLadders 1: an empty hand's grip at a ladder holds its nearest rung");
}

void tick(uintptr_t mover, double now) {
    if (!g_on.load(std::memory_order_relaxed) || g_broken || !mover || now - g_tick_ms < 100.0) return;
    g_tick_ms = now;
    float pos[3];
    if (!raw(mover + 0x70, pos, sizeof(pos)) || !std::isfinite(pos[0] + pos[1] + pos[2])) return;
    LARGE_INTEGER t0, t1, fq;
    QueryPerformanceCounter(&t0);
    Ladder was;
    {
        std::lock_guard lock(g_mx);
        was = g_ladder;
    }
    float a[3], b[3];
    const uintptr_t curve = nearest(pos, a, b);
    Ladder l;
    if (curve) {
        l.from_top = a[1] > b[1];
        std::memcpy(l.lo, l.from_top ? b : a, sizeof(l.lo));
        std::memcpy(l.hi, l.from_top ? a : b, sizeof(l.hi));
        for (int k = 0; k < 3; ++k) l.up[k] = l.hi[k] - l.lo[k];
        l.len = std::sqrt(dot(l.up, l.up));
        l.ok = l.len > 0.5f && l.up[1] > 0.7f * l.len;
    }
    if (l.ok) {
        for (float& u : l.up) u /= l.len;
        float sp = 0.0f;
        if (rd(locate::addr(What::RungSpacing), &sp) && sp > 0.1f && sp < 1.0f) l.spacing = sp;
        l.ms = now;
        const bool same = was.ok && std::fabs(was.lo[0] - l.lo[0]) + std::fabs(was.lo[1] - l.lo[1]) + std::fabs(was.lo[2] - l.lo[2]) < 0.05f;
        if (same && was.n_ok) {
            l.n_ok = true;
            std::memcpy(l.n, was.n, sizeof(l.n));
        } else if (pos[1] < l.hi[1] - 0.5f) {
            alignas(16) float n[4] = {};
            if (!call_normal(mover, curve, n)) g_broken = true;
            const float h = std::sqrt(n[0] * n[0] + n[2] * n[2]);
            if (!g_broken && std::isfinite(h) && h > 0.5f) {
                const float s = (n[0] * (pos[0] - l.lo[0]) + n[2] * (pos[2] - l.lo[2]) >= 0.0f ? 1.0f : -1.0f) / h;
                l.n[0] = n[0] * s, l.n[1] = 0.0f, l.n[2] = n[2] * s;
                l.n_ok = true;
            }
        }
        if (!same || l.n_ok != was.n_ok) {
            const uint64_t n = same ? g_found.load() : g_found.fetch_add(1, std::memory_order_relaxed) + 1;
            if (n <= 60)
                log::info("[ladder] a ladder near John: foot (%.2f %.2f %.2f), %.2f m high, rungs %.2f m apart%s, face %s (%.2f %.2f)", l.lo[0], l.lo[1],
                          l.lo[2], l.len, l.spacing, l.from_top ? " counted from its top" : "", l.n_ok ? "known" : "not known yet", l.n[0], l.n[2]);
        }
    }
    if (g_broken) {
        l.ok = false;
        log::warn("[ladder] a game call faulted: off for this session (ladders are climbed by the climb's rays)");
    } else if (!l.ok && was.ok && dist2_to(pos, was.lo, was.hi) < kForget * kForget) {
        l = was;
    }
    {
        std::lock_guard lock(g_mx);
        g_ladder = l;
    }
    g_ticks.fetch_add(1, std::memory_order_relaxed);
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&fq);
    const float us = static_cast<float>(1e6 * static_cast<double>(t1.QuadPart - t0.QuadPart) / static_cast<double>(fq.QuadPart));
    if (us > g_tick_us_max.load(std::memory_order_relaxed)) {
        g_tick_us_max.store(us, std::memory_order_relaxed);
        if (us > 1000.0f) log::warn("[ladder] a look for ladders took %.0f us", us);
    }
}

bool at(const float palm[3], const float eye[3], Rung* out) {
    if (!g_on.load(std::memory_order_relaxed) || !out) return false;
    Ladder l;
    {
        std::lock_guard lock(g_mx);
        l = g_ladder;
    }
    if (!l.ok) return false;
    float v[3];
    for (int k = 0; k < 3; ++k) v[k] = palm[k] - l.lo[k];
    const float s = dot(v, l.up);
    const int count = static_cast<int>(std::floor(l.len / l.spacing - 0.5f)) + 1;
    if (count < 1) return false;
    const float first = l.from_top ? l.len - (static_cast<float>(count) - 0.5f) * l.spacing : 0.5f * l.spacing;
    const float last = first + static_cast<float>(count - 1) * l.spacing;
    if (s < first - 0.25f || s > last + 0.25f) return false;
    const int i = std::min(count - 1, std::max(0, static_cast<int>(std::lround((s - first) / l.spacing))));
    float n[3] = {l.n[0], 0.0f, l.n[2]};
    if (!l.n_ok) {
        n[0] = eye[0] - (l.lo[0] + l.up[0] * s), n[2] = eye[2] - (l.lo[2] + l.up[2] * s);
        const float h = std::sqrt(n[0] * n[0] + n[2] * n[2]);
        if (h < 0.05f) return false;
        n[0] /= h, n[2] /= h;
    }
    const float side[3] = {n[2], 0.0f, -n[0]};
    float d[3];
    for (int k = 0; k < 3; ++k) d[k] = v[k] - l.up[k] * s;
    const float across = dot(d, side), depth = dot(d, n);
    if (std::fabs(across) > kSide || std::fabs(depth) > kDepth) return false;
    const float x = std::fmin(kSideHold, std::fmax(-kSideHold, across)), sr = first + static_cast<float>(i) * l.spacing;
    for (int k = 0; k < 3; ++k) {
        out->point[k] = l.lo[k] + l.up[k] * sr + side[k] * x;
        out->n[k] = n[k];
        out->axis[k] = side[k];
    }
    out->index = i;
    out->count = count;
    g_at.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool beside(const float palm[3]) {
    if (!g_on.load(std::memory_order_relaxed)) return false;
    Ladder l;
    {
        std::lock_guard lock(g_mx);
        l = g_ladder;
    }
    if (!l.ok) return false;
    float v[3];
    for (int k = 0; k < 3; ++k) v[k] = palm[k] - l.lo[k];
    const float s = dot(v, l.up);
    for (int k = 0; k < 3; ++k) v[k] -= l.up[k] * s;
    return s > -0.1f && s < l.len + 0.6f && dot(v, v) < 0.55f * 0.55f;
}

std::string status() {
    Ladder l;
    {
        std::lock_guard lock(g_mx);
        l = g_ladder;
    }
    char b[320];
    std::snprintf(b, sizeof(b), "ladder %d (looks %llu, slowest %.0f us, ladders met %llu; now %s foot %.2f %.2f %.2f, %.2f m, face %d %.2f %.2f)", g_on.load() ? 1 : 0,
                  static_cast<unsigned long long>(g_ticks.load()), g_tick_us_max.load(), static_cast<unsigned long long>(g_found.load()),
                  l.ok ? "near one," : "none,", l.lo[0], l.lo[1], l.lo[2], l.len, l.n_ok ? 1 : 0, l.n[0], l.n[2]);
    return b;
}

}
