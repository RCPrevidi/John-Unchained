#include "core/climb.h"
#include "core/climb_press.h"
#include "core/wall_hand.h"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "common/rdrvr_api.h"
#include "core/api.h"
#include "core/body.h"
#include "core/camera_lever.h"
#include "core/config.h"
#include "core/controls.h"
#include "core/dual.h"
#include "core/fps_move.h"
#include "core/controllers.h"
#include "core/hands.h"
#include "core/horse_hold.h"
#include "core/horses.h"
#include "core/ladder.h"
#include "core/ladder_vault.h"
#include "core/holster.h"
#include "core/log.h"
#include "core/menu.h"
#include "core/npc_grab.h"
#include "core/offhand.h"
#include "core/physics.h"
#include "core/pose.h"

namespace rdrvr::climb {
namespace {

std::atomic<bool> g_on{true};
float g_reach = 0.20f;
float g_near = 0.45f;
float g_kick_h = 1.8f;
float g_kick_d = 0.0f;
float g_gravity = 29.0f;
constexpr double kAnswerMs = 220.0;
uint64_t f32bits(float f) {
    uint32_t u = 0;
    std::memcpy(&u, &f, 4);
    return u;
}
uint64_t pack2(float a, float b) { return f32bits(a) | (f32bits(b) << 32); }

enum Ray { kEyePalm, kPalmFace, kPalmDown, kPalmFwd, kRays };
const char* const kRayName[kRays] = {"eyes-palm", "palm facing", "palm down", "palm forward"};
struct RayAnswer {
    double ms = -1e12;
    bool hit = false;
    float dist = 1e9f;
    float point[3] = {};
    float from[3] = {};
};
struct HandProbe {
    uint64_t req = 0;
    double req_ms = -1e12;
    int ray = 0, next = 0;
    float from[3] = {}, palm_d = 0.0f;
    RayAnswer ans[kRays];
};
HandProbe g_probe[2];
Press g_press[2];
bool g_need_trigger = true;
bool g_wanted_trig[2] = {false, false}, g_taken[2] = {false, false};
constexpr float kRaisedBelowEye = 0.45f;
std::atomic<uint64_t> g_passed{0};
float g_press_best[2] = {1e9f, 1e9f};
bool g_wanted[2] = {false, false};
struct Hold {
    bool on = false;
    double since = 0.0;
    float anchor[3] = {};
    float john0[3] = {};
    float local0[3] = {};
    float rot0[4] = {0, 0, 0, 1};
    bool alone = false;
    bool ladder = false;
    ladder::Rung rung;
    float palm0[3] = {};
    uint32_t horse = 0;
    float at[3] = {}, anchor0[3] = {};
};
constexpr float kLadderApart = 0.45f;
std::atomic<uint64_t> g_rungs{0};
bool g_ladder_vault = true;
ladder::Vault g_vault;
bool g_vault_said = false;
bool g_find_plain = false;
Hold g_hold[2];
int g_lead = -1;
std::atomic<bool> g_holding{false};
std::atomic<uint64_t> g_grabs{0}, g_kicks{0}, g_probes{0}, g_touches{0}, g_lets{0}, g_misses{0};

bool hand_empty(int c, const RdrvrActorState& st) {
    if (c == controls::gun_hand() && st.weapon >= 0) return false;
    const dual::State ds = dual::state();
    if (ds.on && ds.ctrl == c) return false;
    return !holster::grip_wanted(c) && !holster::grip_consumed(c) && !physics::holding(c) && !offhand::held(c);
}
bool able(const RdrvrActorState& st) {
    if (!g_on.load(std::memory_order_relaxed) || !fps_move::hooked() || menu::visible()) return false;
    return st.actor && !(st.flags & (RDRVR_ACTOR_MOUNTED | RDRVR_ACTOR_DRIVING | RDRVR_ACTOR_IN_COVER));
}
bool palm_of(const body::BodyPoints& bp, int c, float out[3]) {
    for (int j = 0; j < 2; ++j) {
        if (bp.ctrl[j] != c || !bp.hand_ok[j]) continue;
        for (int k = 0; k < 3; ++k) out[k] = bp.hand[j][k] - bp.target_rot[j][k * 3 + 2] * 0.08f;
        return true;
    }
    return false;
}
bool local_world(const body::BodyPoints& bp, const float local[3], const float rot[4], float out[3]) {
    float wr[9];
    return bp.cam_ok && camera_lever::local_to_world(bp.cam, local, rot, out, wr);
}
void probe_tick(int c, const body::BodyPoints& bp, const hands::Hand& h, double now) {
    HandProbe& p = g_probe[c];
    if (p.req) {
        RdrvrNativeResult r{};
        if (api::wait_native(p.req, &r, 0)) {
            p.req = 0;
            RayAnswer& a = p.ans[p.ray];
            a.ms = p.req_ms;
            a.hit = false;
            a.dist = 1e9f;
            if ((r.value & 0xff) != 0) {
                float d2 = 0.0f;
                for (int k = 0; k < 3; ++k) d2 += (r.vec[k] - p.from[k]) * (r.vec[k] - p.from[k]);
                const float hd = std::sqrt(d2);
                if (std::isfinite(hd)) {
                    a.hit = true;
                    a.dist = p.ray == kEyePalm ? std::fmax(0.0f, hd - p.palm_d) : hd;
                    std::memcpy(a.point, r.vec, sizeof(a.point));
                    std::memcpy(a.from, p.from, sizeof(a.from));
                    if (a.dist <= g_reach) g_touches.fetch_add(1, std::memory_order_relaxed);
                }
            }
        } else if (now - p.req_ms > 500.0) {
            api::cancel_op(p.req);
            p.req = 0;
        }
    }
    if (p.req || !bp.cam_ok) return;
    float palm[3];
    if (!palm_of(bp, c, palm)) return;
    RdrvrActorState st{};
    if (!api::actor_state(&st) || !st.actor) return;
    float wp[3], wr[9];
    const bool axes = h.grip_valid && bp.cam_ok && camera_lever::local_to_world(bp.cam, h.grip_pos, h.grip_rot, wp, wr);
    const int ray = p.next;
    p.next = (p.next + 1) % kRays;
    float from[3], dir[3], len = g_near;
    if (ray == kEyePalm) {
        const float* eye = bp.cam + 12;
        float l = 0.0f;
        for (int k = 0; k < 3; ++k) {
            dir[k] = palm[k] - eye[k];
            l += dir[k] * dir[k];
        }
        l = std::sqrt(l);
        if (!(l > 0.05f) || l > 2.5f) return;
        for (int k = 0; k < 3; ++k) from[k] = eye[k], dir[k] /= l;
        p.palm_d = l;
        len = l + g_near;
    } else {
        if (ray != kPalmDown && !axes) return;
        for (int k = 0; k < 3; ++k) from[k] = palm[k];
        for (int k = 0; k < 3; ++k) {
            dir[k] = ray == kPalmDown ? (k == 1 ? -1.0f : 0.0f) : ray == kPalmFace ? (c == 1 ? -wr[k * 3 + 0] : wr[k * 3 + 0]) : -wr[k * 3 + 2];
        }
    }
    float to[3];
    for (int k = 0; k < 3; ++k) to[k] = from[k] + dir[k] * len;
    std::memcpy(p.from, from, sizeof(p.from));
    const uint64_t args[7] = {0, pack2(from[0], from[1]), f32bits(from[2]), pack2(to[0], to[1]), f32bits(to[2]),
                              static_cast<uint64_t>(static_cast<uint32_t>(st.actor)), 0};
    p.req = api::queue_native(0x720F2CA7u, args, 7, 1);
    p.req_ms = now;
    p.ray = ray;
    g_probes.fetch_add(1, std::memory_order_relaxed);
}
float closest(int c, double now, float point[3], int* ray) {
    float best = 1e9f;
    for (int r = 0; r < kRays; ++r) {
        const RayAnswer& a = g_probe[c].ans[r];
        if (a.hit && now - a.ms < kAnswerMs && a.dist < best) {
            best = a.dist;
            if (point) std::memcpy(point, a.point, sizeof(a.point));
            if (ray) *ray = r;
        }
    }
    return best;
}
bool g_horse_on = true, g_horse_mount = true;
float g_horse_swing_ms = 500.0f;
constexpr float kHorseReachOut = 1.2f;
constexpr double kHorseWaitMs = 800.0;
constexpr float kHorseMoves = 1.5f;
constexpr float kHorseApart = 0.60f;
constexpr float kHorseLost = 1.8f;
constexpr double kHorseLostMs = 500.0, kHorseSafeMs = 1500.0, kHorseMountMs = 1500.0;
horse_hold::Mount g_mount;
struct Swing {
    int phase = 0;
    uint32_t horse = 0;
    double t0 = 0.0;
    float from[3] = {};
};
Swing g_swing;
std::atomic<float> g_swing_pub{-1.0f};
bool g_after[2] = {false, false};
bool g_reaching[2] = {false, false};
double g_safe_until = 0.0, g_shield_ms = 0.0, g_lost_ms = 0.0;
bool g_safe = false;
bool g_was_off = false;
uint64_t g_was_req = 0;
std::atomic<uint64_t> g_horse_grabs{0}, g_horse_mounts{0}, g_horse_refused{0};
void safe_set(const RdrvrActorState& st, bool on) {
    const uint64_t a[2] = {static_cast<uint32_t>(st.actor), on ? 0u : 1u};
    if (on) {
        g_was_off = false;
        g_was_req = api::queue_native(0x9CD3385Eu, a, 1);
    } else if (g_was_off) {
        g_safe = false;
        log::info("[climb] a horse in his hand no more: John's bump reactions left off, as they were");
        return;
    }
    api::queue_native(0xC52B5F18u, a, 2);
    api::queue_native(0xEB7B0FAAu, a, 2);
    g_safe = on;
    log::info("[climb] a horse in his hand: John's bump reactions %s", on ? "off" : "on again");
}
void safe_tick(const RdrvrActorState& st, bool want, double now) {
    if (want) {
        g_safe_until = now + kHorseSafeMs;
        if (now - g_shield_ms > 250.0) g_shield_ms = now, fps_move::shield(g_safe_until);
    }
    RdrvrNativeResult r{};
    if (g_was_req && api::wait_native(g_was_req, &r, 0)) g_was_req = 0, g_was_off = !(r.value & 0xff);
    const bool on = now < g_safe_until;
    if (on != g_safe && st.actor) safe_set(st, on);
}
constexpr uint32_t kPassThrough = 0x61664EC0u;
uint32_t g_through[2] = {0, 0};
void through_set(uint32_t john, uint32_t horse, bool on) {
    const uint64_t a[3] = {john, horse, on ? 1u : 0u}, b[3] = {horse, john, on ? 1u : 0u};
    api::queue_native(kPassThrough, a, 3);
    api::queue_native(kPassThrough, b, 3);
    log::info("[climb] John and horse %u %s", horse, on ? "do not push each other: he holds it" : "collide again");
}
void through_tick(uint32_t john, uint32_t held, const float* place) {
    if (g_through[1]) {
        if (john && john != g_through[0]) g_through[0] = g_through[1] = 0;
        else if (g_through[1] != held) {
            horses::Horse h;
            float l[3];
            bool clear = held != 0 || !place || !horses::get(g_through[1], &h);
            if (!clear) horse_hold::to_local(h.frame, place, l), clear = horse_hold::clear_of(l);
            if (!clear) return;
            through_set(g_through[0], g_through[1], false);
            g_through[0] = g_through[1] = 0;
        }
    }
    if (held && john && !g_through[1]) {
        g_through[0] = john, g_through[1] = held;
        through_set(john, held, true);
    }
}
bool horse_coming() {
    return g_reaching[0] || g_reaching[1];
}

bool rebase(int c, const hands::Hand& h) {
    float john[3];
    if (!fps_move::player_place(john) || !h.grip_valid) return false;
    std::memcpy(g_hold[c].john0, john, sizeof(john));
    std::memcpy(g_hold[c].local0, h.grip_pos, sizeof(g_hold[c].local0));
    std::memcpy(g_hold[c].rot0, h.grip_rot, sizeof(g_hold[c].rot0));
    std::memcpy(g_hold[c].anchor0, g_hold[c].anchor, sizeof(g_hold[c].anchor0));
    return true;
}
std::mutex g_surf_mutex;
HoldSurface g_surf[2];
void publish_hold(int c, bool on, double now, int ray = -1) {
    HoldSurface s;
    if (on) {
        s.on = true;
        s.since = now;
        std::memcpy(s.point, g_hold[c].anchor, sizeof(s.point));
        if (g_hold[c].ladder) {
            const ladder::Rung& r = g_hold[c].rung;
            s.rung = true;
            std::memcpy(s.axis, r.axis, sizeof(s.axis));
            std::memcpy(s.n, r.n, sizeof(s.n));
            for (int k = 0; k < 3; ++k) s.from[k] = r.point[k] + r.n[k] * 0.5f;
            s.from_ok = s.n_ok = true;
            s.n_ms = now;
        } else if (ray >= 0 && ray < kRays) {
            std::memcpy(s.from, g_probe[c].ans[ray].from, sizeof(s.from));
            s.from_ok = true;
        }
    }
    std::lock_guard lock(g_surf_mutex);
    g_surf[c] = s;
}
void horse_place(int c, double now) {
    Hold& h = g_hold[c];
    horses::Horse o;
    if (!h.on || !h.horse || !horses::get(h.horse, &o)) return;
    horse_hold::to_world(o.frame, h.at, h.anchor);
    float l[3], n[3];
    horse_hold::normal(h.at, l);
    horse_hold::turn(o.frame, l, n);
    const bool calm = o.speed < kHorseMoves;
    std::lock_guard lock(g_surf_mutex);
    HoldSurface& s = g_surf[c];
    if (!s.on) return;
    std::memcpy(s.point, h.anchor, sizeof(s.point));
    std::memcpy(s.n, n, sizeof(s.n));
    if (calm && !s.n_ok) s.n_ms = now;
    s.n_ok = calm;
}
struct FaceProbe {
    int left = 0;
    uint64_t req[3] = {};
    double ms = 0.0;
    float point[3] = {}, d[3] = {}, back = 0.1f;
    bool have[3] = {};
    RdrvrNativeResult got[3] = {};
};
FaceProbe g_face[2];
void face_cancel(int c) {
    for (int i = 0; i < 3; ++i) {
        if (g_face[c].req[i]) api::cancel_op(g_face[c].req[i]);
        g_face[c].req[i] = 0;
        g_face[c].have[i] = false;
    }
    g_face[c].left = 0;
}
void face_send(int c, double now) {
    FaceProbe& f = g_face[c];
    RdrvrActorState st{};
    if (!api::actor_state(&st) || !st.actor) return;
    float u[3] = {-f.d[2], 0.0f, f.d[0]}, v[3];
    float l = std::sqrt(u[0] * u[0] + u[2] * u[2]);
    if (l < 0.05f) u[0] = 1.0f, u[2] = 0.0f, l = 1.0f;
    u[0] /= l, u[2] /= l;
    v[0] = f.d[1] * u[2] - f.d[2] * u[1], v[1] = f.d[2] * u[0] - f.d[0] * u[2], v[2] = f.d[0] * u[1] - f.d[1] * u[0];
    const float r = f.left == 2 ? 0.05f : 0.02f;
    for (int i = 0; i < 3; ++i) {
        const float a = 1.5707963f + 2.0943951f * static_cast<float>(i), cu = r * std::cos(a), cv = r * std::sin(a);
        float from[3], to[3];
        for (int k = 0; k < 3; ++k) {
            const float o = f.point[k] + u[k] * cu + v[k] * cv;
            from[k] = o - f.d[k] * f.back, to[k] = o + f.d[k] * 0.15f;
        }
        const uint64_t args[7] = {0, pack2(from[0], from[1]), f32bits(from[2]), pack2(to[0], to[1]), f32bits(to[2]),
                                  static_cast<uint64_t>(static_cast<uint32_t>(st.actor)), 0};
        f.req[i] = api::queue_native(0x720F2CA7u, args, 7, 1);
    }
    f.ms = now;
}
void face_start(int c, const RayAnswer& a, const float point[3], double now) {
    face_cancel(c);
    FaceProbe& f = g_face[c];
    float l = 0.0f;
    for (int k = 0; k < 3; ++k) {
        f.point[k] = point[k];
        f.d[k] = point[k] - a.from[k];
        l += f.d[k] * f.d[k];
    }
    l = std::sqrt(l);
    if (l > 1e-3f)
        for (float& x : f.d) x /= l;
    else f.d[0] = f.d[2] = 0.0f, f.d[1] = -1.0f;
    f.back = std::fmin(0.30f, std::fmax(0.08f, l * 0.95f));
    f.left = 2;
    face_send(c, now);
}
void face_tick(int c, double now) {
    FaceProbe& f = g_face[c];
    if (f.left <= 0) return;
    float p[3][3], n[3];
    bool all = true;
    const bool late = now - f.ms > 150.0;
    for (int i = 0; i < 3; ++i) {
        if (f.req[i] && api::wait_native(f.req[i], &f.got[i], 0)) f.have[i] = true, f.req[i] = 0;
        all = all && f.have[i];
    }
    if (!all && !late) return;
    bool ok = all;
    for (int i = 0; i < 3 && ok; ++i) {
        ok = (f.got[i].value & 0xff) != 0;
        for (int k = 0; k < 3; ++k) p[i][k] = f.got[i].vec[k];
    }
    const float out[3] = {-f.d[0], -f.d[1], -f.d[2]};
    ok = ok && wall_hand::facing(p, out, n);
    if (!ok && f.left > 1) {
        const int left = f.left - 1;
        face_cancel(c);
        f.left = left;
        face_send(c, now);
        return;
    }
    if (!ok) {
        std::memcpy(n, out, sizeof(n));
        if (std::fabs(n[1]) < 0.7f) {
            const float h = std::sqrt(n[0] * n[0] + n[2] * n[2]);
            n[0] /= h, n[1] = 0.0f, n[2] /= h;
        }
    }
    face_cancel(c);
    {
        std::lock_guard lock(g_surf_mutex);
        if (!g_surf[c].on) return;
        std::memcpy(g_surf[c].n, n, sizeof(n));
        g_surf[c].n_ms = now;
        g_surf[c].n_ok = true;
    }
    log::info("[climb] the %s hand's surface faces (%.2f %.2f %.2f)%s, %.0f ms after the grab", c ? "right" : "left", n[0], n[1], n[2],
              ok ? "" : " (by its ray only)", now - g_hold[c].since);
}
void let_go_all(const char* why) {
    for (int c = 0; c < 2; ++c) publish_hold(c, false, 0.0), face_cancel(c);
    for (Hold& h : g_hold) h.on = false;
    if (g_lead >= 0) {
        g_lets.fetch_add(1, std::memory_order_relaxed);
        log::info("[climb] let go (%s)", why);
    }
    g_lead = -1;
    g_holding = false;
    g_mount = horse_hold::Mount{};
    g_lost_ms = 0.0;
    g_vault.reset();
    g_vault_said = g_find_plain = false;
    fps_move::set_climb(false, nullptr, log::now_ms());
}

float g_mantle_reach = 2.0f;
float g_mantle_min = 0.4f;
std::atomic<float> g_pos_above_feet{0.0f};
bool g_kick_game_press = false;
constexpr float kWaist = 1.0f, kWallLook = 1.0f, kTopIn = 0.30f, kHeadroom = 0.5f, kOverIn = 0.40f, kClearUp = 0.12f, kPullOverEye = 0.15f;
std::mutex g_mantle_mutex;
std::atomic<bool> g_test_ticking{false};
std::atomic<uint64_t> g_mantles{0}, g_mantle_ok{0}, g_mantle_fail{0}, g_finds{0}, g_finds_ok{0};

struct Finder {
    int stage = 0;
    uint64_t req = 0;
    double req_ms = 0.0;
    float fwd[2] = {0.0f, -1.0f};
    float base[3] = {};
    float wall[3] = {};
    float top[3] = {};
    float from[3] = {}, to[3] = {};
    bool ok = false, have_wall = false;
    double done_ms = 0.0;
    const char* why = "";
};
Finder g_find;
struct MantleRun {
    int phase = 0;
    double t0 = 0.0, phase_t0 = 0.0;
    float top[3] = {};
    float fwd[2] = {0.0f, -1.0f};
    float x0 = 0.0f, z0 = 0.0f, y0 = 0.0f;
    float d0 = 0.0f;
    const char* src = "";
};
MantleRun g_mantle;
std::atomic<int> g_mantle_phase_pub{0};
std::atomic<float> g_mantle_prog_pub{0.0f};
struct KickWatch {
    bool on = false;
    double t0 = 0.0;
    float fwd[2] = {0.0f, -1.0f};
    int finds = 0;
    const char* last = "";
};
KickWatch g_kickw;

float hdist(const float a[3], const float b[3]) { return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[2] - b[2]) * (a[2] - b[2])); }
void find_start(const float base[3], const float fwd[2]) {
    g_find = Finder{};
    std::memcpy(g_find.base, base, sizeof(g_find.base));
    g_find.fwd[0] = fwd[0], g_find.fwd[1] = fwd[1];
    g_find.stage = 1;
    g_finds.fetch_add(1, std::memory_order_relaxed);
}
bool find_tick(double now) {
    Finder& f = g_find;
    if (f.stage == 0 || f.stage == 4) return f.stage == 4;
    RdrvrActorState st{};
    if (!api::actor_state(&st) || !st.actor) {
        f.stage = 4, f.ok = false, f.why = "no John";
        return true;
    }
    const float pa = g_pos_above_feet.load(std::memory_order_relaxed), feet = f.base[1] - pa;
    if (f.req) {
        RdrvrNativeResult r{};
        if (!api::wait_native(f.req, &r, 0)) {
            if (now - f.req_ms > 500.0) {
                api::cancel_op(f.req);
                f.req = 0;
                f.stage = 4, f.ok = false, f.why = "a ray got no answer";
                return true;
            }
            return false;
        }
        f.req = 0;
        const bool hit = (r.value & 0xff) != 0 && std::isfinite(r.vec[0]) && std::isfinite(r.vec[1]) && std::isfinite(r.vec[2]);
        if (f.stage == 1) {
            if (!hit) {
                f.stage = 4, f.ok = false, f.why = "no wall ahead";
                return true;
            }
            std::memcpy(f.wall, r.vec, sizeof(f.wall));
            f.have_wall = true;
            f.stage = 2;
        } else if (f.stage == 2) {
            if (!hit) {
                f.stage = 4, f.ok = false, f.why = "no top within reach";
                return true;
            }
            std::memcpy(f.top, r.vec, sizeof(f.top));
            f.stage = 3;
        } else {
            if (hit && hdist(f.from, r.vec) < hdist(f.from, f.to) - 0.05f) {
                f.stage = 4, f.ok = false, f.why = "no room above the top (the wall goes on up)";
                return true;
            }
            f.stage = 4, f.ok = true, f.why = "a ledge";
            g_finds_ok.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
    }
    float from[3], to[3];
    if (f.stage == 1) {
        from[0] = f.base[0], from[1] = feet + kWaist, from[2] = f.base[2];
        to[0] = from[0] + f.fwd[0] * kWallLook, to[1] = from[1], to[2] = from[2] + f.fwd[1] * kWallLook;
    } else if (f.stage == 2) {
        const float x = f.wall[0] + f.fwd[0] * kTopIn, z = f.wall[2] + f.fwd[1] * kTopIn;
        from[0] = x, from[1] = feet + g_mantle_reach + 0.3f, from[2] = z;
        to[0] = x, to[1] = feet + 0.15f, to[2] = z;
    } else {
        const float y = f.top[1] + kHeadroom;
        from[0] = f.base[0], from[1] = y, from[2] = f.base[2];
        to[0] = f.wall[0] + f.fwd[0] * (kTopIn + 0.3f), to[1] = y, to[2] = f.wall[2] + f.fwd[1] * (kTopIn + 0.3f);
    }
    std::memcpy(f.from, from, sizeof(f.from));
    std::memcpy(f.to, to, sizeof(f.to));
    const uint64_t args[7] = {0, pack2(from[0], from[1]), f32bits(from[2]), pack2(to[0], to[1]), f32bits(to[2]),
                              static_cast<uint64_t>(static_cast<uint32_t>(st.actor)), 0};
    f.req = api::queue_native(0x720F2CA7u, args, 7, 1);
    f.req_ms = now;
    if (!f.req) {
        f.stage = 4, f.ok = false, f.why = "the probe was not queued";
        return true;
    }
    return false;
}
void mantle_start(const Finder& f, const char* src, double now) {
    float pos[3];
    if (!fps_move::player_place(pos)) return;
    g_mantle = MantleRun{};
    g_mantle.phase = 1;
    g_mantle.t0 = g_mantle.phase_t0 = now;
    std::memcpy(g_mantle.top, f.top, sizeof(g_mantle.top));
    g_mantle.fwd[0] = f.fwd[0], g_mantle.fwd[1] = f.fwd[1];
    g_mantle.x0 = pos[0], g_mantle.y0 = pos[1], g_mantle.z0 = pos[2];
    g_mantle.src = src;
    g_mantles.fetch_add(1, std::memory_order_relaxed);
    const float feet = pos[1] - g_pos_above_feet.load(std::memory_order_relaxed);
    log::info("[climb] mantle (%s): the top %.2f m over the soles, %.2f m ahead (top %.2f %.2f %.2f), up then over", src, f.top[1] - feet,
              hdist(pos, f.top), f.top[0], f.top[1], f.top[2]);
}
void mantle_tick(double now);
bool ledge_over(const char* src, double now) {
    float p[3];
    if (g_mantle.phase != 0 || g_find.stage != 4 || !g_find.ok || now - g_find.done_ms >= 400.0 || !fps_move::player_place(p)) return false;
    const float dh = g_find.top[1] - (p[1] - g_pos_above_feet.load(std::memory_order_relaxed));
    if (dh < g_mantle_min || dh > g_mantle_reach) return false;
    if (!g_hold[g_lead].ladder && !(std::fabs(g_find.top[1] - g_hold[g_lead].anchor[1]) < 0.35f)) return false;
    const Finder f = g_find;
    g_find.stage = 0;
    let_go_all("a mantle");
    mantle_start(f, src, now);
    mantle_tick(now);
    return true;
}
void mantle_end(bool ok, const char* why, double now) {
    float pos[3] = {};
    fps_move::player_place(pos);
    (ok ? g_mantle_ok : g_mantle_fail).fetch_add(1, std::memory_order_relaxed);
    log::info("[climb] mantle over (%s): %s after %.0f ms; John %.2f m over his start, %.2f m from the top point", g_mantle.src, why,
              now - g_mantle.t0, pos[1] - g_mantle.y0, hdist(pos, g_mantle.top));
    g_mantle.phase = 0;
    g_mantle_phase_pub = 0;
    fps_move::set_climb(false, nullptr, now);
}
void mantle_tick(double now) {
    if (g_mantle.phase == 0) return;
    float pos[3];
    if (!fps_move::player_place(pos)) {
        mantle_end(false, "John lost", now);
        return;
    }
    const float pa = g_pos_above_feet.load(std::memory_order_relaxed);
    float target[3] = {pos[0], pos[1], pos[2]};
    if (g_mantle.phase == 1) {
        const float y_up = g_mantle.top[1] + kClearUp + pa;
        g_mantle_phase_pub = 1;
        g_mantle_prog_pub = y_up - g_mantle.y0 > 0.01f ? std::fmin(1.0f, std::fmax(0.0f, (pos[1] - g_mantle.y0) / (y_up - g_mantle.y0))) : 1.0f;
        if (pos[1] >= y_up - 0.05f) {
            g_mantle.phase = 2;
            g_mantle.phase_t0 = now;
            const float t2[3] = {g_mantle.top[0] + g_mantle.fwd[0] * kOverIn, 0.0f, g_mantle.top[2] + g_mantle.fwd[1] * kOverIn};
            g_mantle.d0 = std::fmax(0.05f, hdist(pos, t2));
        } else if (now - g_mantle.phase_t0 > 1500.0) {
            mantle_end(false, "did not rise to the top (blocked?)", now);
            return;
        } else {
            target[0] = g_mantle.x0, target[1] = y_up, target[2] = g_mantle.z0;
        }
    }
    if (g_mantle.phase == 2) {
        target[0] = g_mantle.top[0] + g_mantle.fwd[0] * kOverIn;
        target[1] = g_mantle.top[1] + pa + 0.06f;
        target[2] = g_mantle.top[2] + g_mantle.fwd[1] * kOverIn;
        g_mantle_phase_pub = 2;
        g_mantle_prog_pub = std::fmin(1.0f, std::fmax(0.0f, 1.0f - hdist(pos, target) / std::fmax(0.05f, g_mantle.d0)));
        if (hdist(pos, target) < 0.12f) {
            mantle_end(true, "on the top", now);
            return;
        }
        if (now - g_mantle.phase_t0 > 1200.0) {
            mantle_end(false, "did not get over (blocked?)", now);
            return;
        }
    }
    fps_move::set_climb(true, target, now);
}
void kick_tick(double now) {
    if (!g_kickw.on || g_mantle.phase != 0) return;
    const double t = now - g_kickw.t0;
    if (t > 1300.0 || (t > 300.0 && !fps_move::hop_busy())) {
        g_kickw.on = false;
        log::info("[climb] kick over (+%.0f ms): no mantle (%d finds, the last: %s)", t, g_kickw.finds, g_kickw.last);
        return;
    }
    float pos[3];
    if (!fps_move::player_place(pos)) return;
    if (g_find.stage == 0 || g_find.stage == 4) {
        if (g_find.stage == 4) {
            g_kickw.last = g_find.why;
            if (g_find.ok) {
                const float dh = g_find.top[1] - (pos[1] - g_pos_above_feet.load(std::memory_order_relaxed));
                if (dh >= g_mantle_min && dh <= g_mantle_reach) {
                    g_kickw.on = false;
                    mantle_start(g_find, "the wall kick", now);
                    g_find.stage = 0;
                    return;
                }
                g_kickw.last = dh > g_mantle_reach ? "a ledge, still out of reach" : "a ledge, already below the soles";
            }
        }
        find_start(pos, g_kickw.fwd);
        ++g_kickw.finds;
    }
    find_tick(now);
}
bool swing_tick(const RdrvrActorState& st, double now) {
    if (g_swing.phase == 0) return false;
    const bool up = (st.flags & RDRVR_ACTOR_MOUNTED) != 0;
    auto end = [&](const char* how) {
        log::info("[climb] the mount by hand: %s, %.0f ms after the second hand", how, now - g_swing.t0);
        g_swing.phase = 0;
        g_swing_pub = -1.0f;
        fps_move::set_climb(false, nullptr, now);
    };
    if (up) {
        g_horse_mounts.fetch_add(1, std::memory_order_relaxed);
        end("in the saddle");
        return true;
    }
    const double t = now - g_swing.t0;
    if (g_swing.phase == 2) {
        if (t > g_horse_swing_ms + kHorseMountMs) end("the game did not seat him");
        return true;
    }
    horses::Horse h;
    if (!horses::get(g_swing.horse, &h)) {
        end("the horse is gone");
        return true;
    }
    const float p = static_cast<float>(t / std::fmax(1.0f, g_horse_swing_ms));
    if (p >= 1.0f) {
        const uint64_t a[2] = {static_cast<uint32_t>(st.actor), g_swing.horse};
        api::queue_native(0xC28242F4u, a, 2);
        g_swing.phase = 2;
        fps_move::set_climb(false, nullptr, now);
        return true;
    }
    float l[3], w[3];
    horse_hold::swing(g_swing.from, p, l);
    horse_hold::to_world(h.frame, l, w);
    g_swing_pub = std::fmin(1.0f, p);
    fps_move::set_climb(true, w, now, h.vel, 7.0f);
    return true;
}
void mount_tick(double now) {
    const Hold &a = g_hold[0], &b = g_hold[1];
    const bool both = g_horse_mount && a.on && b.on && a.horse && a.horse == b.horse;
    const bool horn = both && (horse_hold::at_horn(a.at) || horse_hold::at_horn(b.at));
    const char* why = "";
    const int may = both ? horses::may_ride(&why) : 0;
    if (both && may == 0) return;
    if (!g_mount.step(both, horn, now)) return;
    if (may < 0) {
        g_horse_refused.fetch_add(1, std::memory_order_relaxed);
        log::info("[climb] two hands at the horn, no mount: %s", why);
        return;
    }
    horses::Horse h;
    float john[3];
    if (!horses::get(a.horse, &h) || !fps_move::player_place(john)) return;
    const Swing s{1, a.horse, now, {}};
    let_go_all("two hands at the saddle's horn: up he goes");
    g_swing = s;
    horse_hold::to_local(h.frame, john, g_swing.from);
    log::info("[climb] the mount by hand: from %.2f right, %.2f up, %.2f ahead of the horse's root, the horse at %.1f m/s", g_swing.from[0],
              g_swing.from[1], g_swing.from[2], h.speed);
    for (bool& x : g_after) x = true;
    swing_tick(RdrvrActorState{}, now);
}
void heading_fwd(float h_deg, float fwd[2]) {
    const float r = h_deg * 0.0174532925f;
    fwd[0] = -std::sin(r), fwd[1] = -std::cos(r);
}

}

