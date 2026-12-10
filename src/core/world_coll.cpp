#include "core/world_coll.h"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "common/rdrvr_api.h"
#include "core/api.h"
#include "core/config.h"
#include "core/controls.h"
#include "core/log.h"

namespace rdrvr::world_coll {
namespace {

std::atomic<bool> g_on{true};
float g_margin = 0.03f;
constexpr float kShoulderDown = 0.22f, kShoulderSide = 0.17f;
constexpr float kFingers = 0.10f, kBarrel = 0.32f;
constexpr double kAnswerMs = 200.0;
constexpr float kInS = 0.03f, kOutS = 0.12f;

uint64_t f32bits(float f) {
    uint32_t u = 0;
    std::memcpy(&u, &f, 4);
    return u;
}
uint64_t pack2(float a, float b) { return f32bits(a) | (f32bits(b) << 32); }

struct HandState {
    uint64_t req = 0;
    double req_ms = -1e12, ms = -1e12, last_ms = 0.0;
    float req_len = 0.0f;
    float depth = 0.0f;
    float pull = 0.0f;
};
HandState g_h[2];
std::atomic<uint64_t> g_probes{0}, g_hits{0}, g_pulled{0};
std::atomic<float> g_pull_pub[2];

}

void init() {
    g_on = config::get_bool("Hands", "WorldCollision", true);
    g_margin = static_cast<float>(std::fmin(0.15, std::fmax(0.0, config::get_float("Hands", "WorldCollisionMargin", 0.03))));
    log::info("[wcoll] [Hands] WorldCollision %d: the drawn hands and the guns in them stop at walls (margin %.2f m)", g_on.load() ? 1 : 0, g_margin);
}

void clamp_hand(int hand, int ctrl, float target[3], const float rot[9], const float* cam) {
    if (!g_on.load(std::memory_order_relaxed) || hand < 0 || hand > 1 || !target || !rot || !cam) return;
    HandState& s = g_h[hand];
    const double now = log::now_ms();
    RdrvrActorState st{};
    if (!api::actor_state(&st) || !st.actor) return;
    const float right[3] = {cam[0], cam[1], cam[2]}, up[3] = {cam[4], cam[5], cam[6]}, eye[3] = {cam[12], cam[13], cam[14]};
    const float side = hand == 1 ? kShoulderSide : -kShoulderSide;
    float from[3], fwd[3], end[3];
    const bool gun = ctrl == controls::gun_hand() && st.weapon >= 0;
    const float reach = gun ? kBarrel : kFingers;
    for (int k = 0; k < 3; ++k) {
        from[k] = eye[k] - up[k] * kShoulderDown + right[k] * side;
        fwd[k] = -rot[k * 3 + 2];
        end[k] = target[k] + fwd[k] * reach;
    }
    float d[3], len = 0.0f;
    for (int k = 0; k < 3; ++k) {
        d[k] = end[k] - from[k];
        len += d[k] * d[k];
    }
    len = std::sqrt(len);
    if (!(len > 0.05f) || len > 2.5f || !std::isfinite(len)) return;
    if (s.req) {
        RdrvrNativeResult r{};
        if (api::wait_native(s.req, &r, 0)) {
            s.req = 0;
            float depth = 0.0f;
            if ((r.value & 0xff) != 0) {
                float h2 = 0.0f;
                for (int k = 0; k < 3; ++k) h2 += (r.vec[k] - from[k]) * (r.vec[k] - from[k]);
                const float hd = std::sqrt(h2);
                if (std::isfinite(hd) && hd < s.req_len) {
                    depth = s.req_len - hd;
                    g_hits.fetch_add(1, std::memory_order_relaxed);
                }
            }
            s.depth = depth;
            s.ms = s.req_ms;
        } else if (now - s.req_ms > 500.0) {
            api::cancel_op(s.req);
            s.req = 0;
        }
    }
    if (!s.req) {
        const float ask = len + g_margin + 0.05f;
        float to[3];
        for (int k = 0; k < 3; ++k) to[k] = from[k] + d[k] / len * ask;
        const uint64_t args[7] = {0, pack2(from[0], from[1]), f32bits(from[2]), pack2(to[0], to[1]), f32bits(to[2]),
                                  static_cast<uint64_t>(static_cast<uint32_t>(st.actor)), 0};
        s.req = api::queue_native(0x720F2CA7u, args, 7, 1);
        s.req_ms = now;
        s.req_len = len;
        g_probes.fetch_add(1, std::memory_order_relaxed);
    }
    float want = 0.0f;
    if (now - s.ms < kAnswerMs && s.depth > 0.0f) want = std::fmin(s.depth + g_margin, len - 0.05f);
    const float dt = static_cast<float>(std::fmin(0.1, std::fmax(0.0, (now - s.last_ms) * 0.001)));
    s.last_ms = now;
    const float tau = want > s.pull ? kInS : kOutS;
    s.pull += (want - s.pull) * (1.0f - std::exp(-dt / tau));
    if (s.pull < 0.001f) s.pull = 0.0f;
    g_pull_pub[hand].store(s.pull, std::memory_order_relaxed);
    if (s.pull <= 0.0f) return;
    for (int k = 0; k < 3; ++k) target[k] -= d[k] / len * s.pull;
    g_pulled.fetch_add(1, std::memory_order_relaxed);
}

std::string status() {
    char b[200];
    std::snprintf(b, sizeof(b), "world collision %d (probes %llu, hits %llu, frames pulled %llu, pull now %.3f %.3f m)", g_on.load() ? 1 : 0,
                  static_cast<unsigned long long>(g_probes.load()), static_cast<unsigned long long>(g_hits.load()),
                  static_cast<unsigned long long>(g_pulled.load()), g_pull_pub[0].load(), g_pull_pub[1].load());
    return b;
}

}
