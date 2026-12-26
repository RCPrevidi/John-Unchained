#include "core/fps_move.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>
#include <string>

#include "common/rdrvr_api.h"
#include "core/anchors.h"
#include "core/api.h"
#include "core/config.h"
#include "core/hooks.h"
#include "core/horse_hold.h"
#include "core/locate.h"
#include "core/log.h"
#include "core/traversal.h"

namespace rdrvr::fps_move {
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

const uint8_t kMoverUpdHead[] = {0x48, 0x8b, 0xc4, 0x4c, 0x89, 0x48, 0x20, 0x4c, 0x89, 0x40, 0x18, 0x48, 0x89, 0x50, 0x10};
using MoverUpd_t = uint64_t(__fastcall*)(uintptr_t, const float*, const float*, const float*, uint64_t, uint64_t, uint64_t, uint64_t);
MoverUpd_t o_upd = nullptr;
std::atomic<bool> g_hooked{false};

float g_ramp_ms = 60.0f, g_stop_ms = 500.0f;

std::atomic<uintptr_t> g_inner{0};
std::atomic<bool> g_active{false};
std::atomic<bool> g_moving{false};
std::atomic<bool> g_glue_on{false};
std::atomic<float> g_gvx{0.0f}, g_gvz{0.0f};
std::atomic<double> g_glue_ms{0.0};
std::atomic<uint64_t> g_glue_driven{0}, g_glue_frames{0};
std::atomic<float> g_vx{0.0f}, g_vz{0.0f};
std::atomic<double> g_frame_ms{0.0};
float s_vx = 0.0f, s_vz = 0.0f;
double s_last_move_ms = -1e12, s_last_ms = 0.0;
bool s_was_active = false;
std::atomic<uint64_t> g_frames{0}, g_driven{0}, g_moves{0}, g_handoffs{0}, g_ledge_frames{0};
std::atomic<float> g_game_v[3];

uintptr_t actor_of_handle(uint32_t h) {
    uintptr_t pool = 0, obj = 0, apool = 0, actor = 0;
    uint16_t gen = 0, idx = 0, agen = 0, sgen = 0;
    if (!rd(anchors::addr(anchors::Id::ObjectsPool), &pool) || !pool) return 0;
    const uintptr_t slot = pool + static_cast<uintptr_t>(h & 0xffff) * 0x10;
    if (!rd(slot + 8, &gen) || gen != static_cast<uint16_t>(h >> 16) || !rd(slot, &obj) || !obj) return 0;
    if (!rd(obj + 0xb0, &idx) || !rd(obj + 0xb2, &agen) || !rd(anchors::addr(anchors::Id::ActorPool), &apool) || !apool) return 0;
    if (!rd(apool + idx * 0x10u + 8, &sgen) || sgen != agen || !rd(apool + idx * 0x10u, &actor)) return 0;
    return actor;
}
uintptr_t player_actor() {
    RdrvrActorState st{};
    if (!api::actor_state(&st) || !st.object) return 0;
    return actor_of_handle(static_cast<uint32_t>(st.object));
}

struct TraceRow {
    double t;
    float dt, g[3], o[2], v2[3], pos[3], oy;
    int32_t ledge;
    uint8_t mode;
};
constexpr int kTraceMax = 8192;
TraceRow* g_trace = nullptr;
std::atomic<int> g_trace_n{0};
std::atomic<bool> g_trace_on{false};
std::atomic<uintptr_t> g_trace_actor{0};
void trace_row(double t, uintptr_t self, const float* dt, const float* gv, const float* v2, float ox, float oz, uint8_t mode, float oy = 0.0f) {
    const int i = g_trace_n.fetch_add(1, std::memory_order_relaxed);
    if (i >= kTraceMax || !g_trace) return;
    TraceRow& r = g_trace[i];
    r = TraceRow{};
    r.t = t;
    if (dt) rd(reinterpret_cast<uintptr_t>(dt), &r.dt);
    if (gv) raw(reinterpret_cast<uintptr_t>(gv), r.g, sizeof(r.g));
    if (v2) raw(reinterpret_cast<uintptr_t>(v2), r.v2, sizeof(r.v2));
    r.o[0] = ox, r.o[1] = oz;
    r.oy = oy;
    raw(self + 0x50, r.pos, sizeof(r.pos));
    r.mode = mode;
    r.ledge = -1;
    uintptr_t ped = 0, K = 0, L = 0;
    const uintptr_t actor = g_trace_actor.load(std::memory_order_relaxed);
    if (actor && rd(actor + 0x38, &ped) && ped && rd(ped + 0xaa8, &K) && K && rd(K + 0x48, &L) && L) rd(L + 0xf8, &r.ledge);
}
constexpr uintptr_t kMoverOnGround = 0x716, kMoverCollider = 0x300;
bool in_air(uintptr_t mover) {
    uint8_t g = 1;
    return rd(mover + kMoverOnGround, &g) && g == 0;
}
void body_velocity(uintptr_t mover, const float* vx, const float* vy, const float* vz) {
    const uintptr_t col = mover + kMoverCollider;
    float mass = 0.0f;
    if (!rd(col + 0xbc, &mass) || !std::isfinite(mass)) return;
    const float* in[3] = {vx, vy, vz};
    __try {
        for (int k = 0; k < 3; ++k) {
            if (!in[k] || !std::isfinite(*in[k])) continue;
            *reinterpret_cast<float*>(col + 0x120 + 4 * k) = *in[k];
            *reinterpret_cast<float*>(col + 0x140 + 4 * k) = *in[k] * mass;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
constexpr uintptr_t kInnerGroundIdx = 0x6d0, kInnerGroundGen = 0x6d2, kColliderVel = 0x120;
constexpr float kPlatMin = 0.10f;
std::atomic<bool> g_plat_on{true};
std::atomic<float> g_plat_v[2];
std::atomic<double> g_plat_acc[2];
std::atomic<double> g_plat_ms{-1e12};
std::atomic<int> g_carry_mode{0};
std::atomic<uint64_t> g_plat_updates{0}, g_plat_added{0};
uint16_t s_plat_idx = 0xffff;
double s_plat_log_ms = 0.0;
struct CarryProbe {
    uint64_t call = 0;
    float pos[3] = {}, handed[2] = {}, carry[2] = {};
} s_cp;
uint64_t s_calls = 0;
double s_e_none = 0.0, s_e_carry = 0.0;
int s_e_n = 0;
bool platform_read(uintptr_t inner, float vp[3], uint16_t* idx_out) {
    if (!locate::rva(locate::What::PhysLevel)) return false;
    uint16_t idx = 0xffff, gen = 0, n = 0, g2 = 0;
    uintptr_t level = 0, objs = 0, gens = 0, cols = 0, col = 0;
    uint64_t e = 0;
    if (!rd(inner + kInnerGroundIdx, &idx) || idx == 0xffff || !rd(inner + kInnerGroundGen, &gen)) return false;
    if (!rd(locate::addr(locate::What::PhysLevel), &level) || !level || !rd(level + 0xa, &n) || idx >= n) return false;
    if (!rd(level + 0x60, &objs) || !objs || !rd(objs + idx * 0x30ull + 0x20, &e) || (e & 3) == 3 || (e & ~0xfull) == 0) return false;
    if (!rd(level + 0x68, &gens) || !gens || !rd(gens + idx * 2ull, &g2) || g2 != gen) return false;
    if (!rd(level + 0x78, &cols) || !cols || !rd(cols + idx * 8ull, &col) || !col) return false;
    float v[3] = {};
    if (!raw(col + kColliderVel, v, sizeof(v)) || !std::isfinite(v[0] + v[1] + v[2])) return false;
    if (v[0] * v[0] + v[1] * v[1] + v[2] * v[2] > 60.0f * 60.0f) return false;
    std::memcpy(vp, v, sizeof(v));
    *idx_out = idx;
    return true;
}
void platform_tick(bool plat, const float* vp, uint16_t idx, const float* pos, float step, double t) {
    if (plat) {
        g_plat_v[0].store(vp[0], std::memory_order_relaxed);
        g_plat_v[1].store(vp[2], std::memory_order_relaxed);
        g_plat_acc[0].store(g_plat_acc[0].load(std::memory_order_relaxed) + static_cast<double>(vp[0]) * step, std::memory_order_relaxed);
        g_plat_acc[1].store(g_plat_acc[1].load(std::memory_order_relaxed) + static_cast<double>(vp[2]) * step, std::memory_order_relaxed);
        g_plat_ms.store(t, std::memory_order_relaxed);
        g_plat_updates.fetch_add(1, std::memory_order_relaxed);
    } else if (g_plat_v[0].load(std::memory_order_relaxed) != 0.0f || g_plat_v[1].load(std::memory_order_relaxed) != 0.0f) {
        g_plat_v[0].store(0.0f, std::memory_order_relaxed);
        g_plat_v[1].store(0.0f, std::memory_order_relaxed);
    }
    if (plat != (s_plat_idx != 0xffff) || (plat && idx != s_plat_idx)) {
        if (plat)
            log::info("[fps] platform: John stands on a moving object (index %u, its velocity %.2f %.2f %.2f m/s): its carry stays in the view%s",
                      idx, vp[0], vp[1], vp[2], g_plat_on.load() ? "" : " (RoomScalePlatform off)");
        else
            log::info("[fps] platform: off it (the game's carry while driven: %s; updates on it %llu, carry added %llu)",
                      g_carry_mode.load() == 1 ? "the game carries him" : g_carry_mode.load() == 2 ? "none, the mod adds it" : "not known yet",
                      static_cast<unsigned long long>(g_plat_updates.load()), static_cast<unsigned long long>(g_plat_added.load()));
        s_plat_idx = plat ? idx : 0xffff;
        s_e_none = s_e_carry = 0.0;
        s_e_n = 0;
    }
    if (!plat) return;
    if (s_cp.call != 0 && s_cp.call + 1 == s_calls) {
        const float ax = pos[0] - s_cp.pos[0], az = pos[2] - s_cp.pos[2];
        const float rx = ax - s_cp.handed[0], rz = az - s_cp.handed[1];
        const float cx = rx - s_cp.carry[0], cz = rz - s_cp.carry[1];
        if (std::isfinite(rx + rz) && rx * rx + rz * rz < 1.0f) {
            s_e_none += rx * rx + rz * rz;
            s_e_carry += cx * cx + cz * cz;
            ++s_e_n;
        }
    }
    if (s_e_n >= 30) {
        const int was = g_carry_mode.load(std::memory_order_relaxed);
        int now_mode = was;
        if (s_e_carry < 0.25 * s_e_none) now_mode = 1;
        else if (s_e_none < 0.25 * s_e_carry) now_mode = 2;
        if (now_mode != was) g_carry_mode.store(now_mode, std::memory_order_relaxed);
        log::limited("fps.platform.carry", 40,
                     "[fps] platform: the game's carry while the mod drives John: %s (over %d updates: off by %.1f mm a step if it adds none, %.1f mm "
                     "if it adds the platform's; the platform %.2f %.2f m/s)%s",
                     now_mode == 1 ? "it carries him" : now_mode == 2 ? "none, the mod adds it" : "not clear", s_e_n,
                     1000.0 * std::sqrt(s_e_none / s_e_n), 1000.0 * std::sqrt(s_e_carry / s_e_n), vp[0], vp[2], now_mode != was ? " (changed)" : "");
        s_e_none = s_e_carry = 0.0;
        s_e_n = 0;
    }
    if (t - s_plat_log_ms > 2000.0) {
        s_plat_log_ms = t;
        uintptr_t lvl = 0, sim = 0, lvl2 = 0;
        rd(locate::addr(locate::What::PhysLevel), &lvl);
        if (rd(locate::addr(locate::What::PhysSim), &sim) && sim) rd(sim + 8, &lvl2);
        log::limited("fps.platform.state", 120,
                     "[fps] platform: index %u, its velocity %.2f %.2f %.2f m/s, its carry so far %.1f %.1f m, updates %llu, carry added %llu | the level "
                     "%s the simulator's",
                     idx, vp[0], vp[1], vp[2], g_plat_acc[0].load(), g_plat_acc[1].load(), static_cast<unsigned long long>(g_plat_updates.load()),
                     static_cast<unsigned long long>(g_plat_added.load()), lvl && lvl == lvl2 ? "is" : "is NOT");
    }
}
constexpr float kHopLiftS = 0.15f;
std::atomic<bool> g_hop_req{false};
std::atomic<bool> g_hop_busy{false};
std::atomic<float> g_hop_v0{4.4f}, g_hop_g{18.7f};
std::atomic<float> g_hop_height{0.0f};
std::atomic<uint64_t> g_hops{0}, g_hop_lands{0};
std::atomic<float> g_hop_apex{0.0f}, g_hop_air{0.0f}, g_hop_leave_y{0.0f};
bool s_hop_live = false, s_hop_up = false;
float s_hop_t = 0.0f, s_hop_y0 = 0.0f, s_hop_top = 0.0f;
std::atomic<uintptr_t> g_hop_actor{0};
std::atomic<uint64_t> g_hop_game_took{0};
std::atomic<uint64_t> g_assist_kicks{0}, g_assist_pulses{0}, g_assist_took{0};
bool ledge_read(uintptr_t actor, int32_t* state, uint8_t* bits, bool* edge) {
    uintptr_t ped = 0, K = 0, L = 0, mover = 0, e = 0;
    if (!actor || !rd(actor + 0x38, &ped) || !ped || !rd(ped + 0xaa8, &K) || !K || !rd(K + 0x48, &L) || !L) return false;
    if (state && !rd(L + 0xf8, state)) return false;
    if (bits) rd(L + 0x1d0, bits);
    if (edge) *edge = rd(actor + 0x88, &mover) && mover && rd(mover + 0x930, &e) && e != 0;
    return true;
}
void hop_end(const char* why) {
    s_hop_live = false;
    g_hop_busy.store(false, std::memory_order_relaxed);
    g_hop_apex.store(s_hop_top - s_hop_y0, std::memory_order_relaxed);
    g_hop_air.store(s_hop_t, std::memory_order_relaxed);
    g_hop_lands.fetch_add(1, std::memory_order_relaxed);
    log::info("[fps] hop over (%s): %.2f m high (in the air from %.2f m), %.2f s", why, s_hop_top - s_hop_y0, g_hop_leave_y.load(), s_hop_t);
}
std::atomic<bool> g_climb_on{false};
std::atomic<double> g_climb_ms{0.0};
std::atomic<float> g_climb_t[3];
std::atomic<float> g_climb_tau{0.10f}, g_climb_vmax{3.0f};
std::atomic<float> g_climb_carry[3];
std::atomic<uint64_t> g_climb_driven{0}, g_climb_air{0};
std::atomic<bool> g_launch_on{false};
std::atomic<float> g_launch_vx{0.0f}, g_launch_vz{0.0f};
std::atomic<uint64_t> g_air_steer{0};
std::atomic<uint64_t> g_traversal_passed{0};
uint64_t __fastcall hk_upd_player(uintptr_t self, const float* dt, const float* vel, const float* v2, uint64_t a5, uint64_t a6, uint64_t a7,
                                  uint64_t a8) {
    if (!self || !vel || self != g_inner.load(std::memory_order_relaxed)) return o_upd(self, dt, vel, v2, a5, a6, a7, a8);
    const uintptr_t mover = self - 0x20;
    const double t = log::now_ms();
    const bool tracing = g_trace_on.load(std::memory_order_relaxed);
    const bool stick = g_active.load(std::memory_order_relaxed) && t - g_frame_ms.load(std::memory_order_relaxed) < 250.0;
    const bool glue = g_glue_on.load(std::memory_order_relaxed) && t - g_glue_ms.load(std::memory_order_relaxed) < 250.0;
    const bool by_glue = glue && !(stick && g_moving.load(std::memory_order_relaxed));
    alignas(16) float v[4] = {};
    float step = 0.0f;
    if (!raw(reinterpret_cast<uintptr_t>(vel), v, sizeof(v)) || !dt || !rd(reinterpret_cast<uintptr_t>(dt), &step) || !(step > 0.0f) ||
        step >= 0.25f) {
        if (tracing) trace_row(t, self, dt, vel, v2, 0.0f, 0.0f, 0);
        return o_upd(self, dt, vel, v2, a5, a6, a7, a8);
    }
    float pos[3] = {};
    const bool have_pos = raw(self + 0x50, pos, sizeof(pos));
    ++s_calls;
    float vp[3] = {};
    uint16_t pidx = 0xffff;
    const bool plat = g_plat_on.load(std::memory_order_relaxed) && have_pos && platform_read(self, vp, &pidx) &&
                      vp[0] * vp[0] + vp[2] * vp[2] > kPlatMin * kPlatMin;
    platform_tick(plat, vp, pidx, pos, step, t);
    if (g_climb_on.load(std::memory_order_relaxed) && t - g_climb_ms.load(std::memory_order_relaxed) < 250.0 && have_pos) {
        const float tau = g_climb_tau.load(std::memory_order_relaxed), vmax = g_climb_vmax.load(std::memory_order_relaxed);
        float cv[3], to[3], carry[3];
        for (int k = 0; k < 3; ++k) {
            to[k] = g_climb_t[k].load(std::memory_order_relaxed);
            carry[k] = g_climb_carry[k].load(std::memory_order_relaxed);
        }
        horse_hold::drive(pos, to, carry, static_cast<float>((t - g_climb_ms.load(std::memory_order_relaxed)) / 1000.0), tau, vmax, cv);
        if (std::isfinite(cv[0] + cv[1] + cv[2])) {
            for (int k = 0; k < 3; ++k) v[k] = cv[k] * step;
            if (s_hop_live) hop_end("a climb took him");
            g_launch_on.store(false, std::memory_order_relaxed);
            g_climb_driven.fetch_add(1, std::memory_order_relaxed);
            if (tracing) trace_row(t, self, dt, vel, v2, v[0], v[2], 8, v[1]);
            const uint64_t r = o_upd(self, dt, v, v2, a5, a6, a7, a8);
            if (in_air(mover)) {
                body_velocity(mover, &cv[0], &cv[1], &cv[2]);
                g_climb_air.fetch_add(1, std::memory_order_relaxed);
            }
            return r;
        }
    }
    if (!s_hop_live && g_hop_req.exchange(false, std::memory_order_relaxed) && have_pos) {
        s_hop_live = true;
        s_hop_up = false;
        s_hop_t = 0.0f;
        s_hop_y0 = s_hop_top = pos[1];
        g_hops.fetch_add(1, std::memory_order_relaxed);
    }
    if (s_hop_live) {
        s_hop_t += step;
        if (have_pos && pos[1] > s_hop_top) s_hop_top = pos[1];
        int32_t ls = 0;
        if (ledge_read(g_hop_actor.load(std::memory_order_relaxed), &ls, nullptr, nullptr) && ls != 0) {
            hop_end("the game's climb or vault took him");
            g_launch_on.store(false, std::memory_order_relaxed);
            g_hop_game_took.fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (traversal::game_traversal_now() && !s_hop_live) {
        g_traversal_passed.fetch_add(1, std::memory_order_relaxed);
        if (tracing) trace_row(t, self, dt, vel, v2, 0.0f, 0.0f, 0);
        return o_upd(self, dt, vel, v2, a5, a6, a7, a8);
    }
    const bool launch = s_hop_live && g_launch_on.load(std::memory_order_relaxed);
    if (!s_hop_live) g_launch_on.store(false, std::memory_order_relaxed);
    if (!(stick || glue) && !s_hop_live) {
        if (tracing) trace_row(t, self, dt, vel, v2, 0.0f, 0.0f, 0);
        return o_upd(self, dt, vel, v2, a5, a6, a7, a8);
    }
    float wx = 0.0f, wz = 0.0f;
    if (stick || glue) {
        for (int i = 0; i < 3; ++i) g_game_v[i].store(v[i], std::memory_order_relaxed);
        wx = (by_glue ? g_gvx : g_vx).load(std::memory_order_relaxed);
        wz = (by_glue ? g_gvz : g_vz).load(std::memory_order_relaxed);
        v[0] = wx * step;
        v[2] = wz * step;
        (by_glue ? g_glue_driven : g_driven).fetch_add(1, std::memory_order_relaxed);
    }
    if (launch) {
        const float k = stick || glue ? 0.5f : 0.0f;
        wx = g_launch_vx.load(std::memory_order_relaxed) + k * wx;
        wz = g_launch_vz.load(std::memory_order_relaxed) + k * wz;
        v[0] = wx * step;
        v[2] = wz * step;
    }
    const float v0 = g_hop_v0.load(std::memory_order_relaxed);
    if (s_hop_live && !s_hop_up) v[1] = v0 * step;
    if (plat && (stick || glue) && !s_hop_live) {
        if (g_carry_mode.load(std::memory_order_relaxed) == 2) {
            v[0] += vp[0] * step;
            v[2] += vp[2] * step;
            g_plat_added.fetch_add(1, std::memory_order_relaxed);
        }
        s_cp.call = s_calls;
        std::memcpy(s_cp.pos, pos, sizeof(s_cp.pos));
        s_cp.handed[0] = v[0], s_cp.handed[1] = v[2];
        s_cp.carry[0] = vp[0] * step, s_cp.carry[1] = vp[2] * step;
    }
    if (tracing)
        trace_row(t, self, dt, vel, v2, v[0], v[2], static_cast<uint8_t>((stick || glue ? (by_glue ? 2 : 1) : 0) + (s_hop_live ? 4 : 0)), v[1]);
    const uint64_t r = o_upd(self, dt, v, v2, a5, a6, a7, a8);
    const bool air = in_air(mover);
    if (s_hop_live) {
        if (!s_hop_up) {
            if (air) {
                s_hop_up = true;
                const float leave = have_pos ? pos[1] - s_hop_y0 : 0.0f, H = g_hop_height.load(std::memory_order_relaxed);
                g_hop_leave_y.store(leave, std::memory_order_relaxed);
                float vy = v0;
                if (H > 0.0f) vy = H > leave ? std::sqrt(2.0f * g_hop_g.load(std::memory_order_relaxed) * (H - leave)) : 0.0f;
                body_velocity(mover, nullptr, &vy, nullptr);
            } else if (s_hop_t <= kHopLiftS) {
                body_velocity(mover, nullptr, &v0, nullptr);
            } else {
                hop_end("held on the ground");
            }
        } else if (!air) {
            hop_end("landed");
        } else if (s_hop_t > 3.0f) {
            hop_end("too long");
        }
    }
    if (air && (stick || glue || launch)) {
        body_velocity(mover, &wx, nullptr, &wz);
        g_air_steer.fetch_add(1, std::memory_order_relaxed);
    }
    return r;
}

struct Shove {
    uintptr_t inner = 0;
    uintptr_t actor = 0;
    float vx = 0.0f, vz = 0.0f, vy = 0.0f;
    double t0 = 0.0, until = 0.0;
    bool air_set = false;
    uint32_t seen = 0;
    float start[3] = {};
    bool have_start = false;
};
constexpr int kShoves = 4;
std::mutex g_shove_mu;
Shove g_shove[kShoves];
std::atomic<int> g_shove_live{0};
std::atomic<uint64_t> g_shoves_begun{0}, g_shoves_seen{0}, g_shoves_unseen{0}, g_shoves_flown{0};
void shove_end(Shove& s, const char* why, const float* pos) {
    float moved = -1.0f;
    if (pos && s.have_start) {
        const float dx = pos[0] - s.start[0], dz = pos[2] - s.start[2];
        moved = std::sqrt(dx * dx + dz * dz);
    }
    (s.seen ? g_shoves_seen : g_shoves_unseen).fetch_add(1, std::memory_order_relaxed);
    log::info("[strike] the shove of actor %p ended (%s): %u mover updates seen, flown %d, moved %.2f m in %.0f ms", reinterpret_cast<void*>(s.actor), why,
              s.seen, s.air_set ? 1 : 0, moved, log::now_ms() - s.t0);
    s = Shove{};
    g_shove_live.fetch_sub(1, std::memory_order_relaxed);
}
uint64_t shove_upd(uintptr_t self, const float* dt, const float* vel, const float* v2, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t a8) {
    const double t = log::now_ms();
    Shove sh;
    int si = -1;
    {
        std::lock_guard lk(g_shove_mu);
        for (int i = 0; i < kShoves; ++i) {
            Shove& s = g_shove[i];
            if (!s.inner) continue;
            if (t > s.until + 2000.0) {
                float p[3];
                shove_end(s, s.seen ? "too long" : "its mover never updated here", raw(s.inner + 0x50, p, sizeof(p)) ? p : nullptr);
                continue;
            }
            if (s.inner == self) {
                if (!s.have_start) s.have_start = raw(self + 0x50, s.start, sizeof(s.start));
                ++s.seen;
                sh = s;
                si = i;
            }
        }
    }
    if (si < 0) return o_upd(self, dt, vel, v2, a5, a6, a7, a8);
    alignas(16) float v[4] = {};
    float step = 0.0f;
    if (!raw(reinterpret_cast<uintptr_t>(vel), v, sizeof(v)) || !dt || !rd(reinterpret_cast<uintptr_t>(dt), &step) || !(step > 0.0f) || step >= 0.25f)
        return o_upd(self, dt, vel, v2, a5, a6, a7, a8);
    const uintptr_t mover = self - 0x20;
    const bool air0 = in_air(mover);
    const float age = static_cast<float>((t - sh.t0) / 1000.0), dur = static_cast<float>((sh.until - sh.t0) / 1000.0);
    if (!air0 && !sh.air_set && t <= sh.until) {
        const float k = sh.vy > 0.0f ? 1.0f : std::fmax(0.0f, 1.0f - age / (dur > 0.01f ? dur : 0.01f));
        v[0] += sh.vx * k * step;
        v[2] += sh.vz * k * step;
        if (sh.vy > 0.0f && age < kHopLiftS) v[1] = sh.vy * step;
    }
    const uint64_t r = o_upd(self, dt, v, v2, a5, a6, a7, a8);
    const bool air = in_air(mover);
    float pos[3];
    const bool have_pos = raw(self + 0x50, pos, sizeof(pos));
    std::lock_guard lk(g_shove_mu);
    Shove& s = g_shove[si];
    if (s.inner != self) return r;
    if (air && !s.air_set && s.vy > 0.0f) {
        body_velocity(mover, &s.vx, &s.vy, &s.vz);
        s.air_set = true;
        g_shoves_flown.fetch_add(1, std::memory_order_relaxed);
    } else if (s.air_set && !air) {
        shove_end(s, "landed", have_pos ? pos : nullptr);
    } else if (!s.air_set && t > s.until) {
        shove_end(s, s.vy > 0.0f ? "never left the ground" : "the slide's time", have_pos ? pos : nullptr);
    }
    return r;
}

std::atomic<uintptr_t> g_h_actor{0}, g_h_inner{0};
std::atomic<float> g_h_min{0.0f}, g_h_jump{1.0f}, g_h_last_k{1.0f};
std::atomic<int> g_h_gait{-1};
std::atomic<bool> g_h_grounded{true};
float g_h_fall = 1.0f;
constexpr float kHorseMaxLift = 2.5f, kHorseLiftFloor = 0.8f;
double s_h_block_ms = -1.0, s_h_pause_until = 0.0;
bool s_h_air = false, s_h_jump_lifted = false;
float s_h_y0 = 0.0f, s_h_apex = 0.0f, s_h_vy0 = 0.0f;
double s_h_air_t0 = 0.0;
std::atomic<uint64_t> g_h_upd{0}, g_h_lift_frames{0}, g_h_blocks{0}, g_h_jumps{0}, g_h_jumps_lifted{0};

uint64_t horse_upd(uintptr_t self, const float* dt, const float* vel, const float* v2, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t a8) {
    g_h_upd.fetch_add(1, std::memory_order_relaxed);
    const double t = log::now_ms();
    const uintptr_t mover = self - 0x20;
    const bool air0 = in_air(mover);
    const float want = g_h_min.load(std::memory_order_relaxed);
    alignas(16) float v[4] = {};
    float step = 0.0f, k = 1.0f, cmd = 0.0f;
    bool lift = false;
    if (!air0 && want > 0.0f && t >= s_h_pause_until && raw(reinterpret_cast<uintptr_t>(vel), v, sizeof(v)) && dt &&
        rd(reinterpret_cast<uintptr_t>(dt), &step) && step > 0.0f && step < 0.25f) {
        const float s = std::sqrt(v[0] * v[0] + v[2] * v[2]) / step;
        if (s >= kHorseLiftFloor && s < want) {
            k = std::fmin(want / s, kHorseMaxLift);
            v[0] *= k;
            v[2] *= k;
            cmd = s * k * step;
            lift = true;
        }
    }
    float p0[3] = {};
    const bool have0 = lift && raw(self + 0x50, p0, sizeof(p0));
    const uint64_t r = o_upd(self, dt, lift ? v : vel, v2, a5, a6, a7, a8);
    float pos[3] = {};
    const bool hp = raw(self + 0x50, pos, sizeof(pos));
    if (lift) {
        g_h_lift_frames.fetch_add(1, std::memory_order_relaxed);
        g_h_last_k.store(k, std::memory_order_relaxed);
        if (have0 && hp) {
            const float mv = std::sqrt((pos[0] - p0[0]) * (pos[0] - p0[0]) + (pos[2] - p0[2]) * (pos[2] - p0[2]));
            if (mv < 0.5f * cmd) {
                if (s_h_block_ms < 0.0) {
                    s_h_block_ms = t;
                } else if (t - s_h_block_ms > 250.0) {
                    s_h_pause_until = t + 1000.0;
                    s_h_block_ms = -1.0;
                    const uint64_t n = g_h_blocks.fetch_add(1, std::memory_order_relaxed) + 1;
                    if (n <= 100 || n % 100 == 0)
                        log::info("[horse] blocked: it moved %.3f m of the %.3f handed on; no lift for 1 s (the %llu. time)", mv, cmd,
                                  static_cast<unsigned long long>(n));
                }
            } else {
                s_h_block_ms = -1.0;
            }
        }
    } else {
        s_h_block_ms = -1.0;
    }
    const bool air1 = in_air(mover);
    g_h_grounded.store(!air1, std::memory_order_relaxed);
    if (air1 && !air0 && !s_h_air) {
        s_h_air = true;
        s_h_air_t0 = t;
        s_h_y0 = s_h_apex = hp ? pos[1] : 0.0f;
        s_h_jump_lifted = false;
        float vy = 0.0f;
        rd(mover + kMoverCollider + 0x124, &vy);
        s_h_vy0 = vy;
        const float js = g_h_jump.load(std::memory_order_relaxed);
        if (vy > 1.0f) {
            g_h_jumps.fetch_add(1, std::memory_order_relaxed);
            if (js > 1.001f) {
                const float nv = vy * std::sqrt(js);
                body_velocity(mover, nullptr, &nv, nullptr);
                s_h_jump_lifted = true;
                g_h_jumps_lifted.fetch_add(1, std::memory_order_relaxed);
            }
        }
    } else if (s_h_air && air1) {
        if (hp) s_h_apex = std::fmax(s_h_apex, pos[1]);
    } else if (s_h_air && !air1) {
        s_h_air = false;
        if (s_h_vy0 > 1.0f)
            log::limited("horse.jump", 300, "[horse] a jump: took off at %.2f m/s up%s, rose %.2f m, %.2f s in the air", s_h_vy0,
                         s_h_jump_lifted ? " (lifted: both hands on the reins)" : "", s_h_apex - s_h_y0, (t - s_h_air_t0) / 1000.0);
    }
    return r;
}

constexpr uintptr_t kHorseDropOff[3] = {0x54, 0x5c, 0x64};
uintptr_t s_hf_comp = 0;
float s_hf_ours[3] = {-1.0f, -1.0f, -1.0f};
double s_hf_next = 0.0;
std::atomic<uint64_t> g_hf_writes{0};
void horse_fall_tick(uintptr_t actor, double now) {
    if (!actor || g_h_fall >= 0.999f || now < s_hf_next) return;
    s_hf_next = now + 1000.0;
    uintptr_t comp = 0;
    if (!rd(actor + 0x60, &comp) || !comp) return;
    if (comp != s_hf_comp) {
        s_hf_comp = comp;
        for (float& o : s_hf_ours) o = -1.0f;
    }
    for (int k = 0; k < 3; ++k) {
        float v = 0.0f;
        if (!rd(comp + kHorseDropOff[k], &v) || !std::isfinite(v) || v == s_hf_ours[k]) continue;
        const float want = v * g_h_fall;
        __try {
            *reinterpret_cast<float*>(comp + kHorseDropOff[k]) = want;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            continue;
        }
        s_hf_ours[k] = want;
        const uint64_t n = g_hf_writes.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n <= 30 || n % 100 == 0)
            log::info("[horse] HorseFallDamage: the horse's %s drop damage %.3f -> %.3f (x%.2f; component %#llx)", k == 0 ? "low" : k == 1 ? "medium" : "high",
                      v, want, g_h_fall, static_cast<unsigned long long>(comp));
    }
}

std::atomic<float> g_dash_vx{0.0f}, g_dash_vz{0.0f}, g_push_vx{0.0f}, g_push_vz{0.0f};
std::atomic<double> g_dash_until{0.0}, g_push_until{0.0};
std::atomic<uint64_t> g_dash_frames{0}, g_push_frames{0};
std::atomic<bool> g_push_flew{false};

uint64_t __fastcall hk_upd(uintptr_t self, const float* dt, const float* vel, const float* v2, uint64_t a5, uint64_t a6, uint64_t a7,
                           uint64_t a8) {
    const uintptr_t inner = g_inner.load(std::memory_order_relaxed);
    if (self && vel && self != inner) {
        if (self == g_h_inner.load(std::memory_order_relaxed)) return horse_upd(self, dt, vel, v2, a5, a6, a7, a8);
        if (g_shove_live.load(std::memory_order_relaxed) > 0) return shove_upd(self, dt, vel, v2, a5, a6, a7, a8);
        return o_upd(self, dt, vel, v2, a5, a6, a7, a8);
    }
    const double t = log::now_ms();
    if (self && vel && t < g_dash_until.load(std::memory_order_relaxed) && !s_hop_live && !in_air(self - 0x20)) {
        alignas(16) float v[4] = {};
        float step = 0.0f;
        if (raw(reinterpret_cast<uintptr_t>(vel), v, sizeof(v)) && dt && rd(reinterpret_cast<uintptr_t>(dt), &step) && step > 0.0f && step < 0.25f) {
            v[0] = g_dash_vx.load(std::memory_order_relaxed) * step;
            v[2] = g_dash_vz.load(std::memory_order_relaxed) * step;
            g_dash_frames.fetch_add(1, std::memory_order_relaxed);
            return o_upd(self, dt, v, v2, a5, a6, a7, a8);
        }
    }
    const uint64_t r = hk_upd_player(self, dt, vel, v2, a5, a6, a7, a8);
    if (self && t < g_push_until.load(std::memory_order_relaxed)) {
        const uintptr_t mover = self - 0x20;
        if (in_air(mover)) {
            const float vx = g_push_vx.load(std::memory_order_relaxed), vz = g_push_vz.load(std::memory_order_relaxed);
            body_velocity(mover, &vx, nullptr, &vz);
            g_push_frames.fetch_add(1, std::memory_order_relaxed);
            g_push_flew.store(true, std::memory_order_relaxed);
        } else if (g_push_flew.load(std::memory_order_relaxed)) {
            g_push_until.store(0.0, std::memory_order_relaxed);
        }
    }
    return r;
}
std::atomic<bool> g_jump_on{true};
std::atomic<float> g_jump_v0{6.0f}, g_jump_g{29.0f}, g_jump_reach{1.2f}, g_jump_h{1.2f};
std::atomic<bool> g_sprinting{false};
std::atomic<float> g_sprint_jump{2.0f};
std::atomic<uint64_t> g_jumps{0}, g_jump_game{0}, g_jump_busy_n{0}, g_probes{0}, g_probe_hits{0};
constexpr float kJumpProbeUp = 0.6f;
constexpr double kJumpProbeEveryMs = 60.0, kJumpProbeFreshMs = 200.0;
uint64_t s_probe_req = 0;
double s_probe_req_ms = -1e12, s_probe_ms = -1e12;
float s_probe_from[3] = {}, s_probe_dist = 1e9f;
bool s_probe_hit = false;
uint64_t f32bits_j(float f) {
    uint32_t u = 0;
    std::memcpy(&u, &f, 4);
    return u;
}
uint64_t pack2_j(float a, float b) { return f32bits_j(a) | (f32bits_j(b) << 32); }
void probe_tick(float heading_deg, double now) {
    if (s_probe_req) {
        RdrvrNativeResult r{};
        if (api::wait_native(s_probe_req, &r, 0)) {
            s_probe_req = 0;
            s_probe_hit = (r.value & 0xff) != 0;
            float d2 = 0.0f;
            for (int k = 0; k < 3; ++k) d2 += (r.vec[k] - s_probe_from[k]) * (r.vec[k] - s_probe_from[k]);
            s_probe_dist = s_probe_hit && std::isfinite(d2) ? std::sqrt(d2) : 1e9f;
            s_probe_ms = s_probe_req_ms;
            if (s_probe_hit) g_probe_hits.fetch_add(1, std::memory_order_relaxed);
        } else if (now - s_probe_req_ms > 500.0) {
            api::cancel_op(s_probe_req);
            s_probe_req = 0;
        }
    }
    if (s_probe_req || now - s_probe_req_ms < kJumpProbeEveryMs) return;
    RdrvrActorState st{};
    if (!api::actor_state(&st) || !st.actor || !std::isfinite(st.pos[0] + st.pos[1] + st.pos[2])) return;
    const float h = heading_deg * 0.0174532925f, fx = -std::sin(h), fz = -std::cos(h), reach = g_jump_reach.load(std::memory_order_relaxed);
    s_probe_from[0] = st.pos[0], s_probe_from[1] = st.pos[1] + kJumpProbeUp, s_probe_from[2] = st.pos[2];
    const float to[3] = {s_probe_from[0] + fx * reach, s_probe_from[1], s_probe_from[2] + fz * reach};
    const uint64_t args[7] = {0, pack2_j(s_probe_from[0], s_probe_from[1]), f32bits_j(s_probe_from[2]), pack2_j(to[0], to[1]), f32bits_j(to[2]),
                              static_cast<uint64_t>(static_cast<uint32_t>(st.actor)), 0};
    s_probe_req = api::queue_native(0x720F2CA7u, args, 7, 1);
    s_probe_req_ms = now;
    g_probes.fetch_add(1, std::memory_order_relaxed);
}
std::atomic<bool> g_test_driving{false};
struct DriveJob {
    float fwd, right;
    double ms;
};
DWORD WINAPI drive_thread(void* p) {
    const DriveJob j = *static_cast<DriveJob*>(p);
    delete static_cast<DriveJob*>(p);
    const double t0 = log::now_ms();
    for (;;) {
        const double now = log::now_ms();
        RdrvrActorState st{};
        if (now - t0 > j.ms + 700.0 || !api::actor_state(&st) || !std::isfinite(st.heading_deg)) break;
        const bool moving = now - t0 < j.ms;
        set_frame(true, moving ? j.fwd : 0.0f, moving ? j.right : 0.0f, st.heading_deg, now);
        Sleep(8);
    }
    set_frame(false, 0.0f, 0.0f, 0.0f, log::now_ms());
    g_test_driving = false;
    log::info("[fps] test drive done");
    return 0;
}
struct TraceJob {
    double seconds;
    wchar_t path[MAX_PATH];
};
DWORD WINAPI trace_thread(void* p) {
    TraceJob* job = static_cast<TraceJob*>(p);
    Sleep(static_cast<DWORD>(job->seconds * 1000.0));
    g_trace_on = false;
    Sleep(50);
    const int n = (std::min)(g_trace_n.load(), kTraceMax);
    FILE* f = nullptr;
    if (_wfopen_s(&f, job->path, L"w") == 0 && f) {
        std::fprintf(f, "t_ms,dt,gx,gy,gz,ox,oz,mode,ledge,v2x,v2y,v2z,x,y,z,oy\n");
        const double t0 = n > 0 ? g_trace[0].t : 0.0;
        for (int i = 0; i < n; ++i) {
            const TraceRow& r = g_trace[i];
            std::fprintf(f, "%.2f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%d,%d,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.5f\n", r.t - t0, r.dt, r.g[0], r.g[1], r.g[2], r.o[0],
                         r.o[1], r.mode, r.ledge, r.v2[0], r.v2[1], r.v2[2], r.pos[0], r.pos[1], r.pos[2], r.oy);
        }
        std::fclose(f);
    }
    log::info("[fps] trace done: %d updates", n);
    delete job;
    return 0;
}

float g_fall_scale = 1.0f;
constexpr uintptr_t kDropOff[3] = {0x54, 0x5c, 0x64};
uintptr_t s_fd_comp = 0;
float s_fd_orig[3] = {}, s_fd_ours[3] = {-1.0f, -1.0f, -1.0f};
double s_fd_next = 0.0;
std::atomic<uint64_t> g_fd_writes{0}, g_fd_captures{0};
void fall_damage_tick(double now) {
    if (g_fall_scale >= 0.999f || now < s_fd_next) return;
    s_fd_next = now + 1000.0;
    const uintptr_t actor = player_actor();
    uintptr_t comp = 0;
    if (!actor || !rd(actor + 0x60, &comp) || !comp) return;
    if (comp != s_fd_comp) {
        s_fd_comp = comp;
        for (float& o : s_fd_ours) o = -1.0f;
    }
    for (int k = 0; k < 3; ++k) {
        float v = 0.0f;
        if (!rd(comp + kDropOff[k], &v) || !std::isfinite(v)) continue;
        if (v != s_fd_ours[k]) {
            s_fd_orig[k] = v;
            g_fd_captures.fetch_add(1, std::memory_order_relaxed);
            const float want = v * g_fall_scale;
            __try {
                *reinterpret_cast<float*>(comp + kDropOff[k]) = want;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                continue;
            }
            s_fd_ours[k] = want;
            const uint64_t n = g_fd_writes.fetch_add(1, std::memory_order_relaxed) + 1;
            if (n <= 12 || n % 100 == 0)
                log::info("[fps] FallDamage: John's %s drop damage %.3f -> %.3f (x%.2f; component %#llx)", k == 0 ? "low" : k == 1 ? "medium" : "high", v, want,
                      g_fall_scale, static_cast<unsigned long long>(comp));
        }
    }
}

std::atomic<float> g_npc_scale{1.0f};
std::atomic<double> g_shield_until{-1e12};
std::atomic<bool> g_npc_dirty{false};
uintptr_t s_nd_comp = 0;
float s_nd_orig = 1.0f, s_nd_ours = std::numeric_limits<float>::quiet_NaN();
double s_nd_next = 0.0;
std::atomic<uint64_t> g_nd_writes{0};
std::atomic<float> g_nd_game{-1.0f}, g_nd_now{-1.0f};
void npc_damage_tick(double now) {
    if (now < s_nd_next && !g_npc_dirty.exchange(false)) return;
    s_nd_next = now + 1000.0;
    const double shield = g_shield_until.load(std::memory_order_relaxed);
    if (now < shield && shield < s_nd_next) s_nd_next = shield;
    const float scale = now < shield ? 0.0f : g_npc_scale.load(std::memory_order_relaxed);
    const uintptr_t actor = player_actor();
    uintptr_t comp = 0;
    if (!actor || !rd(actor + 0x60, &comp) || !comp) return;
    if (comp != s_nd_comp) {
        s_nd_comp = comp;
        s_nd_ours = std::numeric_limits<float>::quiet_NaN();
    }
    float v = 0.0f;
    if (!rd(comp + 0x164, &v) || !std::isfinite(v)) return;
    if (!(v == s_nd_ours)) s_nd_orig = v;
    g_nd_game.store(s_nd_orig, std::memory_order_relaxed);
    g_nd_now.store(v, std::memory_order_relaxed);
    if (s_nd_orig < 0.0f) {
        static bool told = false;
        if (!told) {
            told = true;
            log::info("[fps] NpcDamage: the game's value is %.3f (negative: its meaning not known), left as it is", s_nd_orig);
        }
        return;
    }
    const float want = s_nd_orig * scale;
    if (v == want) {
        s_nd_ours = want;
        return;
    }
    __try {
        *reinterpret_cast<float*>(comp + 0x164) = want;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    s_nd_ours = want;
    g_nd_now.store(want, std::memory_order_relaxed);
    const uint64_t n = g_nd_writes.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 12 || n % 100 == 0)
        log::info("[fps] NpcDamage: the damage John takes from NPCs x%.3f -> x%.3f (the game's x%.3f, scaled x%.2f; component %#llx)", v, want, s_nd_orig,
                  scale, static_cast<unsigned long long>(comp));
}

}

const char kPromptUse[] = "UseContextPromptStrip", kPromptHud[] = "HudPromptStrip", kPromptUi[] = "UIPromptStrip";
int g_w_prompt[3] = {-1, -1, -1};
std::atomic<bool> g_prompt_yield{true};
std::atomic<uint32_t> g_prompt_mask{11};
std::atomic<uint32_t> g_prompt_last{0};
std::atomic<uint64_t> g_prompt_yields{0};
uint32_t prompt_state(std::string* names = nullptr) {
    uint32_t s = 0;
    for (int i = 0; i < 3; ++i) {
        uint64_t v = 0, t = 0;
        if (g_w_prompt[i] >= 0 && api::watched(g_w_prompt[i], &v, &t) && api::script_ticks() <= t + 30 && (v & 0xff)) s |= 1u << i;
    }
    if (locate::rva(locate::What::ScriptUseContexts)) {
        uintptr_t pool = 0;
        if (rd(locate::addr(locate::What::ScriptUseContexts), &pool) && pool) {
            for (int i = 0; i < 24; ++i) {
                const uintptr_t e = pool + 0x2d8 + static_cast<uintptr_t>(i) * 0xf0;
                uint8_t f = 0;
                if (!rd(e + 0xe8, &f) || !(f & 1)) continue;
                if (f & 0x40) s |= 8;
                if (names) {
                    char nm[40] = {};
                    for (int k = 0; k < 39; ++k) {
                        char c = 0;
                        if (!rd(e + static_cast<uintptr_t>(k), &c) || !c) break;
                        nm[k] = (c >= 32 && c < 127) ? c : '?';
                    }
                    char b[80];
                    std::snprintf(b, sizeof(b), "%s%s (flags %02x)", names->empty() ? "" : ", ", nm, f);
                    *names += b;
                }
            }
        }
    }
    return s;
}
void prompt_watch(double now) {
    static double next = 0.0;
    if (now < next) return;
    next = now + 100.0;
    std::string names;
    const uint32_t s = prompt_state(&names);
    if (s != g_prompt_last.exchange(s)) {
        static int logged = 0;
        if (++logged <= 200)
            log::info("[fps] prompts: use strip %u, hud strip %u, ui strip %u, script contexts %u%s%s", s & 1, (s >> 1) & 1, (s >> 2) & 1, (s >> 3) & 1,
                      names.empty() ? "" : ": ", names.c_str());
    }
}
std::string prompt_text() {
    std::string names;
    const uint32_t s = prompt_state(&names);
    char b[200];
    std::snprintf(b, sizeof(b), "prompts: use strip %u, hud strip %u, ui strip %u, script contexts %u | yield %d mask %u, yields %llu | ", s & 1, (s >> 1) & 1,
                  (s >> 2) & 1, (s >> 3) & 1, g_prompt_yield.load() ? 1 : 0, g_prompt_mask.load(), static_cast<unsigned long long>(g_prompt_yields.load()));
    return b + names;
}
void damage_ticks(double now) {
    fall_damage_tick(now);
    npc_damage_tick(now);
    prompt_watch(now);
}

bool horse_set(int32_t mount, float min_speed, float jump_scale) {
    uintptr_t actor = 0, inner = 0, mover = 0;
    if (mount) actor = actor_of_handle(static_cast<uint32_t>(mount));
    if (actor && rd(actor + 0x88, &mover) && mover) inner = mover + 0x20;
    if (inner && inner == g_inner.load(std::memory_order_relaxed)) inner = 0;
    if (inner != g_h_inner.load(std::memory_order_relaxed) && inner)
        log::limited("horse.mount", 100, "[horse] the ridden horse: actor %#llx, its mover %#llx (the mover hook %s)", static_cast<unsigned long long>(actor),
                     static_cast<unsigned long long>(mover), g_hooked.load() ? "installed" : "NOT installed: no lift, no jump lift");
    g_h_actor.store(actor, std::memory_order_relaxed);
    g_h_min.store(inner && std::isfinite(min_speed) ? std::fmax(0.0f, min_speed) : 0.0f, std::memory_order_relaxed);
    g_h_jump.store(inner && std::isfinite(jump_scale) ? std::fmin(4.0f, std::fmax(1.0f, jump_scale)) : 1.0f, std::memory_order_relaxed);
    g_h_inner.store(inner, std::memory_order_relaxed);
    int gait = -1;
    uintptr_t ped = 0, K = 0, M = 0;
    if (actor && rd(actor + 0x38, &ped) && ped && rd(ped + 0xaa8, &K) && K && rd(K + 0x58, &M) && M) rd(M + 0x16f4, &gait);
    g_h_gait.store(gait, std::memory_order_relaxed);
    horse_fall_tick(actor, log::now_ms());
    return g_hooked.load(std::memory_order_relaxed) && inner != 0;
}
int horse_gait() { return g_h_gait.load(std::memory_order_relaxed); }
bool horse_grounded() { return g_h_grounded.load(std::memory_order_relaxed); }
std::string horse_status() {
    char b[320];
    std::snprintf(b, sizeof(b), "horse: mover updates %llu, lifted %llu (last x%.2f), blocked %llu, jumps %llu (lifted %llu), fall damage x%.2f (writes %llu), "
                  "gait %d, min %.1f m/s, jump x%.2f",
                  static_cast<unsigned long long>(g_h_upd.load()), static_cast<unsigned long long>(g_h_lift_frames.load()), g_h_last_k.load(),
                  static_cast<unsigned long long>(g_h_blocks.load()), static_cast<unsigned long long>(g_h_jumps.load()),
                  static_cast<unsigned long long>(g_h_jumps_lifted.load()), g_h_fall, static_cast<unsigned long long>(g_hf_writes.load()),
                  g_h_gait.load(), g_h_min.load(), g_h_jump.load());
    return b;
}

void set_npc_damage(float scale, bool save) {
    scale = std::fmin(1.0f, std::fmax(0.0f, scale));
    g_npc_scale.store(scale, std::memory_order_relaxed);
    g_npc_dirty.store(true, std::memory_order_relaxed);
    log::info("[fps] [Controls] NpcDamage %.2f: the damage John takes from NPCs x%.2f of the game's (1 = the game's own, 0 = none)", scale, scale);
    if (save) {
        char b[16];
        std::snprintf(b, sizeof(b), "%.2f", scale);
        config::set("Controls", "NpcDamage", b);
    }
}
float npc_damage() { return g_npc_scale.load(std::memory_order_relaxed); }

void install() {
    {
        g_w_prompt[0] = api::watch_native(0xB1FDB70Du, reinterpret_cast<uint64_t>(kPromptUse), 1);
        g_w_prompt[1] = api::watch_native(0xB1FDB70Du, reinterpret_cast<uint64_t>(kPromptHud), 1);
        g_w_prompt[2] = api::watch_native(0xB1FDB70Du, reinterpret_cast<uint64_t>(kPromptUi), 1);
        g_prompt_yield = config::get_bool("Controls", "JumpYieldsToPrompts", true);
        const int m = config::get_int("Controls", "JumpPromptMask", 11);
        g_prompt_mask = static_cast<uint32_t>(m < 0 ? 0 : m > 15 ? 15 : m);
        log::info("[fps] [Controls] JumpYieldsToPrompts %d (mask %u; watches %d %d %d; the script contexts' pool %s)", g_prompt_yield.load() ? 1 : 0,
                  g_prompt_mask.load(), g_w_prompt[0], g_w_prompt[1], g_w_prompt[2],
                  locate::rva(locate::What::ScriptUseContexts) ? "read" : "absent");
    }
    set_npc_damage(static_cast<float>(config::get_float("Controls", "NpcDamage", 1.0)), false);
    g_fall_scale = std::fmin(1.0f, std::fmax(0.0f, static_cast<float>(config::get_float("Controls", "FallDamage", 1.0))));
    log::info("[fps] [Controls] FallDamage %.2f: John's fall damage x%.2f of the game's (1 = the game's own, 0 = none)", g_fall_scale, g_fall_scale);
    g_h_fall = std::fmin(1.0f, std::fmax(0.0f, static_cast<float>(config::get_float("Horse", "HorseFallDamage", 1.0))));
    log::info("[horse] [Horse] HorseFallDamage %.2f: the ridden horse's fall damage x%.2f of the game's (1 = the game's own)", g_h_fall, g_h_fall);
    if (!config::get_bool("Controls", "FpsMove", true)) {
        log::info("[fps] [Controls] FpsMove off: the game's own movement");
        return;
    }
    g_ramp_ms = std::fmin(500.0f, std::fmax(0.0f, static_cast<float>(config::get_float("Controls", "FpsRampMs", 60.0))));
    g_stop_ms = std::fmin(2000.0f, std::fmax(0.0f, static_cast<float>(config::get_float("Controls", "FpsStopMs", 500.0))));
    g_jump_on = config::get_bool("Controls", "FpsJump", true);
    g_jump_v0 = std::fmin(12.0f, std::fmax(1.0f, static_cast<float>(config::get_float("Controls", "FpsJumpSpeed", 6.0))));
    g_sprint_jump = std::fmin(4.0f, std::fmax(1.0f, static_cast<float>(config::get_float("Controls", "FpsSprintJump", 2.0))));
    g_jump_g = std::fmin(60.0f, std::fmax(5.0f, static_cast<float>(config::get_float("Controls", "FpsJumpGravity", 29.0))));
    g_jump_h = std::fmin(2.0f, std::fmax(0.2f, static_cast<float>(config::get_float("Controls", "FpsJumpHeight", 1.2))));
    g_jump_reach = std::fmin(3.0f, std::fmax(0.0f, static_cast<float>(config::get_float("Controls", "FpsJumpProbeReach", 1.2))));
    g_plat_on = config::get_bool("XR", "RoomScalePlatform", true);
    const uintptr_t f = locate::addr(locate::What::MoverUpdate);
    uint8_t head[sizeof(kMoverUpdHead)] = {};
    DWORD64 image = 0;
    PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(static_cast<DWORD64>(f), &image, nullptr);
    if (!f || !locate::rva(locate::What::ColliderVel) || !raw(f, head, sizeof(head)) || std::memcmp(head, kMoverUpdHead, sizeof(head)) != 0 || !fn || image + fn->BeginAddress != f) {
        log::warn("[fps] [Controls] FpsMove: the mover update at +%llx is not the known code: off (the game's own movement)",
                  static_cast<unsigned long long>(locate::rva(locate::What::MoverUpdate)));
        return;
    }
    if (!hooks::install("fps_move MoverUpdate", reinterpret_cast<void*>(f), &hk_upd, &o_upd)) return;
    g_hooked = true;
    log::info("[fps] [Controls] FpsMove on (the port): on foot John moves by the stick in the headset's frame, at once (ramp %.0f ms, "
              "the stop held %.0f ms); the mover update +%llx hooked",
              g_ramp_ms, g_stop_ms, static_cast<unsigned long long>(locate::rva(locate::What::MoverUpdate)));
    log::info("[fps] [Controls] FpsJump %d: the jump's press lifts him at once (%.2f m high, the lift %.1f m/s, gravity %.1f), the game's own "
              "jump where a probe finds something within %.1f m ahead (its vault, its climb)",
              g_jump_on.load() ? 1 : 0, g_jump_h.load(), g_jump_v0.load(), g_jump_g.load(), g_jump_reach.load());
}

bool hooked() { return g_hooked.load(std::memory_order_relaxed); }

bool stick_moving(double now) {
    return g_moving.load(std::memory_order_relaxed) && now - g_frame_ms.load(std::memory_order_relaxed) < 250.0;
}

void set_glue(bool active, float vx, float vz, double now) {
    if (!g_hooked.load(std::memory_order_relaxed)) return;
    if (!active) {
        g_glue_on.store(false, std::memory_order_relaxed);
        return;
    }
    const uintptr_t actor = player_actor();
    uintptr_t mover = 0, ped = 0, K = 0, L = 0;
    int32_t ledge = 0;
    if (!actor || !rd(actor + 0x88, &mover) || !mover ||
        (rd(actor + 0x38, &ped) && ped && rd(ped + 0xaa8, &K) && K && rd(K + 0x48, &L) && L && rd(L + 0xf8, &ledge) && ledge != 0)) {
        g_glue_on.store(false, std::memory_order_relaxed);
        return;
    }
    g_glue_frames.fetch_add(1, std::memory_order_relaxed);
    g_gvx.store(vx, std::memory_order_relaxed);
    g_gvz.store(vz, std::memory_order_relaxed);
    g_inner.store(mover + 0x20, std::memory_order_relaxed);
    g_glue_ms.store(now, std::memory_order_relaxed);
    g_glue_on.store(true, std::memory_order_relaxed);
}

void set_frame(bool active, float fwd, float right, float heading_deg, double now) {
    fall_damage_tick(now);
    npc_damage_tick(now);
    if (!g_hooked.load(std::memory_order_relaxed)) return;
    if (active && g_jump_on.load(std::memory_order_relaxed)) probe_tick(heading_deg, now);
    g_frames.fetch_add(1, std::memory_order_relaxed);
    const float dt = static_cast<float>(std::fmin(0.1, std::fmax(0.0, (now - s_last_ms) * 0.001)));
    s_last_ms = now;
    const bool moving = active && (fwd * fwd + right * right) > 1e-4f;
    if (moving) {
        if (now - s_last_move_ms > 1000.0) g_moves.fetch_add(1, std::memory_order_relaxed);
        s_last_move_ms = now;
    }
    const bool drive = active && (moving || now - s_last_move_ms < g_stop_ms);
    g_moving.store(moving, std::memory_order_relaxed);
    if (!drive) {
        if (s_was_active) g_handoffs.fetch_add(1, std::memory_order_relaxed);
        s_was_active = false;
        s_vx = s_vz = 0.0f;
        g_active.store(false, std::memory_order_relaxed);
        return;
    }
    const uintptr_t actor = player_actor();
    uintptr_t mover = 0;
    if (!actor || !rd(actor + 0x88, &mover) || !mover) {
        g_active.store(false, std::memory_order_relaxed);
        return;
    }
    uintptr_t ped = 0, K = 0, L = 0;
    int32_t ledge = 0;
    if (rd(actor + 0x38, &ped) && ped && rd(ped + 0xaa8, &K) && K && rd(K + 0x48, &L) && L && rd(L + 0xf8, &ledge) && ledge != 0) {
        g_ledge_frames.fetch_add(1, std::memory_order_relaxed);
        if (s_was_active) g_handoffs.fetch_add(1, std::memory_order_relaxed);
        s_was_active = false;
        s_vx = s_vz = 0.0f;
        g_active.store(false, std::memory_order_relaxed);
        return;
    }
    const float h = heading_deg * 0.0174532925f, sh = std::sin(h), ch = std::cos(h);
    const float tx = -fwd * sh + right * ch, tz = -fwd * ch - right * sh;
    if (!s_was_active) {
        s_vx = s_vz = 0.0f;
    }
    const float k = g_ramp_ms > 0.5f ? 1.0f - std::exp(-dt * 1000.0f / g_ramp_ms) : 1.0f;
    s_vx += (tx - s_vx) * k;
    s_vz += (tz - s_vz) * k;
    g_vx.store(s_vx, std::memory_order_relaxed);
    g_vz.store(s_vz, std::memory_order_relaxed);
    g_inner.store(mover + 0x20, std::memory_order_relaxed);
    g_frame_ms.store(now, std::memory_order_relaxed);
    g_active.store(true, std::memory_order_relaxed);
    s_was_active = true;
}

std::string status() {
    char b[1024];
    const size_t n0 = static_cast<size_t>(std::snprintf(b, sizeof(b), "kick ledge assist (kicks %llu, presses %llu, the game took %llu / %llu) | fall damage x%.2f (writes %llu) | "
                                                        "NPC damage x%.2f (the game's x%.3f, in the component x%.3f, writes %llu) | ",
                                                        static_cast<unsigned long long>(g_assist_kicks.load()),
                                                        static_cast<unsigned long long>(g_assist_pulses.load()),
                                                        static_cast<unsigned long long>(g_assist_took.load()),
                                                        static_cast<unsigned long long>(g_hop_game_took.load()), g_fall_scale,
                                                        static_cast<unsigned long long>(g_fd_writes.load()), g_npc_scale.load(), g_nd_game.load(),
                                                        g_nd_now.load(), static_cast<unsigned long long>(g_nd_writes.load())));
    std::snprintf(b + n0, sizeof(b) - n0, "fps move %d (frames %llu, moves %llu, updates driven %llu, hand-offs %llu, ledge frames %llu, now %d v %.2f %.2f, "
                  "game's step %.4f %.4f) | room glue (frames %llu, updates %llu, on %d v %.2f %.2f) | jump %d (the mod's %llu, the game's %llu, in the air %llu; last %.2f m %.2f s; probes %llu, hits %llu)",
                  g_hooked.load() ? 1 : 0, static_cast<unsigned long long>(g_frames.load()), static_cast<unsigned long long>(g_moves.load()),
                  static_cast<unsigned long long>(g_driven.load()), static_cast<unsigned long long>(g_handoffs.load()),
                  static_cast<unsigned long long>(g_ledge_frames.load()), g_active.load() ? 1 : 0, g_vx.load(), g_vz.load(), g_game_v[0].load(),
                  g_game_v[2].load(), static_cast<unsigned long long>(g_glue_frames.load()),
                  static_cast<unsigned long long>(g_glue_driven.load()), g_glue_on.load() ? 1 : 0, g_gvx.load(), g_gvz.load(),
                  g_jump_on.load() ? 1 : 0, static_cast<unsigned long long>(g_jumps.load()), static_cast<unsigned long long>(g_jump_game.load()),
                  static_cast<unsigned long long>(g_jump_busy_n.load()), g_hop_apex.load(), g_hop_air.load(),
                  static_cast<unsigned long long>(g_probes.load()), static_cast<unsigned long long>(g_probe_hits.load()));
    return b;
}

void set_climb(bool active, const float target[3], double now, const float* carry, float vmax) {
    if (!g_hooked.load(std::memory_order_relaxed)) return;
    if (!active || !target) {
        g_climb_on.store(false, std::memory_order_relaxed);
        return;
    }
    const uintptr_t actor = player_actor();
    uintptr_t mover = 0;
    if (!actor || !rd(actor + 0x88, &mover) || !mover) {
        g_climb_on.store(false, std::memory_order_relaxed);
        return;
    }
    for (int k = 0; k < 3; ++k) {
        g_climb_t[k].store(target[k], std::memory_order_relaxed);
        g_climb_carry[k].store(carry ? carry[k] : 0.0f, std::memory_order_relaxed);
    }
    g_climb_vmax.store(vmax, std::memory_order_relaxed);
    g_inner.store(mover + 0x20, std::memory_order_relaxed);
    g_climb_ms.store(now, std::memory_order_relaxed);
    g_climb_on.store(true, std::memory_order_relaxed);
}
bool climbing(double now) { return g_climb_on.load(std::memory_order_relaxed) && now - g_climb_ms.load(std::memory_order_relaxed) < 250.0; }
bool hop_busy() { return g_hop_busy.load(std::memory_order_relaxed); }
void set_sprinting(bool on) { g_sprinting.store(on, std::memory_order_relaxed); }
bool sprinting() { return g_sprinting.load(std::memory_order_relaxed); }
bool platform_carry(double* ax, double* az) {
    *ax = g_plat_acc[0].load(std::memory_order_relaxed);
    *az = g_plat_acc[1].load(std::memory_order_relaxed);
    return g_plat_on.load(std::memory_order_relaxed);
}
bool player_stamina(float* out) {
    const uintptr_t actor = player_actor();
    uintptr_t a = 0, b = 0, c = 0;
    float v = 0.0f;
    if (!actor || !rd(actor + 0x38, &a) || !a || !rd(a + 0xaa8, &b) || !b || !rd(b + 0x58, &c) || !c || !rd(c + 0x17b8, &v) ||
        !std::isfinite(v))
        return false;
    *out = v;
    return true;
}
bool move_velocity(float* vx, float* vz, double now) {
    const bool stick = g_active.load(std::memory_order_relaxed) && now - g_frame_ms.load(std::memory_order_relaxed) < 250.0;
    const bool glue = g_glue_on.load(std::memory_order_relaxed) && now - g_glue_ms.load(std::memory_order_relaxed) < 250.0;
    if (stick && g_moving.load(std::memory_order_relaxed)) {
        *vx = g_vx.load(std::memory_order_relaxed), *vz = g_vz.load(std::memory_order_relaxed);
        return true;
    }
    if (glue) {
        *vx = g_gvx.load(std::memory_order_relaxed), *vz = g_gvz.load(std::memory_order_relaxed);
        return true;
    }
    if (stick) {
        *vx = *vz = 0.0f;
        return true;
    }
    return false;
}
bool player_in_air() {
    const uintptr_t actor = player_actor();
    uintptr_t mover = 0;
    return actor && rd(actor + 0x88, &mover) && mover && in_air(mover);
}
bool player_place(float out[3]) {
    const uintptr_t actor = player_actor();
    uintptr_t mover = 0;
    return actor && rd(actor + 0x88, &mover) && mover && raw(mover + 0x70, out, 12);
}
void launch(float vx, float vy, float vz, float height) {
    if (!g_hooked.load(std::memory_order_relaxed)) return;
    const uintptr_t actor = player_actor();
    uintptr_t mover = 0;
    if (!actor || !rd(actor + 0x88, &mover) || !mover) return;
    g_climb_on.store(false, std::memory_order_relaxed);
    g_launch_vx.store(vx, std::memory_order_relaxed);
    g_launch_vz.store(vz, std::memory_order_relaxed);
    g_hop_v0.store(vy, std::memory_order_relaxed);
    g_hop_g.store(g_jump_g.load(std::memory_order_relaxed), std::memory_order_relaxed);
    g_hop_height.store(height > 0.0f ? height : 0.0f, std::memory_order_relaxed);
    g_inner.store(mover + 0x20, std::memory_order_relaxed);
    g_hop_actor.store(actor, std::memory_order_relaxed);
    g_launch_on.store(true, std::memory_order_relaxed);
    g_hop_busy.store(true, std::memory_order_relaxed);
    g_hop_req.store(true, std::memory_order_relaxed);
    log::info("[fps] launch: %.2f m/s out (%.2f %.2f), %.2f m/s up", std::sqrt(vx * vx + vz * vz), vx, vz, vy);
}
namespace {
bool s_assist_on = false, s_assist_took = false;
double s_assist_t0 = 0.0, s_assist_apex_ms = 0.0, s_pulse_until = -1e12, s_pulse_last = -1e12;
int s_pulses = 0;
int32_t s_as_state = -2;
uint8_t s_as_bits = 0xff;
int s_as_edge = -1;
float s_assist_y0 = 0.0f;
}
void ledge_assist(double now, double apex_ms) {
    if (!g_hooked.load(std::memory_order_relaxed)) return;
    s_assist_on = true;
    s_assist_took = false;
    s_assist_t0 = now;
    s_assist_apex_ms = apex_ms;
    s_pulse_until = s_pulse_last = -1e12;
    s_pulses = 0;
    s_as_state = -2;
    s_as_bits = 0xff;
    s_as_edge = -1;
    float p[3] = {};
    s_assist_y0 = player_place(p) ? p[1] : 0.0f;
    g_assist_kicks.fetch_add(1, std::memory_order_relaxed);
}
bool ledge_x(double now) {
    if (!s_assist_on) return false;
    const double t = now - s_assist_t0;
    const uintptr_t actor = player_actor();
    int32_t state = 0;
    uint8_t bits = 0;
    bool edge = false;
    const bool ok = ledge_read(actor, &state, &bits, &edge);
    float p[3] = {};
    const float dy = player_place(p) ? p[1] - s_assist_y0 : 0.0f;
    if (ok && (state != s_as_state || bits != s_as_bits || (edge ? 1 : 0) != s_as_edge)) {
        s_as_state = state, s_as_bits = bits, s_as_edge = edge ? 1 : 0;
        log::info("[climb] kick +%.0f ms: the game's ledge state %d, edge bits 0x%02x, edge near %d (%+.2f m over the kick)", t, state, bits,
                  edge ? 1 : 0, dy);
    }
    if (ok && state != 0 && !s_assist_took) {
        s_assist_took = true;
        g_assist_took.fetch_add(1, std::memory_order_relaxed);
        log::info("[climb] the game's climb took the kick (state %d, +%.0f ms, %d press(es) sent)", state, t, s_pulses);
    }
    if (ok && !s_assist_took && s_pulses < 2 && now - s_pulse_last > 250.0) {
        const bool game_edge = (bits & 1) != 0 || edge;
        const bool wall = now - s_probe_ms < kJumpProbeFreshMs && s_probe_hit && s_probe_dist <= g_jump_reach.load(std::memory_order_relaxed) + 0.05f;
        const bool apex = t >= s_assist_apex_ms - 60.0;
        if (game_edge || (s_pulses == 0 && apex && wall)) {
            ++s_pulses;
            s_pulse_last = now;
            s_pulse_until = now + 150.0;
            g_assist_pulses.fetch_add(1, std::memory_order_relaxed);
            log::info("[climb] kick +%.0f ms: the jump to the game for its climb (%s; %+.2f m over the kick, a wall %.2f m ahead)", t,
                      game_edge ? "its probe sees an edge" : "the arc's top, a wall ahead", dy, s_probe_hit ? s_probe_dist : -1.0f);
        }
    }
    if (t > 1500.0 || (t > 300.0 && !g_hop_busy.load(std::memory_order_relaxed) && now > s_pulse_until + 400.0)) {
        s_assist_on = false;
        log::info("[climb] kick over (+%.0f ms): %s (%d press(es) to the game, %+.2f m over the kick)", t,
                  s_assist_took ? "the game's climb took it" : "no climb from the game", s_pulses, dy);
    }
    return now < s_pulse_until;
}
bool jump_press(double now) {
    if (!g_hooked.load(std::memory_order_relaxed) || !g_jump_on.load(std::memory_order_relaxed)) return false;
    if (g_hop_busy.load(std::memory_order_relaxed)) {
        g_jump_busy_n.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    if (g_prompt_yield.load(std::memory_order_relaxed)) {
        const uint32_t s = prompt_state();
        if (s & g_prompt_mask.load(std::memory_order_relaxed)) {
            g_prompt_yields.fetch_add(1, std::memory_order_relaxed);
            log::info("[fps] jump: a prompt is up (signals %u, mask %u): the press is the game's X", s, g_prompt_mask.load());
            return false;
        }
    }
    const uintptr_t actor = player_actor();
    uintptr_t mover = 0, ped = 0, K = 0, L = 0;
    int32_t ledge = 0;
    if (!actor || !rd(actor + 0x88, &mover) || !mover) return false;
    if (rd(actor + 0x38, &ped) && ped && rd(ped + 0xaa8, &K) && K && rd(K + 0x48, &L) && L && rd(L + 0xf8, &ledge) && ledge != 0) return false;
    const bool fresh = now - s_probe_ms < kJumpProbeFreshMs;
    if (fresh && s_probe_hit && s_probe_dist <= g_jump_reach.load(std::memory_order_relaxed) + 0.05f) {
        g_jump_game.fetch_add(1, std::memory_order_relaxed);
        log::info("[fps] jump: something %.2f m ahead (a fence, a wall, a ledge): the game's own jump, vault or climb", s_probe_dist);
        return false;
    }
    const float jm = g_sprinting.load(std::memory_order_relaxed) ? g_sprint_jump.load(std::memory_order_relaxed) : 1.0f;
    g_hop_v0.store(g_jump_v0.load(std::memory_order_relaxed) * std::sqrt(jm), std::memory_order_relaxed);
    g_hop_g.store(g_jump_g.load(std::memory_order_relaxed), std::memory_order_relaxed);
    g_hop_height.store(g_jump_h.load(std::memory_order_relaxed) * jm, std::memory_order_relaxed);
    if (jm != 1.0f) log::info("[fps] jump: a sprint jump (x%.2f the height)", jm);
    g_inner.store(mover + 0x20, std::memory_order_relaxed);
    g_hop_actor.store(actor, std::memory_order_relaxed);
    g_hop_busy.store(true, std::memory_order_relaxed);
    g_hop_req.store(true, std::memory_order_relaxed);
    g_jumps.fetch_add(1, std::memory_order_relaxed);
    log::info("[fps] jump: the mod's (%.2f m high; the way ahead %s)", g_jump_h.load(), !fresh ? "not probed lately" : s_probe_hit ? "beyond reach" : "clear");
    return true;
}
std::string command(const std::vector<std::string>& t) {
    const std::string sub = t.size() >= 2 ? t[1] : "status";
    if (sub == "status") return status();
    if (sub == "prompts") {
        if (t.size() >= 4 && t[2] == "mask") g_prompt_mask = static_cast<uint32_t>(std::strtoul(t[3].c_str(), nullptr, 10) & 15u);
        if (t.size() >= 4 && t[2] == "yield") g_prompt_yield = t[3] == "on";
        return prompt_text();
    }
    if (sub == "npcdamage") {
        if (t.size() >= 3) set_npc_damage(std::strtof(t[2].c_str(), nullptr), false);
        char b[160];
        std::snprintf(b, sizeof(b), "NPC damage x%.2f (the game's x%.3f, in the component x%.3f, writes %llu)", g_npc_scale.load(), g_nd_game.load(), g_nd_now.load(),
                      static_cast<unsigned long long>(g_nd_writes.load()));
        return b;
    }
    if (!g_hooked.load()) return "ERROR FpsMove is not hooked";
    if (sub == "drive" && t.size() >= 5) {
        bool expected = false;
        if (!g_test_driving.compare_exchange_strong(expected, true)) return "ERROR already driving";
        DriveJob* j = new DriveJob{std::strtof(t[2].c_str(), nullptr), std::strtof(t[3].c_str(), nullptr), std::atof(t[4].c_str())};
        if (HANDLE th = CreateThread(nullptr, 0, drive_thread, j, 0, nullptr)) {
            CloseHandle(th);
            return "driving";
        }
        delete j;
        g_test_driving = false;
        return "ERROR no thread";
    }
    if (sub == "trace" && t.size() >= 4) {
        if (g_trace_on.load()) return "ERROR already tracing";
        if (!g_trace) g_trace = new (std::nothrow) TraceRow[kTraceMax];
        if (!g_trace) return "ERROR no memory";
        const uintptr_t actor = player_actor();
        uintptr_t mover = 0;
        if (!actor || !rd(actor + 0x88, &mover) || !mover) return "ERROR no player mover";
        TraceJob* job = new TraceJob{};
        job->seconds = std::atof(t[2].c_str());
        if (job->seconds <= 0 || job->seconds > 60) job->seconds = 10;
        wchar_t name[MAX_PATH] = {};
        MultiByteToWideChar(CP_UTF8, 0, t[3].c_str(), -1, name, MAX_PATH);
        log::path_in_game_dir(name, job->path, MAX_PATH);
        g_trace_actor = actor;
        g_inner = mover + 0x20;
        g_trace_n = 0;
        g_trace_on = true;
        if (HANDLE th = CreateThread(nullptr, 0, trace_thread, job, 0, nullptr)) {
            CloseHandle(th);
            return "tracing " + t[3];
        }
        g_trace_on = false;
        delete job;
        return "ERROR no thread";
    }
    if (sub == "jump") {
        if (t.size() >= 3) {
            const float h = std::strtof(t[2].c_str(), nullptr);
            const double t0 = log::now_ms();
            s_probe_req_ms = -1e12;
            const double before = s_probe_ms;
            while (log::now_ms() - t0 < 600.0 && s_probe_ms == before) {
                probe_tick(h, log::now_ms());
                Sleep(5);
            }
        }
        const bool ours = jump_press(log::now_ms());
        char b[160];
        std::snprintf(b, sizeof(b), "%s (the probe: hit %d at %.2f m)", ours ? "the mod's jump" : "the game's jump (X)", s_probe_hit ? 1 : 0,
                      s_probe_hit ? s_probe_dist : 0.0f);
        return b;
    }
    if (sub == "probe" && t.size() >= 3) {
        probe_tick(std::strtof(t[2].c_str(), nullptr), log::now_ms());
        char b[160];
        std::snprintf(b, sizeof(b), "probe: hit %d at %.2f m, %.0f ms old", s_probe_hit ? 1 : 0, s_probe_dist, log::now_ms() - s_probe_ms);
        return b;
    }
    if (sub == "hold" && t.size() >= 4) {
        float p0[3];
        if (!player_place(p0)) return "ERROR no player";
        struct HoldJob {
            float target[3];
            double ms;
        };
        HoldJob* j = new HoldJob{{p0[0], p0[1] + std::strtof(t[2].c_str(), nullptr), p0[2]}, std::atof(t[3].c_str()) * 1000.0};
        HANDLE th = CreateThread(
            nullptr, 0,
            [](void* p) -> DWORD {
                HoldJob* j = static_cast<HoldJob*>(p);
                const double t0 = log::now_ms();
                while (log::now_ms() - t0 < j->ms) {
                    set_climb(true, j->target, log::now_ms());
                    Sleep(8);
                }
                set_climb(false, nullptr, log::now_ms());
                float q[3] = {};
                player_place(q);
                log::info("[fps] hold over: let go %.2f m over the target's ground", q[1] - (j->target[1]));
                delete j;
                return 0;
            },
            j, 0, nullptr);
        if (!th) {
            delete j;
            return "ERROR no thread";
        }
        CloseHandle(th);
        return "holding";
    }
    if (sub == "launch" && t.size() >= 5) {
        launch(std::strtof(t[2].c_str(), nullptr), std::strtof(t[3].c_str(), nullptr), std::strtof(t[4].c_str(), nullptr),
               t.size() >= 6 ? std::strtof(t[5].c_str(), nullptr) : 0.0f);
        return "launched";
    }
    if (sub == "hop") {
        if (t.size() >= 3) g_hop_v0 = std::strtof(t[2].c_str(), nullptr);
        if (t.size() >= 4) g_hop_g = std::strtof(t[3].c_str(), nullptr);
        g_hop_height = t.size() >= 5 ? std::strtof(t[4].c_str(), nullptr) : 0.0f;
        if (!(g_hop_v0.load() > 0.0f && g_hop_v0.load() < 15.0f && g_hop_g.load() > 1.0f && g_hop_g.load() < 60.0f)) return "ERROR v0 0-15, g 1-60";
        const uintptr_t actor = player_actor();
        uintptr_t mover = 0;
        if (!actor || !rd(actor + 0x88, &mover) || !mover) return "ERROR no player mover";
        g_inner = mover + 0x20;
        g_hop_req = true;
        char b[160];
        std::snprintf(b, sizeof(b), "hop v0 %.2f g %.2f (last: %.2f m, %.2f s; hops %llu, over %llu)", g_hop_v0.load(), g_hop_g.load(),
                      g_hop_apex.load(), g_hop_air.load(), static_cast<unsigned long long>(g_hops.load()),
                      static_cast<unsigned long long>(g_hop_lands.load()));
        return b;
    }
    return "ERROR usage: fps drive <fwd m/s> <right m/s> <ms> | trace <seconds> <file> | hop [v0] [g] | status";
}

bool shove(uintptr_t actor, float vx, float vz, float vy, float ms) {
    if (!g_hooked.load(std::memory_order_relaxed) || !actor || !std::isfinite(vx) || !std::isfinite(vz) || !std::isfinite(vy)) return false;
    uintptr_t mover = 0;
    if (!rd(actor + 0x88, &mover) || !mover) return false;
    const uintptr_t inner = mover + 0x20;
    if (inner == g_inner.load(std::memory_order_relaxed)) return false;
    const double t = log::now_ms();
    std::lock_guard lk(g_shove_mu);
    int slot = -1;
    for (int i = 0; i < kShoves; ++i) {
        if (g_shove[i].inner == inner) {
            slot = i;
            break;
        }
        if (!g_shove[i].inner && slot < 0) slot = i;
    }
    if (slot < 0) return false;
    Shove& s = g_shove[slot];
    const bool fresh = s.inner == 0;
    s = Shove{};
    s.inner = inner;
    s.actor = actor;
    s.vx = vx;
    s.vz = vz;
    s.vy = vy > 0.0f ? vy : 0.0f;
    s.t0 = t;
    s.until = t + (ms > 10.0f ? ms : 10.0f);
    if (fresh) g_shove_live.fetch_add(1, std::memory_order_relaxed);
    g_shoves_begun.fetch_add(1, std::memory_order_relaxed);
    return true;
}
bool shoving(uintptr_t actor) {
    if (!actor) return false;
    std::lock_guard lk(g_shove_mu);
    for (const Shove& s : g_shove)
        if (s.inner && s.actor == actor) return true;
    return false;
}
void dash(float vx, float vz, float ms, double now) {
    if (!g_hooked.load(std::memory_order_relaxed) || !std::isfinite(vx) || !std::isfinite(vz)) return;
    g_dash_vx.store(vx, std::memory_order_relaxed);
    g_dash_vz.store(vz, std::memory_order_relaxed);
    g_dash_until.store(now + ms, std::memory_order_relaxed);
    log::info("[strike] the lunge: %.1f m/s for %.0f ms", std::sqrt(vx * vx + vz * vz), ms);
}
void dash_end() { g_dash_until.store(0.0, std::memory_order_relaxed); }
void shield(double until_ms) {
    if (!std::isfinite(until_ms)) return;
    g_shield_until.store(until_ms, std::memory_order_relaxed);
    g_npc_dirty.store(true, std::memory_order_relaxed);
}
void air_push(float vx, float vz, double now, float ms) {
    if (!g_hooked.load(std::memory_order_relaxed) || !std::isfinite(vx) || !std::isfinite(vz)) return;
    const float t = std::isfinite(ms) ? (ms < 30.0f ? 30.0f : ms > 600.0f ? 600.0f : ms) : 350.0f;
    g_push_vx.store(vx, std::memory_order_relaxed);
    g_push_vz.store(vz, std::memory_order_relaxed);
    g_push_flew.store(false, std::memory_order_relaxed);
    g_push_until.store(now + t, std::memory_order_relaxed);
    log::info("[strike] the flying kick's push: %.1f m/s for up to %.0f ms (%.2f m)", std::sqrt(vx * vx + vz * vz), t,
              std::sqrt(vx * vx + vz * vz) * t / 1000.0f);
}
std::string shove_status() {
    char b[240];
    std::snprintf(b, sizeof(b), "mover: hooked %d, shoves begun %llu, live %d, seen %llu, never seen %llu, flown %llu; dash frames %llu, air push frames %llu",
                  g_hooked.load() ? 1 : 0, static_cast<unsigned long long>(g_shoves_begun.load()), g_shove_live.load(),
                  static_cast<unsigned long long>(g_shoves_seen.load()), static_cast<unsigned long long>(g_shoves_unseen.load()),
                  static_cast<unsigned long long>(g_shoves_flown.load()), static_cast<unsigned long long>(g_dash_frames.load()),
                  static_cast<unsigned long long>(g_push_frames.load()));
    return b;
}

}