void init() {
    g_on = config::get_bool("Controls", "Climb", true);
    g_reach = static_cast<float>(std::fmin(0.6, std::fmax(0.0, config::get_float("Controls", "ClimbReach", 0.20))));
    g_near = static_cast<float>(std::fmin(1.0, std::fmax(g_reach, config::get_float("Controls", "ClimbNear", 0.45))));
    g_kick_h = static_cast<float>(std::fmin(4.0, std::fmax(0.2, config::get_float("Controls", "WallKickHeight", 1.8))));
    g_kick_d = static_cast<float>(std::fmin(6.0, std::fmax(0.0, config::get_float("Controls", "WallKickDistance", 0.0))));
    g_gravity = static_cast<float>(std::fmin(60.0, std::fmax(5.0, config::get_float("Controls", "FpsJumpGravity", 29.0))));
    g_mantle_reach = static_cast<float>(std::fmin(3.0, std::fmax(0.5, config::get_float("Controls", "MantleReach", 2.0))));
    g_mantle_min = static_cast<float>(std::fmin(g_mantle_reach, std::fmax(0.0, config::get_float("Controls", "MantleMin", 0.4))));
    g_pos_above_feet = static_cast<float>(std::fmin(2.0, std::fmax(-1.0, config::get_float("Controls", "MantlePosAboveFeet", 0.0))));
    g_kick_game_press = config::get_bool("Controls", "KickGamePress", false);
    g_ladder_vault = config::get_bool("Controls", "LadderVault", true);
    g_need_trigger = config::get_bool("Controls", "ClimbTrigger", true);
    log::info("[climb] [Controls] ClimbTrigger %d: %s", g_need_trigger ? 1 : 0,
              g_need_trigger ? "walls take the grip and the trigger, ladders the grip alone" : "the grip alone climbs everything");
    log::info("[climb] [Controls] LadderVault %d: at a ladder's last rung John %s", g_ladder_vault ? 1 : 0,
              g_ladder_vault ? "goes over the edge once his waist is over the hand" : "goes over the edge on the jump button only");
    g_horse_on = config::get_bool("Horse", "GrabHorse", true);
    g_horse_mount = config::get_bool("Horse", "MountByHands", true);
    g_horse_swing_ms = static_cast<float>(std::fmin(2000.0, std::fmax(0.0, config::get_float("Horse", "MountSwing", 0.5) * 1000.0)));
    log::info("[climb] [Horse] GrabHorse %d: a horse is held as a wall is, John carried with it; MountByHands %d: two hands, one at the "
              "saddle's horn, mount it in %.0f ms (MountSwing)",
              g_horse_on ? 1 : 0, g_horse_mount ? 1 : 0, g_horse_swing_ms);
    log::info("[climb] mantle: a top %.2f-%.2f m over the soles (MantleMin, MantleReach), GET_POSITION %.2f m over the soles "
              "(MantlePosAboveFeet); the kick's jump press to the game %s (KickGamePress)",
              g_mantle_min, g_mantle_reach, g_pos_above_feet.load(), g_kick_game_press ? "on" : "off");
    log::info("[climb] [Controls] Climb %d: an empty hand gripping a surface (within %.2f m past the palm) holds it, John moved "
              "opposite the hand (a grip pressed within %.2f m is the climb's until it touches); the jump while holding kicks off the wall (%.1f m up, "
              "%.1f m out by the top)",
              g_on.load() ? 1 : 0, g_reach, g_near, g_kick_h, g_kick_d);
}

void frame(double now) {
    RdrvrActorState st{};
    const bool have = api::actor_state(&st);
    if (!g_test_ticking.load(std::memory_order_relaxed)) {
        std::lock_guard lock(g_mantle_mutex);
        if (g_mantle.phase != 0 && !(have && able(st))) mantle_end(false, "not able now (riding, cover, a menu)", now);
        mantle_tick(now);
        kick_tick(now);
    }
    body::BodyPoints bp{};
    const bool have_bp = body::body_points(&bp);
    const bool ok = have && have_bp && able(st);
    float john_at[3];
    const bool horses_on = ok && g_horse_on && fps_move::player_place(john_at);
    if (horses_on) horses::frame(john_at, static_cast<uint32_t>(st.object), now);
    else horses::forget();
    if (g_swing.phase != 0 && !have) g_swing.phase = 0, g_swing_pub = -1.0f, fps_move::set_climb(false, nullptr, now);
    const bool swinging = have && swing_tick(st, now);
    if (have) safe_tick(st, swinging || horse_coming() || (g_lead >= 0 && g_hold[g_lead].horse), now);
    if (have) through_tick(static_cast<uint32_t>(st.object), swinging ? g_swing.horse : g_lead >= 0 ? g_hold[g_lead].horse : 0, horses_on ? john_at : nullptr);
    g_reaching[0] = g_reaching[1] = false;
    if (!ok || swinging) {
        for (int c = 0; c < 2; ++c) {
            const hands::Hand q = hands::get(c);
            const bool grip = q.grip > Press::kOff, trig = q.trigger > Press::kGone;
            if (!swinging && !grip && !trig) g_after[c] = false;
            g_wanted[c] = swinging || (g_after[c] && grip);
            g_wanted_trig[c] = swinging || (g_after[c] && trig);
            g_taken[c] = g_after[c] && grip;
        }
        if (g_lead >= 0) let_go_all("not able now (riding, cover, a menu, no body)");
        return;
    }
    hands::Hand hs[2] = {hands::get(0), hands::get(1)};
    for (int c = 0; c < 2; ++c) horse_place(c, now);
    for (int c = 0; c < 2; ++c) {
        face_tick(c, now);
        const bool empty = hand_empty(c, st) && !npc_grab::grip_wanted(c);
        if (empty || g_hold[c].on) probe_tick(c, bp, hs[c], now);
        float point[3] = {};
        int ray = -1;
        float dist = empty ? closest(c, now, point, &ray) : 1e9f;
        float palm_now[3];
        const bool have_palm = palm_of(bp, c, palm_now) && bp.cam_ok;
        ladder::Rung rung;
        const bool at_ladder = empty && have_palm && ladder::at(palm_now, bp.cam + 12, &rung);
        if (at_ladder) {
            dist = 0.0f, ray = -1;
            std::memcpy(point, rung.point, sizeof(point));
        }
        horses::Horse horse;
        float on_horse[3] = {};
        const float horse_d = horses_on && empty && have_palm && !at_ladder ? horses::nearest(palm_now, &horse, on_horse) : 1e9f;
        const bool at_horse = horse_d < dist || (horse_d <= g_reach && horse.speed > kHorseMoves);
        if (at_horse) {
            dist = horse_d, ray = -1;
            std::memcpy(point, on_horse, sizeof(point));
        }
        const bool coming = at_horse && dist <= kHorseReachOut && horse.speed > kHorseMoves;
        const bool is_near = dist <= (coming ? kHorseReachOut : g_near), touch = dist <= g_reach;
        const bool raised = have_palm && palm_now[1] > bp.cam[13] - kRaisedBelowEye;
        const bool would = empty && ((is_near && (raised || coming)) || touch);
        const bool alone = at_ladder || (have_palm && ladder::beside(palm_now));
        Press::In in;
        in.now = now, in.grip = hs[c].grip, in.trigger = hs[c].trigger, in.need_trigger = g_need_trigger;
        in.empty = empty, in.would = would, in.touch = touch && empty;
        in.holding = g_hold[c].on, in.climbing = g_lead >= 0;
        in.ladder = g_hold[c].on ? g_hold[c].alone : alone;
        if (coming) in.touch_ms = kHorseWaitMs;
        const bool fresh = !g_press[c].claimed;
        const Press::Event ev = g_press[c].step(in);
        g_reaching[c] = coming && g_press[c].claimed && (hs[c].trigger > Press::kOff || !g_need_trigger);
        if (g_press[c].claimed && (fresh || dist < g_press_best[c])) g_press_best[c] = dist;
        if (ev == Press::kPassed) {
            g_passed.fetch_add(1, std::memory_order_relaxed);
            log::info("[climb] the %s hand's grip is the game's after all: %s (closest %.2f m)", c ? "right" : "left",
                      touch ? "no trigger with it" : "it touched nothing", g_press_best[c]);
        }
        if (ev == Press::kGrab && hs[c].grip_valid && rebase(c, hs[c])) {
            g_hold[c].on = true;
            g_hold[c].since = now;
            std::memcpy(g_hold[c].anchor, point, sizeof(g_hold[c].anchor));
            std::memcpy(g_hold[c].anchor0, point, sizeof(g_hold[c].anchor0));
            g_hold[c].horse = at_horse ? horse.id : 0;
            if (at_horse) {
                horse_hold::to_local(horse.frame, point, g_hold[c].at);
                g_find.stage = 0;
                if (!g_hold[1 - c].on || g_hold[1 - c].horse != horse.id) horses::ask(horse.id);
                g_horse_grabs.fetch_add(1, std::memory_order_relaxed);
                log::info("[climb] the %s hand holds horse %u at %.2f right, %.2f up, %.2f ahead of its root%s (%.2f m from the palm; %.1f m/s)",
                          c ? "right" : "left", horse.id, g_hold[c].at[0], g_hold[c].at[1], g_hold[c].at[2],
                          horse_hold::at_horn(g_hold[c].at) ? ", at the horn" : "", dist, horse.speed);
            }
            g_hold[c].ladder = at_ladder;
            g_hold[c].alone = alone;
            controllers::pulse(c, 0.5f, 40);
            if (at_ladder) {
                g_hold[c].rung = rung;
                std::memcpy(g_hold[c].palm0, palm_now, sizeof(palm_now));
                g_rungs.fetch_add(1, std::memory_order_relaxed);
                const float off[3] = {point[0] - palm_now[0], point[1] - palm_now[1], point[2] - palm_now[2]};
                log::info("[climb] the %s hand holds a ladder's rung %d of %d (%.2f %.2f %.2f; %.2f m from the palm)", c ? "right" : "left",
                          rung.index + 1, rung.count, point[0], point[1], point[2], std::sqrt(off[0] * off[0] + off[1] * off[1] + off[2] * off[2]));
            }
            publish_hold(c, true, now, ray);
            g_lead = c;
            g_holding = true;
            g_press[c].took();
            if (!at_ladder && ray >= 0) face_start(c, g_probe[c].ans[ray], point, now);
            g_grabs.fetch_add(1, std::memory_order_relaxed);
            if (!at_ladder && !at_horse)
                log::info("[climb] the %s hand holds (%.2f %.2f %.2f; %.2f m from the palm, by the %s ray)", c ? "right" : "left", point[0], point[1],
                      point[2], dist, ray >= 0 ? kRayName[ray] : "?");
        }
        if (ev == Press::kMissed) {
            g_misses.fetch_add(1, std::memory_order_relaxed);
            log::info("[climb] the %s hand's grip near a surface never touched it (closest %.2f m; ClimbReach %.2f)", c ? "right" : "left",
                      g_press_best[c], g_reach);
        }
        if (g_hold[c].on && g_hold[c].ladder && g_lead >= 0 && g_lead != c && have_palm) {
            float a2 = 0.0f;
            for (int k = 0; k < 3; ++k) a2 += (palm_now[k] - g_hold[c].palm0[k]) * (palm_now[k] - g_hold[c].palm0[k]);
            if (a2 > kLadderApart * kLadderApart) {
                g_hold[c].on = false;
                publish_hold(c, false, now);
                log::info("[climb] the %s hand is %.2f m from its rung: let go", c ? "right" : "left", std::sqrt(a2));
            }
        }
        if (g_hold[c].on && g_hold[c].horse && g_lead >= 0 && g_lead != c && have_palm &&
            horse_hold::dist(palm_now, g_hold[c].anchor) > kHorseApart) {
            g_hold[c].on = false;
            publish_hold(c, false, now);
            log::info("[climb] the %s hand is off the horse: let go", c ? "right" : "left");
        }
        if (ev == Press::kLetGo && g_hold[c].on) {
            g_hold[c].on = false;
            publish_hold(c, false, now);
            face_cancel(c);
            if (g_lead == c) {
                const int o = 1 - c;
                if (g_hold[o].on && rebase(o, hs[o])) {
                    g_lead = o;
                } else {
                    let_go_all("hand opened");
                }
            }
        }
        in.holding = g_hold[c].on, in.climbing = g_lead >= 0;
        g_wanted[c] = g_press[c].wants_grip(in);
        g_wanted_trig[c] = g_press[c].wants_trigger(in);
        g_taken[c] = g_press[c].grip && (g_hold[c].on || g_press[c].used);
        if (g_after[c]) {
            const bool grip = hs[c].grip > Press::kOff, trig = hs[c].trigger > Press::kGone;
            g_after[c] = grip || trig;
            g_wanted[c] = g_wanted[c] || grip, g_wanted_trig[c] = g_wanted_trig[c] || trig, g_taken[c] = g_taken[c] || grip;
        }
    }
    if (g_lead < 0) return;
    mount_tick(now);
    if (g_lead < 0) return;
    Hold& h = g_hold[g_lead];
    const hands::Hand& hc = hs[g_lead];
    if (!hc.grip_valid) return;
    float w0[3], w1[3];
    if (!local_world(bp, h.local0, h.rot0, w0) || !local_world(bp, hc.grip_pos, hc.grip_rot, w1)) return;
    float target[3];
    for (int k = 0; k < 3; ++k) target[k] = h.john0[k] - (w1[k] - w0[k]);
    if (h.horse) {
        horses::Horse o;
        if (!horses::get(h.horse, &o)) {
            let_go_all("the horse is gone");
            return;
        }
        for (int k = 0; k < 3; ++k) target[k] += h.anchor[k] - h.anchor0[k];
        if (!(horse_hold::dist(target, john_at) > kHorseLost)) g_lost_ms = 0.0;
        else if (g_lost_ms <= 0.0) g_lost_ms = now;
        else if (now - g_lost_ms > kHorseLostMs) {
            let_go_all("John could not keep up with the horse");
            return;
        }
        target[1] += 0.15f * horse_hold::smooth((o.speed - kHorseMoves) / 1.5f);
        fps_move::set_climb(true, target, now, o.vel, 6.0f);
        return;
    }
    fps_move::set_climb(true, target, now);
    if (!g_test_ticking.load(std::memory_order_relaxed)) {
        std::lock_guard lock(g_mantle_mutex);
        if (g_mantle.phase == 0 && !g_kickw.on) {
            float john[3] = {};
            const bool stale = g_find.stage == 0 || (g_find.stage == 4 && now - g_find.done_ms > 200.0);
            if (stale && fps_move::player_place(john)) {
                float fwd[2] = {h.anchor[0] - john[0], h.anchor[2] - john[2]};
                if (h.ladder) fwd[0] = -h.rung.n[0], fwd[1] = -h.rung.n[2];
                const float l = std::sqrt(fwd[0] * fwd[0] + fwd[1] * fwd[1]);
                if (l > 0.05f) {
                    fwd[0] /= l, fwd[1] /= l;
                    find_start(john, fwd);
                    if (h.ladder && !g_find_plain) {
                        for (int k = 0; k < 3; ++k) g_find.wall[k] = h.anchor[k] - h.rung.n[k] * 0.15f;
                        g_find.have_wall = true;
                        g_find.stage = 2;
                    }
                }
            }
            if (find_tick(now) && g_find.done_ms == 0.0) {
                g_find.done_ms = now;
                if (h.ladder && !g_find.ok) g_find_plain = !g_find_plain;
            }
            if (g_ladder_vault && fps_move::player_place(john)) {
                const float soles = john[1] - g_pos_above_feet.load(std::memory_order_relaxed);
                for (const Hold& q : g_hold) {
                    if (!q.on || !q.ladder || !g_vault.held(soles, q.anchor[1], q.rung.index == q.rung.count - 1)) continue;
                    if (g_find.stage == 4 && g_find.ok && ladder::Vault::its_top(g_find.top[1], q.anchor[1]) &&
                        ledge_over("the waist over the ladder's last rung", now))
                        return;
                    if (!g_vault_said && g_find.stage == 4) {
                        g_vault_said = true;
                        log::info("[climb] the waist is over the ladder's last rung, no vault yet: %s (top %.2f m over the rung)",
                                  g_find.ok ? "that ledge is not the ladder's, or out of reach" : g_find.why, g_find.ok ? g_find.top[1] - q.anchor[1] : 0.0f);
                    }
                }
            }
        }
    }
}

bool grip_wanted(int c) { return c >= 0 && c < 2 && g_wanted[c]; }
bool trigger_wanted(int c) { return c >= 0 && c < 2 && g_wanted_trig[c]; }
bool grip_taken(int c) { return c >= 0 && c < 2 && g_taken[c]; }
bool mantle_state(int* phase, float* progress) {
    const float s = g_swing_pub.load(std::memory_order_relaxed);
    if (s >= 0.0f) {
        if (phase) *phase = s < 0.45f ? 1 : 2;
        if (progress) *progress = s < 0.45f ? s / 0.45f : (s - 0.45f) / 0.55f;
        return true;
    }
    const int p = g_mantle_phase_pub.load(std::memory_order_relaxed);
    if (phase) *phase = p;
    if (progress) *progress = g_mantle_prog_pub.load(std::memory_order_relaxed);
    return p != 0;
}
bool holding() { return g_holding.load(std::memory_order_relaxed); }

bool jump_pressed(double now) {
    if (g_lead < 0) return false;
    {
        std::lock_guard lock(g_mantle_mutex);
        if (ledge_over("the jump at the held ledge", now)) return true;
    }
    float john[3];
    const float* a = g_hold[g_lead].anchor;
    float ox = 0.0f, oz = 0.0f;
    if (fps_move::player_place(john)) {
        ox = john[0] - a[0];
        oz = john[2] - a[2];
    }
    float l = std::sqrt(ox * ox + oz * oz);
    if (!(l > 0.05f)) {
        float h = 0.0f;
        if (!pose::move_heading_deg(&h, now)) h = 0.0f;
        const float r = h * 0.0174532925f;
        ox = std::sin(r), oz = std::cos(r);
        l = 1.0f;
    }
    ox /= l, oz /= l;
    const float vy = std::sqrt(2.0f * g_gravity * g_kick_h), t_top = vy / g_gravity, vout = t_top > 0.0f ? g_kick_d / t_top : 0.0f;
    let_go_all("a wall kick");
    fps_move::launch(ox * vout, vy, oz * vout, g_kick_h);
    if (g_kick_game_press) fps_move::ledge_assist(now, t_top * 1000.0);
    {
        std::lock_guard lock(g_mantle_mutex);
        g_kickw = KickWatch{};
        g_kickw.on = true;
        g_kickw.t0 = now;
        g_kickw.fwd[0] = -ox, g_kickw.fwd[1] = -oz;
        g_find.stage = 0;
    }
    g_kicks.fetch_add(1, std::memory_order_relaxed);
    log::info("[climb] wall kick: %.1f m/s out, %.1f m/s up (the arc's top in %.0f ms; a ledge within %.1f m over the soles is mantled)", vout, vy,
              t_top * 1000.0f, g_mantle_reach);
    return true;
}

namespace {
bool ray_sync(const float from[3], const float to[3], float hit[3]) {
    RdrvrActorState st{};
    if (!api::actor_state(&st) || !st.actor) return false;
    const uint64_t args[7] = {0, pack2(from[0], from[1]), f32bits(from[2]), pack2(to[0], to[1]), f32bits(to[2]),
                              static_cast<uint64_t>(static_cast<uint32_t>(st.actor)), 0};
    const uint64_t id = api::queue_native(0x720F2CA7u, args, 7, 1);
    RdrvrNativeResult r{};
    if (!id || !api::wait_native(id, &r, 800)) return false;
    if ((r.value & 0xff) == 0) return false;
    std::memcpy(hit, r.vec, 12);
    return true;
}
std::string fmt(const char* f, ...) {
    char b[768];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(b, sizeof(b), f, ap);
    va_end(ap);
    return b;
}
bool test_heading(const std::vector<std::string>& t, size_t i, float fwd[2], float* h_out) {
    RdrvrActorState st{};
    if (!api::actor_state(&st)) return false;
    const float h = t.size() > i ? std::strtof(t[i].c_str(), nullptr) : st.heading_deg;
    heading_fwd(h, fwd);
    if (h_out) *h_out = h;
    return true;
}
std::string finder_text(const Finder& f) {
    const float feet = f.base[1] - g_pos_above_feet.load();
    if (!f.ok) return f.have_wall ? fmt("no ledge: %s (wall %.2f m ahead)", f.why, hdist(f.base, f.wall)) : fmt("no ledge: %s", f.why);
    return fmt("a ledge: wall %.2f m ahead, top %.2f m over the soles at (%.2f %.2f %.2f)", hdist(f.base, f.wall), f.top[1] - feet, f.top[0], f.top[1],
               f.top[2]);
}
}

std::string command(const std::vector<std::string>& t) {
    const std::string sub = t.size() >= 2 ? t[1] : "status";
    if (sub == "status") return status();
    if (sub == "horses") {
        float p[3];
        return fps_move::player_place(p) ? horses::text(p) : "ERROR no John";
    }
    if (sub == "ray" && t.size() >= 8) {
        float a[3], b[3], h[3];
        for (int k = 0; k < 3; ++k) a[k] = std::strtof(t[2 + k].c_str(), nullptr), b[k] = std::strtof(t[5 + k].c_str(), nullptr);
        if (!ray_sync(a, b, h)) return "no hit";
        const float d = std::sqrt((h[0] - a[0]) * (h[0] - a[0]) + (h[1] - a[1]) * (h[1] - a[1]) + (h[2] - a[2]) * (h[2] - a[2]));
        return fmt("hit (%.3f %.3f %.3f), %.3f m from the start", h[0], h[1], h[2], d);
    }
    if (sub == "ground") {
        float p[3], a[3], b[3], h[3];
        if (!fps_move::player_place(p)) return "ERROR no John";
        a[0] = b[0] = p[0], a[2] = b[2] = p[2], a[1] = p[1] + 0.5f, b[1] = p[1] - 3.0f;
        if (!ray_sync(a, b, h)) return fmt("no ground within 3 m under (%.3f %.3f %.3f)", p[0], p[1], p[2]);
        if (t.size() >= 3 && t[2] == "set") g_pos_above_feet = p[1] - h[1];
        return fmt("GET_POSITION y %.3f, the ground %.3f: %.3f m over it%s", p[1], h[1], p[1] - h[1], t.size() >= 3 && t[2] == "set" ? " (set)" : "");
    }
    if (sub == "feet" && t.size() >= 3) {
        g_pos_above_feet = std::strtof(t[2].c_str(), nullptr);
        return fmt("MantlePosAboveFeet %.3f (this session)", g_pos_above_feet.load());
    }
    if (sub == "ledge" || sub == "mantle" || sub == "kick") {
        float fwd[2], h = 0.0f, p[3];
        if (!test_heading(t, 2, fwd, &h) || !fps_move::player_place(p)) return "ERROR no John";
        bool expected = false;
        if (!g_test_ticking.compare_exchange_strong(expected, true)) return "ERROR a test runs";
        std::string out = fmt("heading %.0f: ", h);
        const double t0 = log::now_ms();
        if (sub == "kick") {
            {
                std::lock_guard lock(g_mantle_mutex);
                g_kickw = KickWatch{};
                g_kickw.on = true;
                g_kickw.t0 = t0;
                g_kickw.fwd[0] = fwd[0], g_kickw.fwd[1] = fwd[1];
                g_find.stage = 0;
            }
            const float vy = std::sqrt(2.0f * g_gravity * g_kick_h);
            fps_move::launch(0.0f, vy, 0.0f, g_kick_h);
            float top = p[1];
            for (;;) {
                const double now = log::now_ms();
                float q[3];
                if (fps_move::player_place(q) && q[1] > top) top = q[1];
                bool busy;
                {
                    std::lock_guard lock(g_mantle_mutex);
                    kick_tick(now);
                    mantle_tick(now);
                    busy = g_kickw.on || g_mantle.phase != 0;
                }
                if (!busy || now - t0 > 5000.0) break;
                Sleep(5);
            }
            float q[3] = {};
            fps_move::player_place(q);
            out += fmt("kick: rose %.2f m; mantles %llu (ok %llu, failed %llu); now %.2f m over the start, %.2f m away",
                       top - p[1], static_cast<unsigned long long>(g_mantles.load()), static_cast<unsigned long long>(g_mantle_ok.load()),
                       static_cast<unsigned long long>(g_mantle_fail.load()), q[1] - p[1], hdist(p, q));
        } else {
            {
                std::lock_guard lock(g_mantle_mutex);
                find_start(p, fwd);
            }
            for (;;) {
                bool done;
                {
                    std::lock_guard lock(g_mantle_mutex);
                    done = find_tick(log::now_ms());
                }
                if (done || log::now_ms() - t0 > 2000.0) break;
                Sleep(5);
            }
            Finder f;
            {
                std::lock_guard lock(g_mantle_mutex);
                f = g_find;
            }
            out += finder_text(f);
            if (sub == "mantle" && f.ok) {
                {
                    std::lock_guard lock(g_mantle_mutex);
                    mantle_start(f, "the test", log::now_ms());
                }
                for (;;) {
                    bool busy;
                    {
                        std::lock_guard lock(g_mantle_mutex);
                        mantle_tick(log::now_ms());
                        busy = g_mantle.phase != 0;
                    }
                    if (!busy || log::now_ms() - t0 > 5000.0) break;
                    Sleep(5);
                }
                float q[3] = {};
                fps_move::player_place(q);
                out += fmt("; mantle ok %llu failed %llu: now %.2f m over the start, %.2f m away", static_cast<unsigned long long>(g_mantle_ok.load()),
                           static_cast<unsigned long long>(g_mantle_fail.load()), q[1] - p[1], hdist(p, q));
            }
        }
        {
            std::lock_guard lock(g_mantle_mutex);
            if (g_mantle.phase != 0) mantle_end(false, "the test's time ran out", log::now_ms());
            g_kickw.on = false;
            g_find.stage = 0;
        }
        g_test_ticking = false;
        return out;
    }
    return "ERROR usage: climb status | horses | ray sx sy sz tx ty tz | ground [set] | feet <m> | ledge|mantle|kick [heading]";
}

bool hold_surface(int c, HoldSurface* out) {
    if (c < 0 || c > 1 || !out) return false;
    std::lock_guard lock(g_surf_mutex);
    *out = g_surf[c];
    return out->on;
}
std::string status() {
    char b[512];
    const double now = log::now_ms();
    std::snprintf(b, sizeof(b), "climb %d (holding %d lead %d, grabs %llu, misses %llu, let go %llu, kicks %llu, probes %llu, touches %llu, "
                  "closest now %.2f %.2f m; mantles %llu ok %llu failed %llu, ledge finds %llu ok %llu)",
                  g_on.load() ? 1 : 0, g_holding.load() ? 1 : 0, g_lead, static_cast<unsigned long long>(g_grabs.load()),
                  static_cast<unsigned long long>(g_misses.load()), static_cast<unsigned long long>(g_lets.load()),
                  static_cast<unsigned long long>(g_kicks.load()), static_cast<unsigned long long>(g_probes.load()),
                  static_cast<unsigned long long>(g_touches.load()), closest(0, now, nullptr, nullptr), closest(1, now, nullptr, nullptr),
                  static_cast<unsigned long long>(g_mantles.load()), static_cast<unsigned long long>(g_mantle_ok.load()),
                  static_cast<unsigned long long>(g_mantle_fail.load()), static_cast<unsigned long long>(g_finds.load()),
                  static_cast<unsigned long long>(g_finds_ok.load()));
    std::snprintf(b + std::strlen(b), sizeof(b) - std::strlen(b), "; horses held %llu, mounted by hand %llu, refused %llu",
                  static_cast<unsigned long long>(g_horse_grabs.load()), static_cast<unsigned long long>(g_horse_mounts.load()),
                  static_cast<unsigned long long>(g_horse_refused.load()));
    return b;
}

}
