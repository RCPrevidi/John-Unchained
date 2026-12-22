#include "core/strike.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "core/anchors.h"
#include "core/api.h"
#include "core/audio.h"
#include "core/camera_lever.h"
#include "core/config.h"
#include "core/controls.h"
#include "core/fps_move.h"
#include "core/gun_melee.h"
#include "core/hands.h"
#include "core/holster.h"
#include "core/kit/john_grab.h"
#include "core/knife_fight.h"
#include "core/log.h"
#include "core/spurs.h"

namespace rdrvr::strike {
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
template <class T>
bool wr(uintptr_t a, T v) {
    if (!a) return false;
    __try {
        *reinterpret_cast<T*>(a) = v;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
float clampf(float v, float lo, float hi, float def) { return !std::isfinite(v) ? def : v < lo ? lo : v > hi ? hi : v; }
float dot3(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
float len3(const float* a) { return std::sqrt(dot3(a, a)); }
bool norm3(float* a) {
    const float l = len3(a);
    if (!(l > 1e-5f)) return false;
    for (int k = 0; k < 3; ++k) a[k] /= l;
    return true;
}
bool norm_h(float* a) {
    a[1] = 0.0f;
    return norm3(a);
}

constexpr int kKnifeW = 22;

std::atomic<bool> g_on{true}, g_chop{true}, g_home{true}, g_needs_grips{false}, g_sounds{true};
std::atomic<int> g_fist_mode{1};
std::atomic<float> g_r_fist{0.09f}, g_r_chop{0.11f}, g_r_foot{0.21f};
float g_center[2][2][3] = {};
std::atomic<float> g_home_range{2.0f}, g_home_cone{50.0f}, g_home_max_yaw{75.0f}, g_reach{1.05f}, g_lunge{1.0f}, g_lunge_ms{180.0f};
std::atomic<float> g_pitch_follow{0.5f}, g_pitch_min{-20.0f}, g_pitch_max{25.0f};
std::atomic<float> g_air_range{2.5f}, g_air_arc{160.0f};
std::atomic<float> g_mult[kKinds] = {};
std::atomic<float> g_kd_chance[kKinds] = {};
std::atomic<float> g_push_no_kd{0.4f};
std::atomic<float> g_dmg_punch{25.0f}, g_dmg_chop{35.0f}, g_dmg_kick{20.0f}, g_dmg_stomp{50.0f};
std::atomic<int> g_club_mode{1};
std::atomic<float> g_club_speed{8.0f}, g_club_radius{0.10f}, g_dmg_club{30.0f};
std::atomic<uint64_t> g_club_frames{0}, g_club_swings{0}, g_club_hits{0};
std::atomic<int> g_club_fling{2};
std::atomic<float> g_cf_min{1.5f}, g_cf_max{2.0f}, g_cf_two{2.5f}, g_cf_slow{2.0f}, g_cf_fast{10.0f};
std::atomic<uint64_t> g_cf_launched{0}, g_cf_landed_kd{0}, g_cf_no_note{0};
char g_rope_bone[24] = "spine03";
std::atomic<float> g_rope_len{0.10f}, g_rope_share{1.0f}, g_rope_radius{0.002f};
std::atomic<uint64_t> g_cf_roped{0}, g_cf_rope_fail{0}, g_cf_rope_busy{0};
std::atomic<float> g_stomp_ko_secs{-1.0f};
std::atomic<int> g_forgood_mode{1};
std::atomic<float> g_fling_base{1.5f}, g_fling_ms{250.0f}, g_lift_at{3.0f}, g_lift{2.5f}, g_fling_max{9.0f};
std::atomic<float> g_sound_vol{0.8f}, g_whoosh_ms{60.0f};
uint32_t g_rng = 0x9E3779B9u;
float roll01() {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return static_cast<float>(g_rng >> 8) * (1.0f / 16777216.0f);
}

std::atomic<uint64_t> g_ticks{0}, g_refreshes{0}, g_bone_reads{0}, g_sweeps{0}, g_touches{0}, g_crafted{0}, g_plain{0}, g_landed{0};
std::atomic<uint64_t> g_homed{0}, g_home_none{0}, g_lunges{0}, g_swings{0}, g_shoves{0}, g_shove_refused{0}, g_knockdowns{0}, g_unclassed{0};
std::atomic<uint64_t> g_kd_missed{0}, g_direct{0}, g_direct_ok{0}, g_perm_ko{0}, g_perm_undone{0};
std::atomic<uint64_t> g_hits_by[kKinds] = {};

constexpr int kBones = 5;
const char* const kBoneName[kBones] = {"head", "neck", "spine03", "spine01", "pelvis"};
const float kBoneR[kBones] = {0.12f, 0.09f, 0.20f, 0.18f, 0.18f};
constexpr float kPluginStrikeR = 0.08f;
constexpr int kCand = 4;
constexpr float kTrackRange = 3.5f;
struct Cand {
    uint32_t obj = 0;
    uint32_t actor_h = 0;
    int state = 0;
    uint64_t q[4] = {};
    double asked_ms = 0.0;
    bool human = false, alive = false, rag = false, cut = false;
    double recheck_ms = 0.0;
    float root[3] = {};
    uint64_t qb[kBones] = {};
    double qb_ms = 0.0;
    float bone[kBones][3] = {};
    bool bok[kBones] = {};
    double bone_ms = 0.0;
};
Cand g_c[kCand];
struct Pub {
    uint32_t obj = 0;
    uint32_t actor_h = 0;
    bool fit = false;
    bool rag = false;
    float root[3] = {};
    float bone[kBones][3] = {};
    bool bok[kBones] = {};
    double bone_ms = 0.0;
};
std::mutex g_pub_mu;
Pub g_pub[kCand];
std::atomic<double> g_active_until{0.0};
double g_next_refresh = 0.0;

int copy_pub(Pub* out) {
    std::lock_guard lk(g_pub_mu);
    for (int i = 0; i < kCand; ++i) out[i] = g_pub[i];
    return kCand;
}
void publish() {
    std::lock_guard lk(g_pub_mu);
    for (int i = 0; i < kCand; ++i) {
        const Cand& c = g_c[i];
        Pub& p = g_pub[i];
        p.obj = c.obj;
        p.actor_h = c.actor_h;
        p.fit = c.obj && c.state == 3 && c.alive && c.human && !c.cut;
        p.rag = c.rag;
        std::memcpy(p.root, c.root, sizeof(p.root));
        std::memcpy(p.bone, c.bone, sizeof(p.bone));
        std::memcpy(p.bok, c.bok, sizeof(p.bok));
        p.bone_ms = c.bone_ms;
    }
}
void drop(Cand& c) {
    for (uint64_t& q : c.q)
        if (q) api::cancel_op(q), q = 0;
    for (uint64_t& q : c.qb)
        if (q) api::cancel_op(q), q = 0;
    c = Cand{};
}
void clear_all() {
    bool any = false;
    for (Cand& c : g_c) {
        any = any || c.obj;
        drop(c);
    }
    if (any) publish();
}

void refresh(const RdrvrActorState& st) {
    static uint32_t all[1024];
    const int n = gun_melee::actor_handles(all, 1024, true);
    if (n <= 0) return;
    struct Near {
        uint32_t h;
        float d;
        float p[3];
    } best[kCand];
    int nb = 0;
    for (int i = 0; i < n; ++i) {
        if (all[i] == static_cast<uint32_t>(st.object)) continue;
        float p[3], hp = 0.0f;
        if (!gun_melee::actor_root(all[i], p, &hp) || !(hp > 0.0f)) continue;
        const float dx = p[0] - st.pos[0], dz = p[2] - st.pos[2], dy = p[1] - st.pos[1];
        const float d = std::sqrt(dx * dx + dz * dz);
        if (d > kTrackRange || std::fabs(dy) > 2.5f || d < 0.05f) continue;
        Near e{all[i], d, {p[0], p[1], p[2]}};
        if (nb < kCand) best[nb++] = e;
        else {
            int worst = 0;
            for (int k = 1; k < kCand; ++k)
                if (best[k].d > best[worst].d) worst = k;
            if (e.d < best[worst].d) best[worst] = e;
        }
    }
    bool keep[kCand] = {};
    for (int i = 0; i < kCand; ++i) {
        if (!g_c[i].obj) continue;
        for (int k = 0; k < nb; ++k)
            if (best[k].h == g_c[i].obj) {
                keep[i] = true;
                std::memcpy(g_c[i].root, best[k].p, sizeof(g_c[i].root));
                best[k].h = 0;
            }
        if (!keep[i]) drop(g_c[i]);
    }
    for (int k = 0; k < nb; ++k) {
        if (!best[k].h) continue;
        for (Cand& c : g_c)
            if (!c.obj) {
                c = Cand{};
                c.obj = best[k].h;
                std::memcpy(c.root, best[k].p, sizeof(c.root));
                break;
            }
    }
    g_refreshes.fetch_add(1, std::memory_order_relaxed);
}

void step(Cand& c, double now) {
    if (!c.obj || c.state < 0) return;
    RdrvrNativeResult r{};
    if (c.state != 0 && c.state != 3 && now - c.asked_ms > 600.0) {
        for (uint64_t& q : c.q)
            if (q) api::cancel_op(q), q = 0;
        c.state = 0;
    }
    if (c.state == 0) {
        const uint64_t a[1] = {c.obj};
        c.q[0] = api::queue_native(0x34F0AD96u, a, 1);
        c.asked_ms = now;
        c.state = c.q[0] ? 1 : 0;
        return;
    }
    if (c.state == 1) {
        if (!api::wait_native(c.q[0], &r, 0)) return;
        c.q[0] = 0;
        c.actor_h = static_cast<uint32_t>(r.value);
        if (!c.actor_h || c.actor_h == 0xffffffffu) {
            c.state = -1;
            return;
        }
        const uint64_t a[1] = {c.actor_h};
        c.q[0] = api::queue_native(0x882C84DCu, a, 1);
        c.q[1] = api::queue_native(0x2F232639u, a, 1);
        c.q[2] = api::queue_native(0x3918D335u, a, 1);
        c.q[3] = api::queue_native(0x776999DBu, a, 1);
        c.asked_ms = now;
        c.state = 2;
        return;
    }
    if (c.state == 3 && (c.q[1] || c.q[2] || c.q[3]) && now > c.recheck_ms + 200.0) {
        for (uint64_t& q : c.q)
            if (q) api::cancel_op(q), q = 0;
    }
    if (c.state == 2 || (c.state == 3 && (c.q[0] || c.q[1] || c.q[2] || c.q[3]))) {
        bool all = true;
        for (int k = 0; k < 4; ++k) {
            if (!c.q[k]) continue;
            if (api::wait_native(c.q[k], &r, 0)) {
                const bool v = (r.value & 0xff) != 0;
                (k == 0 ? c.human : k == 1 ? c.alive : k == 2 ? c.rag : c.cut) = v;
                c.q[k] = 0;
            } else {
                all = false;
            }
        }
        if (!all) return;
        if (c.state == 2) {
            c.state = c.human ? 3 : -1;
            c.recheck_ms = now + 400.0;
        }
    }
    if (c.state != 3) return;
    if (now >= c.recheck_ms && !c.q[1] && !c.q[2] && !c.q[3]) {
        const uint64_t a[1] = {c.actor_h};
        c.q[1] = api::queue_native(0x2F232639u, a, 1);
        c.q[2] = api::queue_native(0x3918D335u, a, 1);
        c.q[3] = api::queue_native(0x776999DBu, a, 1);
        c.recheck_ms = now + 400.0;
    }
    bool pending = false, got_all = true;
    for (int b = 0; b < kBones; ++b) {
        if (!c.qb[b]) continue;
        pending = true;
        if (api::wait_native(c.qb[b], &r, 0)) {
            c.bok[b] = (r.value & 0xff) != 0 && std::isfinite(r.vec[0]) && std::isfinite(r.vec[1]) && std::isfinite(r.vec[2]);
            if (c.bok[b]) std::memcpy(c.bone[b], r.vec, 12);
            c.qb[b] = 0;
        } else {
            got_all = false;
        }
    }
    if (pending && got_all) {
        c.bone_ms = now;
        g_bone_reads.fetch_add(1, std::memory_order_relaxed);
    }
    if (pending && !got_all && now - c.qb_ms > 300.0) {
        for (uint64_t& q : c.qb)
            if (q) api::cancel_op(q), q = 0;
        pending = false;
    }
    if (!pending || got_all) {
        for (int b = 0; b < kBones; ++b) {
            const uint64_t a[3] = {c.obj, reinterpret_cast<uint64_t>(kBoneName[b]), 0};
            c.qb[b] = api::queue_native(0x30516389u, a, 3, 3);
        }
        c.qb_ms = now;
    }
}

struct Pending {
    uint64_t id = 0;
    Kind kind = kNone;
    int hand = -1;
    double ms = 0.0;
};
std::mutex g_req_mu;
Pending g_req[8];
void push_pending(uint64_t id, Kind k, int hand, double now) {
    std::lock_guard lk(g_req_mu);
    for (Pending& p : g_req)
        if (!p.id) {
            p = {id, k, hand, now};
            return;
        }
    g_req[0] = {id, k, hand, now};
}
void drain(double now) {
    std::lock_guard lk(g_req_mu);
    for (Pending& p : g_req) {
        if (!p.id) continue;
        RdrvrNativeResult r{};
        if (api::wait_native(p.id, &r, 0)) {
            const unsigned outcome = static_cast<unsigned>(r.value >> 32) & 0xff, code = static_cast<unsigned>(r.value >> 40) & 0xff;
            const bool landed = outcome == RDRVR_GUN_MELEE_HIT && code == RDRVR_MELEE_HIT_OK;
            if (landed) g_landed.fetch_add(1, std::memory_order_relaxed);
            log::info("[strike] the %s's answer (%s hand): %s (outcome %u, code %u), victim 0x%x", name(p.kind), p.hand ? "right" : "left",
                      landed ? "landed" : "not landed", outcome, code, static_cast<unsigned>(r.value & 0xffffffffu));
            p.id = 0;
        } else if (now - p.ms > 500.0) {
            api::cancel_op(p.id);
            p.id = 0;
        }
    }
}

void run_direct(double now);
void run_flings(double now);
void terror_step(double now);
void run_ropes(double now, bool on);
void tick() {
    const double now = log::now_ms();
    g_ticks.fetch_add(1, std::memory_order_relaxed);
    drain(now);
    run_ropes(now, g_on.load(std::memory_order_relaxed) && !anchors::stand_down());
    if (g_on.load(std::memory_order_relaxed) && !anchors::stand_down()) {
        run_flings(now);
        run_direct(now);
        terror_step(now);
    }
    RdrvrActorState st{};
    if (!g_on.load(std::memory_order_relaxed) || anchors::stand_down() || !api::actor_state(&st) || !st.valid) {
        clear_all();
        return;
    }
    const bool knife = st.weapon == kKnifeW && (hands::get(0).trigger > 0.3f || hands::get(1).trigger > 0.3f);
    const bool airborne = (st.weapon < 0 || st.weapon == kKnifeW) && (fps_move::player_in_air() || fps_move::hop_busy());
    const bool active = controls::fist_stance() || knife || controls::one_hand_fist() >= 0 ||
                        knife_fight::in_hand() ||
                        airborne || now < g_active_until.load(std::memory_order_relaxed);
    if (!active) {
        clear_all();
        return;
    }
    if (now >= g_next_refresh) {
        g_next_refresh = now + 200.0;
        refresh(st);
    }
    for (Cand& c : g_c) step(c, now);
    publish();
}

float enter(const float* a, const float* d, const float* c, float r) {
    const float f[3] = {a[0] - c[0], a[1] - c[1], a[2] - c[2]};
    const float cc = dot3(f, f) - r * r;
    const float bb = dot3(f, d), aa = dot3(d, d);
    if (cc <= 0.0f) return bb < 0.0f ? 0.0f : -1.0f;
    if (aa < 1e-10f || bb >= 0.0f) return -1.0f;
    const float disc = bb * bb - aa * cc;
    if (disc < 0.0f) return -1.0f;
    const float t = (-bb - std::sqrt(disc)) / aa;
    return t >= 0.0f && t <= 1.0f ? t : -1.0f;
}

uint64_t send(const RdrvrActorState& st, const float* seg0, const float* seg1, const float* vel, Kind k, int radius_cm) {
    RdrvrGunMeleeArgs a{};
    for (int i = 0; i < 3; ++i) {
        a.seg[0][0][i] = seg0[i];
        a.seg[0][1][i] = seg1[i];
        a.vel[0][i] = vel[i];
    }
    a.guard = static_cast<uint64_t>(anchors::addr(anchors::Id::ScriptThreadCurrent));
    a.actor = static_cast<uint32_t>(st.actor);
    a.weapon = code_of(k);
    a.flags = 0;
    a.radius_cm = static_cast<uint16_t>(radius_cm);
    a.speed = 0.5f;
    uint64_t args[12];
    static_assert(sizeof(RdrvrGunMeleeArgs) <= sizeof(args), "the gun melee's args fit the request");
    std::memcpy(args, &a, sizeof(a));
    return api::queue_op(RDRVR_NATIVE_GUN_MELEE, args, 12, nullptr);
}

struct Direct {
    bool used = false;
    RdrvrMeleeHit h{};
    double ms = 0.0;
    bool landing = false;
};
std::mutex g_direct_mu;
Direct g_direct_q[4];
thread_local bool t_direct_hit = false;
thread_local bool t_landing = false;
void queue_direct(const RdrvrMeleeHit& h, bool landing = false) {
    std::lock_guard lk(g_direct_mu);
    for (Direct& d : g_direct_q)
        if (!d.used) {
            d.used = true;
            d.h = h;
            d.ms = log::now_ms();
            d.landing = landing;
            return;
        }
}
void run_direct(double now) {
    Direct q[4];
    {
        std::lock_guard lk(g_direct_mu);
        for (int i = 0; i < 4; ++i) {
            q[i] = g_direct_q[i];
            g_direct_q[i].used = false;
        }
    }
    for (const Direct& d : q) {
        if (!d.used) continue;
        if (now - d.ms > 300.0) continue;
        t_direct_hit = true;
        t_landing = d.landing;
        const int code = gun_melee::hit(&d.h);
        t_direct_hit = t_landing = false;
        if (code == RDRVR_MELEE_HIT_OK) g_direct_ok.fetch_add(1, std::memory_order_relaxed);
        const Kind dk = kind_of_code(d.h.weapon);
        log::info("[strike] the %s's direct hit on %s0x%x (%s): code %d (0 made, 4 handle, 5 victim, 6 blocked, 8 cooldown)",
                  d.landing ? "club fling" : name(dk), d.landing ? "the landed " : dk == kGrab ? "the grabbed " : "the ragdolled ", d.h.victim, d.h.bone,
                  code);
    }
}

struct ClubNote {
    uint32_t obj = 0;
    float dist = 0.0f, speed = 0.0f;
    bool two = false;
    double ms = 0.0;
};
struct ClubLand {
    uint32_t obj = 0;
    uintptr_t actor = 0;
    float dir[3] = {};
    float dist = 0.0f;
    double hit_ms = 0.0, until = 0.0;
};
constexpr float kFlingG = 9.8f;
std::mutex g_cf_mu;
ClubNote g_cf_note[4];
ClubLand g_cf_land[4];

float club_fling_dist(float speed, bool two) {
    const float lo = g_cf_slow.load(std::memory_order_relaxed), hi = g_cf_fast.load(std::memory_order_relaxed);
    const float t = std::clamp((speed - lo) / std::max(hi - lo, 0.1f), 0.0f, 1.0f);
    const float mn = g_cf_min.load(std::memory_order_relaxed), mx = g_cf_max.load(std::memory_order_relaxed);
    const float d = mn + (mx - mn) * t;
    return std::clamp(two ? d * g_cf_two.load(std::memory_order_relaxed) : d, 0.0f, 12.0f);
}
void club_note(uint32_t obj, float speed, bool two, double now) {
    if (!obj) return;
    const ClubNote n{obj, club_fling_dist(speed, two), speed, two, now};
    std::lock_guard lk(g_cf_mu);
    ClubNote* slot = nullptr;
    for (ClubNote& c : g_cf_note)
        if (c.obj == obj) slot = &c;
    for (ClubNote& c : g_cf_note)
        if (!slot || (slot->obj != obj && c.ms < slot->ms)) slot = &c;
    *slot = n;
}
bool club_take_note(uintptr_t victim, double now, ClubNote* out) {
    std::lock_guard lk(g_cf_mu);
    for (ClubNote& c : g_cf_note) {
        if (!c.obj || now - c.ms > 1500.0 || gun_melee::actor_ptr(c.obj) != victim) continue;
        *out = c;
        c = ClubNote{};
        return true;
    }
    return false;
}
void club_launch(uintptr_t victim, const float dir[3]) {
    const double now = log::now_ms();
    ClubNote n{};
    const bool noted = club_take_note(victim, now, &n);
    if (!noted) {
        g_cf_no_note.fetch_add(1, std::memory_order_relaxed);
        n.dist = club_fling_dist(0.0f, false);
    }
    const float d = n.dist;
    const float T = std::clamp(0.28f + 0.075f * d, 0.38f, 0.75f);
    const float vy = 0.5f * kFlingG * T, v = d / T;
    if (!(d > 0.05f) || !fps_move::shove(victim, dir[0] * v, dir[2] * v, vy, 1000.0f * T)) {
        g_shove_refused.fetch_add(1, std::memory_order_relaxed);
        log::limited("strike.fling", 10, "[strike] the club's fling (%.1f m) refused (no mover hook, or four shoves running)", d);
        return;
    }
    g_shoves.fetch_add(1, std::memory_order_relaxed);
    g_cf_launched.fetch_add(1, std::memory_order_relaxed);
    const float chance = g_kd_chance[kClub].load(std::memory_order_relaxed);
    const bool kd = noted && chance > 0.0f && (chance >= 1.0f || roll01() < chance);
    log::info("[strike] the club's fling: %.1f m (%s, the impact %.1f m/s%s): actor %p launched %.1f m/s along (%.2f %.2f), lift %.1f m/s, "
              "flight %.0f ms; %s",
              d, n.two ? "two hands" : "one hand", n.speed, noted ? "" : ", no touch noted: the least", reinterpret_cast<void*>(victim), v, dir[0],
              dir[2], vy, 1000.0f * T, kd ? "knocked down where they land" : noted ? "no knock-down this time (KnockDownClub)" : "no knock-down (no handle)");
    if (!kd) return;
    std::lock_guard lk(g_cf_mu);
    ClubLand* slot = &g_cf_land[0];
    for (ClubLand& l : g_cf_land)
        if (!l.obj || l.actor == victim || l.hit_ms < slot->hit_ms) {
            slot = &l;
            if (!l.obj || l.actor == victim) break;
        }
    *slot = ClubLand{n.obj, victim, {dir[0], 0.0f, dir[2]}, d, now, now + 1000.0 * T + 600.0};
}
void run_flings(double now) {
    ClubLand due[4];
    int n = 0;
    {
        std::lock_guard lk(g_cf_mu);
        for (ClubLand& l : g_cf_land) {
            if (!l.obj) continue;
            if (now - l.hit_ms < 550.0 || (now < l.until && fps_move::shoving(l.actor))) continue;
            due[n++] = l;
            l = ClubLand{};
        }
    }
    if (!n) return;
    RdrvrActorState st{};
    const bool me = api::actor_state(&st) && st.valid && st.actor;
    for (int i = 0; i < n; ++i) {
        const ClubLand& l = due[i];
        float p[3] = {}, hp = 0.0f;
        if (!me || !gun_melee::actor_root(l.obj, p, &hp)) {
            log::info("[strike] the club's fling over, %.0f ms after the hit: no knock-down (%s)", now - l.hit_ms, me ? "the person is gone" : "no John");
            continue;
        }
        RdrvrMeleeHit h{};
        h.victim = l.obj;
        h.attacker = static_cast<uint32_t>(st.actor);
        h.pos[0] = p[0], h.pos[1] = p[1] + 0.9f, h.pos[2] = p[2];
        float dn[3] = {l.dir[0], -0.5f, l.dir[2]};
        if (!norm3(dn)) dn[0] = 0.0f, dn[1] = -1.0f, dn[2] = 0.0f;
        for (int j = 0; j < 3; ++j) h.dir[j] = dn[j];
        h.speed = 3.0f;
        h.weapon = code_of(kGrab);
        std::snprintf(h.bone, sizeof(h.bone), "%s", "spine03");
        queue_direct(h, true);
        g_direct.fetch_add(1, std::memory_order_relaxed);
        g_cf_landed_kd.fetch_add(1, std::memory_order_relaxed);
        log::info("[strike] the club's fling over, %.0f ms after the hit (%.1f m asked; the shove %s): the knock-down where they landed", now - l.hit_ms,
                  l.dist, now >= l.until ? "still on at its limit" : "ended");
    }
}

std::atomic<bool> g_terror_on{true};
std::atomic<float> g_terror_r{12.0f}, g_terror_f1{25.0f}, g_terror_f2{15.0f};
std::atomic<uint64_t> g_terrors{0}, g_terror_fled{0};
std::mutex g_terror_mu;
bool g_terror_req = false;
uintptr_t g_terror_victim = 0;
constexpr int kTerrorMax = 16;
struct TerrorJob {
    int stage = 0;
    double ms = 0.0;
    int n = 0;
    uint32_t obj[kTerrorMax] = {}, actor[kTerrorMax] = {};
    uint64_t q[kTerrorMax][2] = {};
    bool human[kTerrorMax] = {}, alive[kTerrorMax] = {};
};
TerrorJob g_tj;
uint64_t f32bits(float f) {
    uint32_t u = 0;
    std::memcpy(&u, &f, sizeof(u));
    return u;
}
void queue_terror(uintptr_t victim) {
    if (!g_terror_on.load(std::memory_order_relaxed)) return;
    std::lock_guard lk(g_terror_mu);
    g_terror_req = true;
    g_terror_victim = victim;
}
void terror_step(double now) {
    TerrorJob& j = g_tj;
    if (j.stage == 0) {
        uintptr_t victim = 0;
        {
            std::lock_guard lk(g_terror_mu);
            if (!g_terror_req) return;
            g_terror_req = false;
            victim = g_terror_victim;
        }
        RdrvrActorState st{};
        if (!api::actor_state(&st) || !st.valid) return;
        static uint32_t all[1024];
        const int n = gun_melee::actor_handles(all, 1024, true);
        const float r = g_terror_r.load(std::memory_order_relaxed);
        j = TerrorJob{};
        for (int i = 0; i < n && j.n < kTerrorMax; ++i) {
            if (all[i] == static_cast<uint32_t>(st.object) || gun_melee::actor_ptr(all[i]) == victim) continue;
            float p[3], hp = 0.0f;
            if (!gun_melee::actor_root(all[i], p, &hp) || !(hp > 0.0f)) continue;
            const float dx = p[0] - st.pos[0], dy = p[1] - st.pos[1], dz = p[2] - st.pos[2];
            if (dx * dx + dy * dy + dz * dz > r * r) continue;
            j.obj[j.n] = all[i];
            const uint64_t a[1] = {all[i]};
            j.q[j.n][0] = api::queue_native(0x34F0AD96u, a, 1);
            ++j.n;
        }
        g_terrors.fetch_add(1, std::memory_order_relaxed);
        log::info("[strike] the finishing stomp's terror: %d living actor(s) within %.0f m asked for", j.n, r);
        if (j.n) {
            j.stage = 1;
            j.ms = now;
        }
        return;
    }
    RdrvrNativeResult res{};
    if (now - j.ms > 1500.0) {
        for (int i = 0; i < j.n; ++i)
            for (uint64_t& q : j.q[i])
                if (q) api::cancel_op(q), q = 0;
        log::info("[strike] the terror's natives took too long: given up at stage %d", j.stage);
        j = TerrorJob{};
        return;
    }
    bool pending = false;
    for (int i = 0; i < j.n; ++i)
        for (int k = 0; k < 2; ++k) {
            if (!j.q[i][k]) continue;
            if (!api::wait_native(j.q[i][k], &res, 0)) {
                pending = true;
                continue;
            }
            j.q[i][k] = 0;
            if (j.stage == 1) j.actor[i] = static_cast<uint32_t>(res.value);
            else (k == 0 ? j.human[i] : j.alive[i]) = (res.value & 0xff) != 0;
        }
    if (pending) return;
    if (j.stage == 1) {
        for (int i = 0; i < j.n; ++i) {
            if (!j.actor[i] || j.actor[i] == 0xffffffffu) continue;
            const uint64_t a[1] = {j.actor[i]};
            j.q[i][0] = api::queue_native(0x882C84DCu, a, 1);
            j.q[i][1] = api::queue_native(0x2F232639u, a, 1);
        }
        j.stage = 2;
        return;
    }
    RdrvrActorState st{};
    int fled = 0;
    if (api::actor_state(&st) && st.valid && st.actor) {
        for (int i = 0; i < j.n; ++i) {
            if (!j.human[i] || !j.alive[i] || !j.actor[i]) continue;
            const uint64_t a[7] = {j.actor[i], static_cast<uint64_t>(static_cast<uint32_t>(st.actor)), f32bits(g_terror_f1.load(std::memory_order_relaxed)),
                                   f32bits(g_terror_f2.load(std::memory_order_relaxed)), 0, 0, 0};
            if (api::queue_native(0x2CF32A98u, a, 7)) ++fled;
        }
    }
    g_terror_fled.fetch_add(static_cast<uint64_t>(fled), std::memory_order_relaxed);
    log::info("[strike] the finishing stomp's terror: %d of %d actor(s) told to flee from John (TASK_FLEE_ACTOR %.0f, %.0f)", fled, j.n,
              g_terror_f1.load(), g_terror_f2.load());
    j = TerrorJob{};
}

constexpr uint32_t kNCreateLeash = 0x9BCC06E2u;
constexpr uint32_t kNAttachBone = 0x82A73B3Du;
constexpr uint32_t kNStayConstrained = 0x5A72DD49u;
constexpr uint32_t kNAttachWorld = 0x0FCDB481u;
constexpr uint32_t kNConstrain = 0x8EA68EB5u;
constexpr uint32_t kNConstraintLength = 0x7F190CA3u;
constexpr uint32_t kNReleaseConstraint = 0x7A1376B0u;
constexpr uint32_t kNDestroyObject = 0x21144994u;
constexpr uint32_t kNBonePosition = 0x30516389u;
constexpr uint32_t kNIsActorRagdoll = 0x3918D335u;
constexpr float kRopeLandH = 0.30f;
constexpr double kRopeAskMs = 600.0, kRopeRestMs = 1200.0, kRopeMoveMs = 8.0;
const char* const kFlingRopeName = "rdrvrFling";
uint64_t pack2(float a, float b) { return f32bits(a) | (f32bits(b) << 32); }

struct ClubRope {
    int stage = 0;
    uint32_t obj = 0, leash = 0;
    float dir[3] = {};
    float dist = 0.0f, speed = 0.0f;
    bool two = false;
    float ground = 0.0f;
    float p0[3] = {};
    float vh = 0.0f, vy = 0.0f, T = 0.0f, t_let = 0.0f;
    float rel[3] = {};
    bool have_c = false, have_b = false, rel_ok = false;
    int rag = -1;
    double hit_ms = 0.0, asked_ms = 0.0, t0 = 0.0, moved_ms = 0.0, let_ms = 0.0;
    uint64_t create_id = 0, bone_id = 0, rag_id = 0, read_id = 0;
};
std::mutex g_rope_mu;
ClubRope g_rope[4];

void club_rope(uintptr_t victim, const float dir[3]) {
    const double now = log::now_ms();
    ClubNote n{};
    if (!club_take_note(victim, now, &n)) {
        g_cf_no_note.fetch_add(1, std::memory_order_relaxed);
        log::limited("strike.rope", 10, "[strike] the club knocked actor %p down, no touch noted (no handle): no rope throw", reinterpret_cast<void*>(victim));
        return;
    }
    std::lock_guard lk(g_rope_mu);
    ClubRope* slot = nullptr;
    for (ClubRope& r : g_rope) {
        if (r.stage > 0 && r.obj == n.obj) return;
        if (r.stage == 0 && !slot) slot = &r;
    }
    if (!slot) {
        g_cf_rope_busy.fetch_add(1, std::memory_order_relaxed);
        log::limited("strike.rope", 10, "[strike] the club knocked 0x%x down: no rope throw (four already on)", n.obj);
        return;
    }
    *slot = ClubRope{};
    slot->stage = 1;
    slot->obj = n.obj;
    slot->dir[0] = dir[0], slot->dir[2] = dir[2];
    slot->dist = n.dist, slot->speed = n.speed, slot->two = n.two;
    slot->hit_ms = now;
    log::info("[strike] the club's hit knocked 0x%x down: the rope throws them %.1f m (%s, the impact %.1f m/s) along (%.2f %.2f)", n.obj, n.dist,
              n.two ? "two hands" : "one hand", n.speed, dir[0], dir[2]);
}

bool rope_vec(const RdrvrNativeResult& r, float out[3]) {
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(r.vec[i]) || std::fabs(r.vec[i]) > 9000.0f) return false;
    out[0] = r.vec[0], out[1] = r.vec[1], out[2] = r.vec[2];
    return true;
}
float level_dist(const float a[3], const float b[3]) { return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[2] - b[2]) * (a[2] - b[2])); }
void rope_point(const ClubRope& r, float t, float out[3]) {
    out[0] = r.p0[0] + r.dir[0] * r.vh * t;
    out[1] = r.p0[1] + r.vy * t - 0.5f * kFlingG * t * t;
    out[2] = r.p0[2] + r.dir[2] * r.vh * t;
}
void rope_end(const ClubRope& r, const float p[3]) {
    const uint64_t a[6] = {r.leash, pack2(p[0], p[1]), f32bits(p[2]), 0, 0, 1};
    api::queue_native(kNAttachWorld, a, 6, 0);
}
void rope_free(const ClubRope& r) {
    const uint64_t a[1] = {r.leash};
    api::queue_native(kNReleaseConstraint, a, 1, 0);
    api::queue_native(kNDestroyObject, a, 1, 0);
}
uint64_t rope_read(const ClubRope& r) {
    const uint64_t a[3] = {r.obj, reinterpret_cast<uint64_t>(g_rope_bone), 0};
    return api::queue_native(kNBonePosition, a, 3, 3);
}
void run_ropes(double now, bool on) {
    std::lock_guard lk(g_rope_mu);
    for (ClubRope& r : g_rope) {
        if (r.stage == 0) continue;
        RdrvrNativeResult res{};
        if (r.stage == -1) {
            if (!r.have_c && api::wait_native(r.create_id, &res, 0)) {
                const uint64_t a[1] = {static_cast<uint32_t>(res.value)};
                if (a[0]) api::queue_native(kNDestroyObject, a, 1, 0);
                r = ClubRope{};
            } else if (r.have_c || now - r.asked_ms > 3000.0) {
                r = ClubRope{};
            }
            continue;
        }
        if (!on && r.stage <= 3) {
            if (r.stage == 3) rope_free(r);
            if (r.stage == 2) {
                if (r.have_c && r.leash) {
                    const uint64_t a[1] = {r.leash};
                    api::queue_native(kNDestroyObject, a, 1, 0);
                }
                if (!r.have_c) {
                    r.stage = -1;
                    continue;
                }
            }
            r = ClubRope{};
            continue;
        }
        if (r.stage == 1) {
            float root[3] = {}, hp = 0.0f;
            if (!gun_melee::actor_root(r.obj, root, &hp)) {
                g_cf_rope_fail.fetch_add(1, std::memory_order_relaxed);
                log::info("[strike] the rope throw of 0x%x: the person is gone", r.obj);
                r = ClubRope{};
                continue;
            }
            r.ground = root[1];
            r.p0[0] = root[0], r.p0[1] = root[1] + 1.1f, r.p0[2] = root[2];
            const float rad = g_rope_radius.load(std::memory_order_relaxed);
            const uint64_t a[15] = {r.obj, reinterpret_cast<uint64_t>(kFlingRopeName), f32bits(10.0f), 5, 1, f32bits(rad), f32bits(10.0f),
                                    f32bits(10000.0f), f32bits(200.0f), f32bits(8.0f), f32bits(100.0f), f32bits(1.0f), 1, 0, 0};
            r.create_id = api::queue_native(kNCreateLeash, a, 15, 0);
            r.bone_id = rope_read(r);
            const uint64_t c[1] = {r.obj};
            r.rag_id = api::queue_native(kNIsActorRagdoll, c, 1, 0);
            r.asked_ms = now;
            r.stage = 2;
            continue;
        }
        if (r.stage == 2) {
            if (!r.have_c && api::wait_native(r.create_id, &res, 0)) r.have_c = true, r.leash = static_cast<uint32_t>(res.value);
            if (!r.have_b && api::wait_native(r.bone_id, &res, 0)) {
                r.have_b = true;
                float b[3] = {};
                if (rope_vec(res, b) && std::fabs(b[1] - r.ground) < 3.0f && level_dist(b, r.p0) < 3.0f) r.p0[0] = b[0], r.p0[1] = b[1], r.p0[2] = b[2];
            }
            if (r.rag < 0 && r.rag_id && api::wait_native(r.rag_id, &res, 0)) r.rag = (res.value & 0xff) != 0 ? 1 : 0;
            if (r.have_c && !r.leash) {
                g_cf_rope_fail.fetch_add(1, std::memory_order_relaxed);
                log::info("[strike] the rope throw of 0x%x: no rope made (the game refused)", r.obj);
                r = ClubRope{};
                continue;
            }
            if (!r.have_c || (!r.have_b && now - r.asked_ms < 150.0)) {
                if (now - r.asked_ms > kRopeAskMs) {
                    g_cf_rope_fail.fetch_add(1, std::memory_order_relaxed);
                    log::info("[strike] the rope throw of 0x%x: no answer in %.0f ms (rope %d, bone %d)", r.obj, kRopeAskMs, r.have_c, r.have_b);
                    if (r.have_c) {
                        const uint64_t a[1] = {r.leash};
                        api::queue_native(kNDestroyObject, a, 1, 0);
                        r = ClubRope{};
                    } else {
                        r.stage = -1;
                    }
                }
                continue;
            }
            const float d = r.dist;
            const float h0 = std::clamp(r.p0[1] - r.ground, 0.1f, 2.5f);
            r.T = std::clamp(0.28f + 0.075f * d, 0.38f, 0.75f);
            r.vh = d / r.T;
            r.vy = (kRopeLandH - h0) / r.T + 0.5f * kFlingG * r.T;
            r.t_let = r.T * std::clamp(g_rope_share.load(std::memory_order_relaxed), 0.1f, 1.0f);
            const uint64_t ab[10] = {r.leash, r.obj, reinterpret_cast<uint64_t>(g_rope_bone), 0, 0, 0, 0, 0, 1, 1};
            api::queue_native(kNAttachBone, ab, 10, 0);
            const uint64_t as[2] = {r.leash, 1};
            api::queue_native(kNStayConstrained, as, 2, 0);
            rope_end(r, r.p0);
            const uint64_t ac[1] = {r.leash};
            api::queue_native(kNConstrain, ac, 1, 0);
            const uint64_t al[2] = {r.leash, f32bits(g_rope_len.load(std::memory_order_relaxed))};
            api::queue_native(kNConstraintLength, al, 2, 0);
            r.t0 = r.moved_ms = now;
            r.stage = 3;
            g_cf_roped.fetch_add(1, std::memory_order_relaxed);
            log::info("[strike] the rope throw of 0x%x: tied by the %s %.2f m up (ragdolled %d), %.0f ms after the hit; its end runs %.1f m along "
                      "(%.2f %.2f) in %.0f ms (%.1f m/s, up %.1f m/s), let go at %.0f ms",
                      r.obj, g_rope_bone, h0, r.rag, now - r.hit_ms, d, r.dir[0], r.dir[2], 1000.0f * r.T, r.vh, r.vy, 1000.0f * r.t_let);
            continue;
        }
        if (r.stage == 3) {
            const float t = static_cast<float>((now - r.t0) / 1000.0);
            if (t >= r.t_let) {
                float p[3];
                rope_point(r, r.t_let, p);
                rope_end(r, p);
                rope_free(r);
                r.read_id = rope_read(r);
                r.let_ms = now;
                r.stage = 4;
            } else if (now - r.moved_ms >= kRopeMoveMs) {
                float p[3];
                rope_point(r, t, p);
                rope_end(r, p);
                r.moved_ms = now;
            }
            continue;
        }
        if (r.stage == 4) {
            if (api::wait_native(r.read_id, &res, 0)) {
                r.rel_ok = rope_vec(res, r.rel);
                r.read_id = 0;
            }
            if (now - r.let_ms >= kRopeRestMs) {
                r.read_id = rope_read(r);
                r.stage = 5;
            }
            continue;
        }
        if (r.stage == 5) {
            float rest[3] = {};
            const bool got = api::wait_native(r.read_id, &res, 0);
            if (!got && now - r.let_ms < kRopeRestMs + 1000.0) continue;
            const bool rest_ok = got && rope_vec(res, rest);
            char a[48] = "?", b[48] = "?";
            if (r.rel_ok) std::snprintf(a, sizeof(a), "%.2f m (%.2f m up)", level_dist(r.rel, r.p0), r.rel[1] - r.ground);
            if (rest_ok) std::snprintf(b, sizeof(b), "%.2f m", level_dist(rest, r.p0));
            log::info("[strike] the rope throw of 0x%x: asked %.1f m; its %s from where it was tied: %s when let go, landed %s (1.2 s later)", r.obj, r.dist,
                      g_rope_bone, a, b);
            r = ClubRope{};
        }
    }
}

uint64_t sweep(const RdrvrActorState& st, const float* p0, const float* p1, float R, const float* vel, float min_speed, Kind k, float* near_out,
               bool* direct = nullptr, const uint32_t* skip = nullptr, int nskip = 0, uint32_t* obj_out = nullptr) {
    g_sweeps.fetch_add(1, std::memory_order_relaxed);
    if (direct) *direct = false;
    if (obj_out) *obj_out = 0;
    const bool allow_rag = k == kStomp || k == kAirStomp;
    Pub c[kCand];
    copy_pub(c);
    const double now = log::now_ms();
    const float d[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
    float best_t = 2.0f, nearest = 1e9f;
    int bi = -1, bb = -1;
    for (int i = 0; i < kCand; ++i) {
        if (!c[i].fit || (c[i].rag && !allow_rag) || now - c[i].bone_ms > 300.0) continue;
        bool skipped = false;
        for (int s = 0; s < nskip && skip; ++s) skipped = skipped || skip[s] == c[i].obj;
        if (skipped) continue;
        for (int b = 0; b < kBones; ++b) {
            if (!c[i].bok[b]) continue;
            {
                const float dd = dot3(d, d);
                float tc = dd > 1e-10f ? ((c[i].bone[b][0] - p0[0]) * d[0] + (c[i].bone[b][1] - p0[1]) * d[1] + (c[i].bone[b][2] - p0[2]) * d[2]) / dd : 0.0f;
                tc = tc < 0.0f ? 0.0f : tc > 1.0f ? 1.0f : tc;
                const float q[3] = {p0[0] + tc * d[0] - c[i].bone[b][0], p0[1] + tc * d[1] - c[i].bone[b][1], p0[2] + tc * d[2] - c[i].bone[b][2]};
                nearest = std::min(nearest, std::max(0.0f, len3(q) - kBoneR[b] - R));
            }
            const float t = enter(p0, d, c[i].bone[b], kBoneR[b] + R);
            if (t < 0.0f || t >= best_t) continue;
            best_t = t;
            bi = i;
            bb = b;
        }
    }
    if (near_out) *near_out = nearest < 1e8f ? nearest : -1.0f;
    if (bi < 0) return 0;
    g_touches.fetch_add(1, std::memory_order_relaxed);
    if (obj_out) *obj_out = c[bi].obj;
    const float* bone = c[bi].bone[bb];
    const float p[3] = {p0[0] + best_t * d[0], p0[1] + best_t * d[1], p0[2] + best_t * d[2]};
    float into[3] = {bone[0] - p[0], bone[1] - p[1], bone[2] - p[2]}, mv[3] = {vel[0], vel[1], vel[2]}, dir[3];
    const bool has_into = norm3(into), has_mv = norm3(mv);
    const bool club_into = k == kClub && has_into && std::sqrt(into[0] * into[0] + into[2] * into[2]) > 0.3f;
    for (int j = 0; j < 3; ++j) dir[j] = club_into ? into[j] : (has_mv ? mv[j] : 0.0f) + (has_into ? into[j] : 0.0f);
    if (!norm3(dir)) dir[0] = 0.0f, dir[1] = 0.0f, dir[2] = -1.0f;
    const float speed = std::max(len3(vel), min_speed);
    if (c[bi].rag) {
        RdrvrMeleeHit h{};
        h.victim = c[bi].actor_h;
        h.attacker = static_cast<uint32_t>(st.actor);
        for (int j = 0; j < 3; ++j) h.pos[j] = p[j], h.dir[j] = dir[j];
        h.speed = speed;
        h.weapon = code_of(k);
        std::snprintf(h.bone, sizeof(h.bone), "%s", kBoneName[bb]);
        queue_direct(h);
        g_direct.fetch_add(1, std::memory_order_relaxed);
        if (direct) *direct = true;
        log::info("[strike] the %s's %.2f m sphere touched the ragdolled object 0x%x's %s at %.0f%% of its path: a direct hit queued", name(k), R, c[bi].obj,
                  kBoneName[bb], 100.0f * best_t);
        return 0;
    }
    const float back = kBoneR[bb] + kPluginStrikeR + 0.25f;
    const float s0[3] = {bone[0] - dir[0] * back, bone[1] - dir[1] * back, bone[2] - dir[2] * back};
    const float s1[3] = {bone[0] + dir[0] * 0.02f, bone[1] + dir[1] * 0.02f, bone[2] + dir[2] * 0.02f};
    const float v[3] = {dir[0] * speed, dir[1] * speed, dir[2] * speed};
    const uint64_t id = send(st, s0, s1, v, k, 150);
    if (id) g_crafted.fetch_add(1, std::memory_order_relaxed);
    log::info("[strike] the %s's %.2f m sphere touched object 0x%x's %s at %.0f%% of its path (%.1f m/s): request %llu into the bone", name(k), R,
              c[bi].obj, kBoneName[bb], 100.0f * best_t, speed, static_cast<unsigned long long>(id));
    return id;
}

std::mutex g_kick_mu;
uint32_t g_kick_obj = 0;
float g_kick_tgt[3] = {};
Kind g_kick_kind = kNone;
bool g_whoosh_done = false;

bool head_dir(float d[3]) { return camera_lever::head_forward(d); }
float head_pitch_rad() {
    float d[3];
    if (!head_dir(d)) return 0.0f;
    return std::asin(std::clamp(d[1], -1.0f, 1.0f));
}
float kick_pitch_now() {
    const float f = g_pitch_follow.load(std::memory_order_relaxed);
    const float b = f * head_pitch_rad() * 57.2957795f;
    return std::clamp(b, g_pitch_min.load(std::memory_order_relaxed), g_pitch_max.load(std::memory_order_relaxed)) * 0.0174532925f;
}
bool target_now(float out[3]) {
    std::lock_guard lk(g_kick_mu);
    if (!g_kick_obj) return false;
    Pub c[kCand];
    copy_pub(c);
    for (const Pub& p : c)
        if (p.obj == g_kick_obj) std::memcpy(g_kick_tgt, p.root, sizeof(g_kick_tgt));
    std::memcpy(out, g_kick_tgt, sizeof(g_kick_tgt));
    return true;
}

struct HandState {
    bool have_prev = false;
    float prev[3] = {};
    double prev_ms = 0.0;
    double window_until = 0.0;
    bool struck = false;
    Kind kind = kPunch;
};
HandState g_hand[2];

void play(audio::Fx fx, float gain, float pan) {
    if (!g_sounds.load(std::memory_order_relaxed)) return;
    audio::fx(fx, gain * g_sound_vol.load(std::memory_order_relaxed), pan);
}
const char* fist_mode_name() {
    const int m = g_fist_mode.load(std::memory_order_relaxed);
    return m == 0 ? "the game" : m == 1 ? "the mod" : m == 2 ? "both" : "auto (the mod with fresh bones near, else the game)";
}
bool fresh_target_near(const RdrvrActorState& st) {
    Pub c[kCand];
    copy_pub(c);
    const double now = log::now_ms();
    for (const Pub& p : c) {
        if (!p.fit || p.rag || now - p.bone_ms > 300.0) continue;
        const float dx = p.root[0] - st.pos[0], dz = p.root[2] - st.pos[2];
        if (dx * dx + dz * dz <= 2.5f * 2.5f) return true;
    }
    return false;
}

}

const char* name(Kind k) {
    switch (k) {
        case kPunch: return "punch";
        case kChop: return "chop";
        case kKick: return "kick";
        case kAirKick: return "air kick";
        case kStomp: return "stomp";
        case kAirStomp: return "air stomp";
        case kKnife: return "knife";
        case kGrab: return "neck grab";
        case kClub: return "club";
        default: return "none";
    }
}

void init() {
    g_on = config::get_bool("Strike", "On", true);
    const std::string fm = config::get_string("Strike", "FistStrike", "auto");
    g_fist_mode = fm == "game" ? 0 : fm == "both" ? 2 : fm == "mod" ? 1 : 3;
    g_chop = config::get_bool("Strike", "Chop", true);
    g_r_fist = clampf(config::get_float("Strike", "FistSphere", 0.099f), 0.03f, 0.30f, 0.099f);
    g_r_chop = clampf(config::get_float("Strike", "ChopSphere", 0.145f), 0.03f, 0.30f, 0.145f);
    g_r_foot = clampf(config::get_float("Strike", "FootSphere", 0.25f), 0.05f, 0.40f, 0.25f);
    {
        const char* key[2][2] = {{"FistCenterL", "FistCenterR"}, {"ChopCenterL", "ChopCenterR"}};
        const char* def[2][2] = {{"0.0252 -0.0491 -0.0043", "-0.0238 -0.0454 -0.0051"}, {"0.0086 -0.0872 -0.0102", "-0.0084 -0.0868 -0.0069"}};
        for (int s = 0; s < 2; ++s)
            for (int h = 0; h < 2; ++h) {
                float v[3] = {};
                const std::string t = config::get_string("Strike", key[s][h], def[s][h]);
                if (sscanf_s(t.c_str(), "%f %f %f", &v[0], &v[1], &v[2]) == 3)
                    for (int k = 0; k < 3; ++k) g_center[s][h][k] = std::isfinite(v[k]) ? std::clamp(v[k], -0.3f, 0.3f) : 0.0f;
            }
    }
    g_home = config::get_bool("Strike", "KickHome", true);
    g_home_range = clampf(config::get_float("Strike", "KickHomeRange", 2.0f), 0.5f, 4.0f, 2.0f);
    g_home_cone = clampf(config::get_float("Strike", "KickHomeCone", 50.0f), 5.0f, 90.0f, 50.0f);
    g_home_max_yaw = clampf(config::get_float("Strike", "KickHomeMaxYaw", 75.0f), 0.0f, 120.0f, 75.0f);
    g_air_range = clampf(config::get_float("Strike", "AirKickHomeRange", 2.5f), 0.5f, 3.4f, 2.5f);
    g_air_arc = clampf(config::get_float("Strike", "AirKickHomeArc", 160.0f), 10.0f, 300.0f, 160.0f);
    log::info("[strike] the jump kick homes on the nearest within %.1f m (a sphere) and a %.0f deg arc in front, its air dash sized to "
              "the gap (AirKickHomeRange, AirKickHomeArc)", g_air_range.load(), g_air_arc.load());
    g_reach = clampf(config::get_float("Strike", "KickReach", 1.05f), 0.5f, 2.0f, 1.05f);
    g_lunge = clampf(config::get_float("Strike", "KickLunge", 1.0f), 0.0f, 2.0f, 1.0f);
    g_lunge_ms = clampf(config::get_float("Strike", "KickLungeMs", 180.0f), 60.0f, 400.0f, 180.0f);
    g_pitch_follow = clampf(config::get_float("Strike", "KickPitchFollow", 0.5f), 0.0f, 1.5f, 0.5f);
    g_pitch_min = clampf(config::get_float("Strike", "KickPitchMin", -20.0f), -60.0f, 0.0f, -20.0f);
    g_pitch_max = clampf(config::get_float("Strike", "KickPitchMax", 25.0f), 0.0f, 60.0f, 25.0f);
    g_needs_grips = config::get_bool("Strike", "KickNeedsGrips", false);
    const float defm[kKinds] = {1.0f, 1.5f, 4.0f, 3.0f, 5.0f, 1.0f, 1.0f, 1.5f, 1.0f};
    const char* mk[kKinds] = {"", "FlingPunch", "FlingChop", "FlingKick", "FlingAirKick", "FlingStomp", "FlingAirStomp", "FlingKnife", ""};
    for (int k = 1; k <= kKnife; ++k) g_mult[k] = clampf(config::get_float("Strike", mk[k], defm[k]), 0.0f, 10.0f, defm[k]);
    g_mult[0] = 1.0f;
    g_mult[kGrab] = 1.0f;
    const float defkd[kKinds] = {0.0f, 0.0f, 1.0f, 0.5f, 1.0f, 1.0f, 1.0f, 0.0f, 1.0f};
    const char* kk[kKinds] = {"", "KnockDownPunch", "KnockDownChop", "KnockDownKick", "KnockDownAirKick", "KnockDownStomp", "KnockDownAirStomp", "KnockDownKnife", ""};
    for (int k = 1; k <= kKnife; ++k) g_kd_chance[k] = clampf(config::get_float("Strike", kk[k], defkd[k]), 0.0f, 1.0f, defkd[k]);
    g_kd_chance[0] = 0.0f;
    g_kd_chance[kGrab] = 1.0f;
    g_mult[kClub] = clampf(config::get_float("Strike", "FlingClub", 3.0f), 0.0f, 10.0f, 3.0f);
    g_kd_chance[kClub] = clampf(config::get_float("Strike", "KnockDownClub", 1.0f), 0.0f, 1.0f, 1.0f);
    {
        const std::string cm = config::get_string("Strike", "Club", "top");
        g_club_mode = cm == "off" || cm == "0" ? 0 : cm == "any" ? 2 : 1;
    }
    g_club_speed = clampf(config::get_float("Strike", "ClubSpeed", 8.0f), 1.0f, 25.0f, 8.0f);
    {
        const float grab_r = std::clamp(config::get_float("Reload", "GrabAnywhereRadius", 0.10f), 0.03f, 0.25f);
        g_club_radius = clampf(config::get_float("Strike", "ClubRadius", grab_r), 0.02f, 0.30f, grab_r);
    }
    g_dmg_club = clampf(config::get_float("Strike", "ClubDamage", 30.0f), 0.1f, 1000.0f, 30.0f);
    {
        const int cf = config::get_int("Strike", "ClubFling", 2);
        g_club_fling = cf >= 0 && cf <= 2 ? cf : 2;
    }
    g_cf_min = clampf(config::get_float("Strike", "ClubFlingMin", 1.5f), 0.0f, 8.0f, 1.5f);
    g_cf_max = clampf(config::get_float("Strike", "ClubFlingMax", 2.0f), g_cf_min.load(), 10.0f, 2.0f);
    g_cf_two = clampf(config::get_float("Strike", "ClubFlingTwoHands", 2.5f), 0.5f, 5.0f, 2.5f);
    g_cf_slow = clampf(config::get_float("Strike", "ClubFlingSlow", 2.0f), 0.0f, 20.0f, 2.0f);
    g_cf_fast = clampf(config::get_float("Strike", "ClubFlingFast", 10.0f), g_cf_slow.load() + 0.5f, 40.0f, 10.0f);
    {
        const std::string b = config::get_string("Strike", "ClubRopeBone", "spine03");
        const bool good = !b.empty() && b.size() < sizeof(g_rope_bone) &&
                          std::all_of(b.begin(), b.end(), [](char ch) { return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_'; });
        std::snprintf(g_rope_bone, sizeof(g_rope_bone), "%s", good ? b.c_str() : "spine03");
    }
    g_rope_len = clampf(config::get_float("Strike", "ClubRopeLength", 0.10f), 0.02f, 1.0f, 0.10f);
    g_rope_share = clampf(config::get_float("Strike", "ClubRopeShare", 1.0f), 0.1f, 1.0f, 1.0f);
    g_rope_radius = clampf(config::get_float("Hands", "GrabRopeRadius", 0.002f), 0.0005f, 0.05f, 0.002f);
    const int cfm = g_club_fling.load();
    log::info("[strike] Caveman John: Club %s (a carried long gun swung past %.1f m/s hits along its whole length: the grab cylinder, radius "
              "%.2f m; each person once a swing), ClubFling %d (%s; %.1f-%.1f m one-handed at %.0f-%.0f m/s, x%.1f two-handed: %.1f-%.1f m; "
              "KnockDownClub %.2f%s), FlingClub %.1f (ClubFling 0), ClubDamage %.0f",
              g_club_mode.load() == 0 ? "off" : g_club_mode.load() == 2 ? "any" : "top", g_club_speed.load(), g_club_radius.load(), cfm,
              cfm == 2 ? "knocked down at the hit, thrown by the rope" : cfm == 1 ? "launched on their feet" : "off", g_cf_min.load(), g_cf_max.load(),
              g_cf_slow.load(), g_cf_fast.load(), g_cf_two.load(), club_fling_dist(0.0f, true), club_fling_dist(1e9f, true), g_kd_chance[kClub].load(),
              cfm == 1 ? " where they land" : cfm == 2 ? " at the hit" : "", g_mult[kClub].load(), g_dmg_club.load());
    if (cfm == 2)
        log::info("[strike] ClubFling 2's rope: tied by the %s, ClubRopeLength %.2f m, let go at ClubRopeShare %.2f of the flight, radius %.4f m "
                  "([Hands] GrabRopeRadius)",
                  g_rope_bone, g_rope_len.load(), g_rope_share.load(), g_rope_radius.load());
    g_push_no_kd = clampf(config::get_float("Strike", "PushWithoutKnockDown", 0.4f), 0.0f, 1.0f, 0.4f);
    g_rng ^= static_cast<uint32_t>(GetTickCount64() * 2654435761ull);
    if (!g_rng) g_rng = 0x9E3779B9u;
    g_dmg_punch = clampf(config::get_float("Strike", "PunchDamage", 25.0f), 0.1f, 1000.0f, 25.0f);
    g_dmg_chop = clampf(config::get_float("Strike", "ChopDamage", 35.0f), 0.1f, 1000.0f, 35.0f);
    g_dmg_kick = clampf(config::get_float("Strike", "KickDamage", 20.0f), 0.1f, 1000.0f, 20.0f);
    g_dmg_stomp = clampf(config::get_float("Strike", "StompDamage", 50.0f), 0.1f, 1000.0f, 50.0f);
    g_stomp_ko_secs = clampf(config::get_float("Strike", "StompKnockOutSecs", -1.0f), -1.0f, 100000.0f, -1.0f);
    {
        const std::string fg = config::get_string("Strike", "StompForGood", "down");
        g_forgood_mode = fg == "never" ? 0 : fg == "always" ? 2 : 1;
    }
    g_terror_on = config::get_bool("Strike", "StompTerror", true);
    g_terror_r = clampf(config::get_float("Strike", "StompTerrorRadius", 12.0f), 1.0f, 50.0f, 12.0f);
    {
        float a = 25.0f, b = 15.0f;
        const std::string t = config::get_string("Strike", "StompTerrorFlee", "25 15");
        if (sscanf_s(t.c_str(), "%f %f", &a, &b) == 2 && std::isfinite(a) && std::isfinite(b) && a > 0.0f && b > 0.0f) {
            g_terror_f1 = std::min(a, 200.0f);
            g_terror_f2 = std::min(b, 200.0f);
        }
    }
    g_fling_base = clampf(config::get_float("Strike", "FlingBase", 1.5f), 0.0f, 10.0f, 1.5f);
    g_fling_ms = clampf(config::get_float("Strike", "FlingMs", 250.0f), 50.0f, 1500.0f, 250.0f);
    g_lift_at = clampf(config::get_float("Strike", "FlingLiftAt", 3.0f), 1.0f, 11.0f, 3.0f);
    g_lift = clampf(config::get_float("Strike", "FlingLift", 2.5f), 0.0f, 8.0f, 2.5f);
    g_fling_max = clampf(config::get_float("Strike", "FlingMaxSpeed", 9.0f), 0.5f, 20.0f, 9.0f);
    g_sounds = config::get_bool("Strike", "Sounds", true);
    g_sound_vol = clampf(config::get_float("Strike", "SoundVolume", 0.8f), 0.0f, 1.0f, 0.8f);
    g_whoosh_ms = clampf(config::get_float("Strike", "WhooshMs", 60.0f), 0.0f, 400.0f, 60.0f);
    audio::set_fx_enabled(g_on.load() && g_sounds.load());
    api::set_tick_hook(tick, 3);
    log::info("[strike] on %d: fists by %s, chop %d, spheres fist %.2f chop %.2f foot %.2f m; homing kick %d (range %.1f m, cone %.0f deg, lunge %.2f m), "
              "pitch follow %.2f (%.0f..%.0f deg), kick needs grips %d; knockback x punch %.1f knife %.1f kick %.1f air kick %.1f chop %.1f stomp %.1f "
              "(base %.1f m/s, lift from x%.1f); knock-down chance kick %.2f air kick %.2f chop %.2f stomp %.2f (else a push x%.2f); stomp knock-out %s; "
              "sounds %d (volume %.2f)",
              g_on.load() ? 1 : 0, fist_mode_name(), g_chop.load() ? 1 : 0, g_r_fist.load(), g_r_chop.load(), g_r_foot.load(), g_home.load() ? 1 : 0,
              g_home_range.load(), g_home_cone.load(), g_lunge.load(), g_pitch_follow.load(), g_pitch_min.load(), g_pitch_max.load(),
              g_needs_grips.load() ? 1 : 0, g_mult[kPunch].load(), g_mult[kKnife].load(), g_mult[kKick].load(), g_mult[kAirKick].load(),
              g_mult[kChop].load(), g_mult[kStomp].load(), g_fling_base.load(), g_lift_at.load(), g_kd_chance[kKick].load(), g_kd_chance[kAirKick].load(),
              g_kd_chance[kChop].load(), g_kd_chance[kStomp].load(), g_push_no_kd.load(), g_stomp_ko_secs.load() < 0.0f ? "for good" : "timed",
              g_sounds.load() ? 1 : 0, g_sound_vol.load());
}

bool enabled() { return g_on.load(std::memory_order_relaxed); }
float multiplier(Kind k) { return k > kNone && k < kKinds ? g_mult[k].load(std::memory_order_relaxed) : 1.0f; }
float damage(Kind k, float gmd) {
    switch (k) {
        case kPunch: return g_dmg_punch.load(std::memory_order_relaxed);
        case kChop: return g_dmg_chop.load(std::memory_order_relaxed);
        case kKick:
        case kAirKick: return g_dmg_kick.load(std::memory_order_relaxed);
        case kStomp:
        case kAirStomp: return g_dmg_stomp.load(std::memory_order_relaxed);
        case kClub: return g_dmg_club.load(std::memory_order_relaxed);
        default: return gmd;
    }
}
bool fists_by_mod() { return g_on.load(std::memory_order_relaxed) && g_fist_mode.load(std::memory_order_relaxed) != 0; }
bool fists_by_game() {
    const int m = g_fist_mode.load(std::memory_order_relaxed);
    return !g_on.load(std::memory_order_relaxed) || m == 0 || m == 2;
}
bool kick_needs_grips() { return !g_on.load(std::memory_order_relaxed) || g_needs_grips.load(std::memory_order_relaxed); }

bool person_ahead(const float look[3], const float from[3], float range, float ahead_cos, float near_m, uint32_t* obj, float* dist, float way[3]) {
    Pub c[kCand];
    copy_pub(c);
    int bi = -1;
    float best = 1e9f;
    for (int i = 0; i < kCand; ++i) {
        if (!c[i].fit || c[i].rag) continue;
        float v[3] = {c[i].root[0] - from[0], 0.0f, c[i].root[2] - from[2]};
        const float d = len3(v);
        if (d > range || !norm_h(v)) continue;
        const float cs = dot3(v, look), w = d * (2.0f - cs);
        if ((cs < ahead_cos && d > near_m) || w >= best) continue;
        best = w, bi = i, *dist = d;
        std::memcpy(way, v, sizeof(v));
    }
    if (bi < 0) return false;
    *obj = c[bi].obj;
    return true;
}
bool person_distance(uint32_t obj, const float from[3], float* dist) {
    Pub c[kCand];
    copy_pub(c);
    for (const Pub& p : c)
        if (p.obj == obj && p.fit) {
            *dist = std::hypot(p.root[0] - from[0], p.root[2] - from[2]);
            return true;
        }
    return false;
}

bool kick_begin(Kind kind, double now) {
    g_active_until.store(now + 2000.0, std::memory_order_relaxed);
    {
        std::lock_guard lk(g_kick_mu);
        g_kick_obj = 0;
        g_kick_kind = kind;
        g_whoosh_done = false;
    }
    if (!g_on.load(std::memory_order_relaxed) || !g_home.load(std::memory_order_relaxed) || (kind != kKick && kind != kAirKick)) return false;
    RdrvrActorState st{};
    if (!api::actor_state(&st) || !st.valid) return false;
    float look[3];
    if (!head_dir(look)) {
        const float h = st.heading_deg * 0.0174532925f;
        look[0] = -std::sin(h), look[1] = 0.0f, look[2] = -std::cos(h);
    }
    if (!norm_h(look)) return false;
    Pub c[kCand];
    copy_pub(c);
    const bool air = kind == kAirKick;
    const float range = air ? g_air_range.load(std::memory_order_relaxed) : g_home_range.load(std::memory_order_relaxed);
    const float cone = air ? 0.5f * g_air_arc.load(std::memory_order_relaxed) : g_home_cone.load(std::memory_order_relaxed);
    int bi = -1;
    float best = 1e9f, bd = 0.0f, bdir[3] = {};
    for (int i = 0; i < kCand; ++i) {
        if (!c[i].fit || c[i].rag) continue;
        float v[3] = {c[i].root[0] - st.pos[0], 0.0f, c[i].root[2] - st.pos[2]};
        const float dist = len3(v), dy = c[i].root[1] - st.pos[1];
        const float d3 = std::sqrt(dist * dist + dy * dy);
        if ((air ? d3 : dist) > range || !norm_h(v)) continue;
        const float ang = std::acos(std::clamp(dot3(v, look), -1.0f, 1.0f)) * 57.2957795f;
        if (ang > cone) continue;
        const float score = air ? d3 : ang / cone + dist / range;
        if (score < best) best = score, bi = i, bd = dist, std::memcpy(bdir, v, sizeof(bdir));
    }
    if (bi < 0) {
        g_home_none.fetch_add(1, std::memory_order_relaxed);
        log::info("[strike] the %s: no one within %.1f m and %.0f deg of the look (tracked: %d fit)", name(kind), range, cone,
                  static_cast<int>(std::count_if(c, c + kCand, [](const Pub& p) { return p.fit; })));
        return false;
    }
    {
        std::lock_guard lk(g_kick_mu);
        g_kick_obj = c[bi].obj;
        std::memcpy(g_kick_tgt, c[bi].root, sizeof(g_kick_tgt));
    }
    g_homed.fetch_add(1, std::memory_order_relaxed);
    const float reach = g_reach.load(std::memory_order_relaxed), lunge = g_lunge.load(std::memory_order_relaxed);
    float gap = bd - reach;
    const float cap = air ? range : lunge;
    gap = gap < 0.0f ? 0.0f : gap > cap ? cap : gap;
    if (gap > 0.02f) {
        const float ms = g_lunge_ms.load(std::memory_order_relaxed);
        if (air) {
            const float sp = std::clamp(gap / 0.24f, 2.0f, 7.0f);
            fps_move::air_push(bdir[0] * sp, bdir[2] * sp, now, std::clamp(1000.0f * gap / sp, 60.0f, 450.0f));
        } else {
            const float sp = gap / (ms / 1000.0f);
            fps_move::dash(bdir[0] * sp, bdir[2] * sp, ms, now);
        }
        g_lunges.fetch_add(1, std::memory_order_relaxed);
    }
    log::info("[strike] the %s homes on object 0x%x: %.2f m away, %.0f deg off the look; lunge %.2f m", name(kind), c[bi].obj, bd,
              std::acos(std::clamp(dot3(bdir, look), -1.0f, 1.0f)) * 57.2957795f, gap > 0.02f ? gap : 0.0f);
    return true;
}

bool kick_aim(const float fw_in[3], const float rt_in[3], float* yaw, float* pitch) {
    *yaw = 0.0f;
    *pitch = 0.0f;
    if (!g_on.load(std::memory_order_relaxed)) return false;
    *pitch = kick_pitch_now();
    float tgt[3];
    RdrvrActorState st{};
    if (target_now(tgt) && api::actor_state(&st) && st.valid) {
        float fw[3] = {fw_in[0], 0.0f, fw_in[2]}, rt[3] = {rt_in[0], 0.0f, rt_in[2]}, v[3] = {tgt[0] - st.pos[0], 0.0f, tgt[2] - st.pos[2]};
        if (norm_h(fw) && norm_h(rt) && norm_h(v)) {
            const float tf = dot3(v, fw), tr = dot3(v, rt);
            const float mx = g_home_max_yaw.load(std::memory_order_relaxed) * 0.0174532925f;
            *yaw = std::clamp(std::atan2(-tr, tf), -mx, mx);
        }
    }
    return *yaw != 0.0f || *pitch != 0.0f;
}

uint64_t kick_hit(Kind kind, const RdrvrActorState& st) {
    const bool stomp = kind == kStomp || kind == kAirStomp;
    float dir[3];
    float tgt[3];
    if (!stomp && target_now(tgt)) {
        dir[0] = tgt[0] - st.pos[0], dir[1] = 0.0f, dir[2] = tgt[2] - st.pos[2];
        if (!norm_h(dir)) dir[0] = 0.0f, dir[2] = -1.0f;
    } else {
        const float h = st.heading_deg * 0.0174532925f;
        dir[0] = -std::sin(h), dir[1] = 0.0f, dir[2] = -std::cos(h);
    }
    float a0 = stomp ? 0.60f : 0.45f, y0 = stomp ? 0.60f : 0.85f, a1 = stomp ? 0.66f : 1.00f, y1 = stomp ? 0.02f : 1.15f;
    if (!stomp) {
        constexpr float kHip = 0.95f;
        const float b = kick_pitch_now(), cb = std::cos(b), sb = std::sin(b);
        auto turn = [&](float& a, float& y) {
            const float ra = a, ry = y - kHip;
            a = ra * cb - ry * sb;
            y = kHip + ra * sb + ry * cb;
        };
        turn(a0, y0);
        turn(a1, y1);
    }
    float p0[3], p1[3], vel[3];
    for (int i = 0; i < 3; ++i) {
        p0[i] = st.pos[i] + dir[i] * a0 + (i == 1 ? y0 : 0.0f);
        p1[i] = st.pos[i] + dir[i] * a1 + (i == 1 ? y1 : 0.0f);
    }
    if (stomp) {
        for (int i = 0; i < 3; ++i) vel[i] = dir[i] * 1.0f + (i == 1 ? -6.0f : 0.0f);
    } else {
        float d[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
        if (!norm3(d)) std::memcpy(d, dir, sizeof(d));
        for (int i = 0; i < 3; ++i) vel[i] = d[i] * 6.0f;
    }
    if (stomp) play(audio::Fx::StompThump, 1.0f, 0.0f);
    float nearest = -1.0f;
    bool direct = false;
    uint64_t id = g_on.load(std::memory_order_relaxed) ? sweep(st, p0, p1, g_r_foot.load(std::memory_order_relaxed), vel, 6.0f, kind, &nearest, &direct) : 0;
    if (direct) return 0;
    if (!id) {
        id = send(st, p0, p1, vel, kind, stomp ? 120 : 150);
        if (id) g_plain.fetch_add(1, std::memory_order_relaxed);
        log::info("[strike] the %s: the %.2f m sphere touched no tracked bone (nearest %.2f m): the plain path sent (request %llu)", name(kind),
                  g_r_foot.load(), nearest, static_cast<unsigned long long>(id));
    }
    return id;
}

void kick_answer(Kind kind, bool landed, uint32_t victim) {
    if (landed) g_landed.fetch_add(1, std::memory_order_relaxed);
    (void)kind;
    (void)victim;
}

void kick_tick(Kind kind, double t_ms) {
    bool due = false;
    {
        std::lock_guard lk(g_kick_mu);
        if (!g_whoosh_done && t_ms >= g_whoosh_ms.load(std::memory_order_relaxed)) {
            g_whoosh_done = true;
            due = true;
        }
    }
    if (due) {
        const bool stomp = kind == kStomp || kind == kAirStomp;
        play(audio::Fx::Whoosh, stomp ? 0.6f : 1.0f, 0.0f);
        spurs::kick(stomp);
    }
}

void kick_end() {
    std::lock_guard lk(g_kick_mu);
    g_kick_obj = 0;
    g_kick_kind = kNone;
}

void hand_frame(int h, int jh, const HandIn& in, double now) {
    if (h < 0 || h > 1) return;
    HandState& hs = g_hand[h];
    if (!in.ok || !g_on.load(std::memory_order_relaxed)) {
        hs.have_prev = false;
        return;
    }
    const int s = hs.kind == kChop ? 1 : 0;
    const float* off = g_center[s][jh ? 1 : 0];
    float c[3];
    if (off[0] != 0.0f || off[1] != 0.0f || off[2] != 0.0f) {
        for (int i = 0; i < 3; ++i) c[i] = in.wrist[i] + in.wrist_rot[i * 3] * off[0] + in.wrist_rot[i * 3 + 1] * off[1] + in.wrist_rot[i * 3 + 2] * off[2];
    } else if (in.tip_ok) {
        for (int i = 0; i < 3; ++i) c[i] = in.wrist[i] + 0.55f * (in.tip[i] - in.wrist[i]);
    } else {
        std::memcpy(c, in.wrist, sizeof(c));
    }
    if (hs.have_prev && now < hs.window_until && !hs.struck) {
        const float dt = static_cast<float>((now - hs.prev_ms) / 1000.0);
        if (dt > 1e-4f && dt < 0.1f) {
            const float vel[3] = {(c[0] - hs.prev[0]) / dt, (c[1] - hs.prev[1]) / dt, (c[2] - hs.prev[2]) / dt};
            RdrvrActorState st{};
            if (api::actor_state(&st) && st.valid && st.actor) {
                const float R = hs.kind == kChop ? g_r_chop.load(std::memory_order_relaxed) : g_r_fist.load(std::memory_order_relaxed);
                const uint64_t id = sweep(st, hs.prev, c, R, vel, 2.0f, hs.kind, nullptr);
                if (id) {
                    hs.struck = true;
                    push_pending(id, hs.kind, h, now);
                }
            }
        }
    }
    std::memcpy(hs.prev, c, sizeof(c));
    hs.prev_ms = now;
    hs.have_prev = true;
}

bool hand_swing(int h, float speed, double now, bool fist_only) {
    if (h < 0 || h > 1 || !fists_by_mod()) return false;
    if (!fist_only && g_fist_mode.load(std::memory_order_relaxed) == 3) {
        RdrvrActorState st{};
        if (!api::actor_state(&st) || !st.valid || !fresh_target_near(st)) {
            g_active_until.store(now + 2000.0, std::memory_order_relaxed);
            log::info("[strike] %s hand swing %.1f m/s: no tracked bones near (auto): the game's punch", h ? "right" : "left", speed);
            return false;
        }
    }
    HandState& hs = g_hand[h];
    const float grip = hands::get(h).grip;
    hs.kind = !fist_only && g_chop.load(std::memory_order_relaxed) && grip < 0.5f ? kChop : kPunch;
    hs.window_until = now + 250.0;
    hs.struck = false;
    g_active_until.store(now + 2000.0, std::memory_order_relaxed);
    g_swings.fetch_add(1, std::memory_order_relaxed);
    log::info("[strike] %s hand swing %.1f m/s: a %s (the %.2f m sphere swept 250 ms)", h ? "right" : "left", speed, name(hs.kind),
              hs.kind == kChop ? g_r_chop.load() : g_r_fist.load());
    return true;
}

float chop_level(int h, double now) {
    if (h < 0 || h > 1) return 0.0f;
    static float level[2] = {0.0f, 0.0f};
    static double last[2] = {0.0, 0.0};
    const bool want = g_on.load(std::memory_order_relaxed) && g_chop.load(std::memory_order_relaxed) && controls::fist_stance();
    const float dt = last[h] > 0.0 ? static_cast<float>(std::clamp((now - last[h]) / 1000.0, 0.0, 0.1)) : 0.0f;
    last[h] = now;
    const float step = dt / 0.08f;
    level[h] = want ? std::min(1.0f, level[h] + step) : std::max(0.0f, level[h] - step);
    return level[h];
}

namespace {
constexpr int kClubBalls = 48;
constexpr float kClubStep = 0.05f;
constexpr float kClubJump = 0.30f;
constexpr double kClubSwingEndMs = 250.0;
struct ClubBall {
    float c[3];
    float r;
};
struct ClubState {
    int weapon = -2;
    int n = 0;
    ClubBall ball[kClubBalls] = {};
    float len = 0.0f;
    bool have_prev = false;
    float prev[kClubBalls][3] = {};
    float prev_root[3] = {};
    double prev_pose_ms = -1.0, prev_ms = 0.0;
    bool armed = false;
    double last_fast = 0.0;
    uint32_t struck[kCand] = {};
    int nstruck = 0;
    float peak = 0.0f;
    int logged = 0;
};
ClubState g_club;

int club_balls(int weapon, ClubBall* out, int cap, float radius, float* len) {
    const char* tok = holster::weapon_token(weapon);
    JohnContact::PrismSet ps{};
    *len = 0.0f;
    if (!tok || !*tok || !JohnGrab::GunPrisms(tok, &ps) || ps.count <= 0) return 0;
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f, zlo = 1e9f, zhi = -1e9f;
    for (int i = 0; i < ps.count; ++i) {
        const JohnContact::Prism& p = ps.prisms[i];
        zlo = std::min(zlo, std::min(p.z0, p.z1));
        zhi = std::max(zhi, std::max(p.z0, p.z1));
        for (int k = 0; k < p.n; ++k) {
            x0 = std::min(x0, p.xy[2 * k]);
            x1 = std::max(x1, p.xy[2 * k]);
            y0 = std::min(y0, p.xy[2 * k + 1]);
            y1 = std::max(y1, p.xy[2 * k + 1]);
        }
    }
    if (!(zhi > zlo) || !(x1 >= x0) || !(y1 >= y0)) return 0;
    *len = zhi - zlo;
    const float r = std::max(radius, 0.5f * std::max(x1 - x0, y1 - y0));
    const int n = std::min(cap, 1 + static_cast<int>(std::ceil((zhi - zlo) / kClubStep - 1e-3f)));
    for (int i = 0; i < n; ++i) {
        ClubBall& b = out[i];
        b.c[0] = 0.5f * (x0 + x1);
        b.c[1] = 0.5f * (y0 + y1);
        b.c[2] = n > 1 ? zlo + (zhi - zlo) * static_cast<float>(i) / static_cast<float>(n - 1) : 0.5f * (zlo + zhi);
        b.r = r;
    }
    return n;
}
}

int club_mode() { return g_club_mode.load(std::memory_order_relaxed); }

void club_frame(const ClubIn& in, double now) {
    ClubState& s = g_club;
    if (!in.ok || g_club_mode.load(std::memory_order_relaxed) == 0 || !g_on.load(std::memory_order_relaxed)) {
        if (s.armed && s.logged < 200) {
            ++s.logged;
            log::info("[strike] Caveman John: the club let go mid-swing (peak %.1f m/s, %d hit)", s.peak, s.nstruck);
        }
        s.have_prev = s.armed = false;
        s.nstruck = 0;
        return;
    }
    g_club_frames.fetch_add(1, std::memory_order_relaxed);
    g_active_until.store(now + 2000.0, std::memory_order_relaxed);
    if (in.weapon != s.weapon) {
        s.weapon = in.weapon;
        s.n = club_balls(in.weapon, s.ball, kClubBalls, g_club_radius.load(std::memory_order_relaxed), &s.len);
        s.have_prev = s.armed = false;
        s.nstruck = 0;
        log::info("[strike] Caveman John: the %s carried as a club: the grab cylinder, %d spheres of %.2f m along its %.2f m (no prisms: no club)",
                  holster::weapon_token(in.weapon), s.n, s.n > 0 ? s.ball[0].r : 0.0f, s.len);
    }
    if (s.n <= 0 || in.pose_ms == s.prev_pose_ms) return;
    const float* M = in.M;
    float w[kClubBalls][3];
    for (int i = 0; i < s.n; ++i)
        for (int k = 0; k < 3; ++k) w[i][k] = M[12 + k] + s.ball[i].c[0] * M[k] + s.ball[i].c[1] * M[4 + k] + s.ball[i].c[2] * M[8 + k];
    if (!s.have_prev && s.logged < 200) {
        float best = 1e9f;
        int bi = -1;
        for (int i = 0; i < s.n; ++i) {
            const float d[3] = {w[i][0] - in.hand[0], w[i][1] - in.hand[1], w[i][2] - in.hand[2]};
            if (len3(d) < best) best = len3(d), bi = i;
        }
        ++s.logged;
        log::info("[strike] Caveman John: the club in the %s hand, its nearest sphere (%d of %d) %.3f m from the hand (a few cm: the frame is "
                  "right; tens of cm: the gun's matrix is not the kit's axes)", in.john ? "right" : "left", bi, s.n, best);
    }
    bool jump = false;
    if (s.have_prev) {
        const float dt = static_cast<float>((in.pose_ms - s.prev_pose_ms) / 1000.0);
        if (!(dt > 1e-4f && dt < 0.1f)) {
            jump = true;
        } else {
            const float rv[3] = {(in.root[0] - s.prev_root[0]) / dt, (in.root[1] - s.prev_root[1]) / dt, (in.root[2] - s.prev_root[2]) / dt};
            float vel[kClubBalls][3], rel_sp[kClubBalls], best = 0.0f;
            int bi = 0;
            for (int i = 0; i < s.n && !jump; ++i) {
                float rel[3];
                for (int k = 0; k < 3; ++k) {
                    vel[i][k] = (w[i][k] - s.prev[i][k]) / dt;
                    rel[k] = vel[i][k] - rv[k];
                }
                rel_sp[i] = len3(rel);
                if (rel_sp[i] * dt > kClubJump) jump = true;
                if (rel_sp[i] > best) best = rel_sp[i], bi = i;
            }
            if (!jump) {
                const bool fast = best > g_club_speed.load(std::memory_order_relaxed);
                if (fast && !s.armed) {
                    s.armed = true;
                    s.nstruck = 0;
                    s.peak = best;
                    g_club_swings.fetch_add(1, std::memory_order_relaxed);
                    play(audio::Fx::Whoosh, 0.8f, 0.0f);
                    if (s.logged < 200) {
                        ++s.logged;
                        log::info("[strike] Caveman John: a club swing, %.1f m/s at sphere %d of %d (ClubSpeed %.1f)", best, bi, s.n, g_club_speed.load());
                    }
                }
                if (fast) s.last_fast = in.pose_ms;
                if (s.armed) {
                    s.peak = std::max(s.peak, best);
                    RdrvrActorState st{};
                    if (s.nstruck < kCand && api::actor_state(&st) && st.valid && st.actor) {
                        for (int i = 0; i < s.n && s.nstruck < kCand; ++i) {
                            float near_m = -1.0f;
                            uint32_t obj = 0;
                            const uint64_t id = sweep(st, s.prev[i], w[i], s.ball[i].r, vel[i], 2.0f, kClub, &near_m, nullptr, s.struck, s.nstruck, &obj);
                            if (!id) continue;
                            s.struck[s.nstruck++] = obj;
                            g_club_hits.fetch_add(1, std::memory_order_relaxed);
                            club_note(obj, rel_sp[i], in.two, now);
                            push_pending(id, kClub, in.john, now);
                            log::info("[strike] Caveman John: the club's sphere %d of %d (r %.2f m, %.2f m from the gun's front) touched object 0x%x at %.1f m/s "
                                      "(%.1f m/s against John's root, %s): a fling of %.1f m asked",
                                      i, s.n, s.ball[i].r, s.ball[i].c[2] - s.ball[0].c[2], obj, len3(vel[i]), rel_sp[i], in.two ? "two hands" : "one hand",
                                      club_fling_dist(rel_sp[i], in.two));
                        }
                    }
                    if (in.pose_ms - s.last_fast > kClubSwingEndMs) {
                        if (s.logged < 200) {
                            ++s.logged;
                            log::info("[strike] Caveman John: the swing over (peak %.1f m/s, %d hit)", s.peak, s.nstruck);
                        }
                        s.armed = false;
                        s.nstruck = 0;
                    }
                }
            }
        }
    }
    if (jump) s.armed = false, s.nstruck = 0;
    std::memcpy(s.prev, w, sizeof(float) * 3 * static_cast<size_t>(s.n));
    std::memcpy(s.prev_root, in.root, sizeof(s.prev_root));
    s.prev_pose_ms = in.pose_ms;
    s.prev_ms = now;
    s.have_prev = true;
}

namespace {
thread_local Kind t_cur = kNone;
thread_local bool t_kd = false, t_kd_rolled = false, t_ko_set = false, t_was_down = false;
thread_local float t_ko_old = 0.0f;
constexpr uintptr_t kKoTime = 0x28, kKoPoints = 0x2c;
constexpr float kKoForGood = 1.0e9f;
bool by_player(uintptr_t ip) {
    uint32_t ah = 0;
    uintptr_t apool = 0, act = 0;
    uint16_t sgen = 0;
    uint8_t f118 = 0;
    if (!rd(ip + 0xd4, &ah) || !ah || ah == 0xffffffffu || !rd(anchors::addr(anchors::Id::ActorPool), &apool) || !apool) return false;
    const uintptr_t slot = apool + static_cast<uintptr_t>(ah & 0xffff) * 0x10;
    return rd(slot + 8, &sgen) && sgen == static_cast<uint16_t>(ah >> 16) && rd(slot, &act) && act && rd(act + 0x118, &f118) && (f118 & 3) == 3;
}
Kind classify(uintptr_t ip) {
    if (t_cur != kNone) return t_cur;
    int32_t kind = -1, wpn = 0;
    if (!rd(ip, &kind) || kind != 0x24 || !rd(ip + 0xc4, &wpn)) return kNone;
    if (wpn == kKnifeW) return kKnife;
    if (wpn < 0) return kPunch;
    return kNone;
}
}

void set_current(Kind k) { t_cur = k; }

bool grab_knock_down(uint32_t actor_h, uint32_t attacker, const float at[3]) {
    if (!g_on.load(std::memory_order_relaxed) || !actor_h || !attacker || !at || !std::isfinite(at[0]) || !std::isfinite(at[1]) || !std::isfinite(at[2]))
        return false;
    RdrvrMeleeHit h{};
    h.victim = actor_h;
    h.attacker = attacker;
    for (int j = 0; j < 3; ++j) h.pos[j] = at[j];
    h.dir[0] = 0.0f, h.dir[1] = -1.0f, h.dir[2] = 0.0f;
    h.speed = 3.0f;
    h.weapon = code_of(kGrab);
    std::snprintf(h.bone, sizeof(h.bone), "%s", "spine03");
    queue_direct(h);
    g_direct.fetch_add(1, std::memory_order_relaxed);
    return true;
}

void on_actor_hit(uintptr_t victim, uint8_t* info, bool after) {
    if (!g_on.load(std::memory_order_relaxed) || !info || !victim) return;
    const uintptr_t ip = reinterpret_cast<uintptr_t>(info);
    if (!by_player(ip)) return;
    const Kind k = classify(ip);
    if (k == kNone) {
        int32_t kind = -1, wpn = 0;
        if (!after && rd(ip, &kind) && kind == 0x24 && rd(ip + 0xc4, &wpn)) {
            g_unclassed.fetch_add(1, std::memory_order_relaxed);
            log::limited("strike.unclassed", 20, "[strike] a melee hit by John not classed (weapon %d): no knockback", wpn);
        }
        return;
    }
    const float m = multiplier(k);
    const bool stomp = k == kStomp || k == kAirStomp;
    uintptr_t H = 0;
    const bool have_h = rd(victim + 0x60, &H) && H;
    const int cf = k == kClub ? g_club_fling.load(std::memory_order_relaxed) : 0;
    const bool fling = cf == 1;
    const bool rope = cf == 2;
    if (!after && fling) {
        t_kd_rolled = t_kd = t_ko_set = false;
        uint32_t flags = 0;
        float dmg = 0.0f, ko = 0.0f;
        if (rd(ip + 0xc8, &flags) && (flags & 2) && rd(ip + 0xcc, &dmg) && have_h && rd(H + kKoPoints, &ko) && std::isfinite(ko) && std::isfinite(dmg) &&
            ko > 1.0f && dmg > ko - 1.0f && wr<float>(ip + 0xcc, ko - 1.0f))
            log::info("[strike] the club's hit held under a knock-out: damage %.1f -> %.1f (knock-out points %.1f): the flight first", dmg, ko - 1.0f, ko);
        return;
    }
    if (!after) {
        const float chance = g_kd_chance[k].load(std::memory_order_relaxed);
        t_kd_rolled = chance > 0.0f;
        t_kd = chance > 0.0f && (chance >= 1.0f || roll01() < chance);
        t_ko_set = false;
        uint32_t flags = 0;
        float dmg = 0.0f, ko = 0.0f;
        if (t_kd && rd(ip + 0xc8, &flags) && (flags & 2) && rd(ip + 0xcc, &dmg) && have_h && rd(H + kKoPoints, &ko) && std::isfinite(ko) &&
            std::isfinite(dmg)) {
            if (dmg < ko + 1.0f && wr<float>(ip + 0xcc, ko + 1.0f)) {
                g_knockdowns.fetch_add(1, std::memory_order_relaxed);
                log::info("[strike] the %s (x%.1f, knock-down chance %.0f%%) knocks down: damage %.1f -> %.1f (knock-out points %.1f)",
                          t_landing ? "club fling's landing" : name(k), m, 100.0f * chance, dmg, ko + 1.0f, ko);
            }
            t_was_down = t_direct_hit || ko <= 0.0f;
            const int fg = g_forgood_mode.load(std::memory_order_relaxed);
            const float secs = g_stomp_ko_secs.load(std::memory_order_relaxed);
            if (stomp && (fg == 2 || (fg == 1 && t_was_down)) && rd(H + kKoTime, &t_ko_old) && std::isfinite(t_ko_old) &&
                wr<float>(H + kKoTime, secs < 0.0f ? kKoForGood : std::max(secs, 0.01f)))
                t_ko_set = true;
        } else if (t_kd_rolled && !t_kd) {
            g_kd_missed.fetch_add(1, std::memory_order_relaxed);
            log::info("[strike] the %s (knock-down chance %.0f%%): no knock-down this time, a little push", name(k), 100.0f * chance);
        }
        return;
    }
    g_hits_by[k].fetch_add(1, std::memory_order_relaxed);
    if (t_ko_set) {
        t_ko_set = false;
        float ko = 1.0f, now_t = 0.0f;
        if (have_h && rd(H + kKoPoints, &ko) && ko <= 0.0f) {
            g_perm_ko.fetch_add(1, std::memory_order_relaxed);
            rd(H + kKoTime, &now_t);
            log::info("[strike] the %s knocked actor %p out %s (knock-out time %.1f -> %.0f s)%s", name(k), reinterpret_cast<void*>(victim),
                      g_stomp_ko_secs.load() < 0.0f ? "for good" : "for StompKnockOutSecs", t_ko_old, now_t, t_was_down ? ", on the ground: the terror" : "");
            if (t_was_down) queue_terror(victim);
        } else if (have_h) {
            wr<float>(H + kKoTime, t_ko_old);
            g_perm_undone.fetch_add(1, std::memory_order_relaxed);
            log::info("[strike] the %s did not knock out (knock-out points %.1f left): the knock-out time put back to %.1f", name(k), ko, t_ko_old);
        }
    }
    if (k == kPunch && t_cur == kPunch) play(audio::Fx::PunchThump, 1.0f, 0.0f);
    if (k == kChop) play(audio::Fx::ChopSmack, 1.0f, 0.0f);
    if (k == kKick || k == kAirKick) play(audio::Fx::KickThump, k == kAirKick ? 1.0f : 0.9f, 0.0f);
    if (k == kClub) play(audio::Fx::KickThump, 1.0f, 0.0f);
    if (!fling && !rope && !(m > 1.0f)) return;
    float dir[3] = {};
    bool ok = raw(ip + 0xa0, dir, 12) && std::isfinite(dir[0]) && std::isfinite(dir[2]) && norm_h(dir);
    if (!ok) {
        uintptr_t ap = 0, vphys = 0, vm = 0;
        float apos[3] = {}, vpos[3] = {};
        if (rd(ip + 0xb0, &ap) && ap && raw(ap, apos, 12) && rd(victim + 0xb0, &vphys) && vphys && rd(vphys + 0x18, &vm) && vm && raw(vm + 0x30, vpos, 12)) {
            for (int i = 0; i < 3; ++i) dir[i] = vpos[i] - apos[i];
            ok = norm_h(dir);
        }
    }
    if (!ok) return;
    if (fling) {
        club_launch(victim, dir);
        return;
    }
    if (rope) {
        float ko = 1.0f;
        if (have_h && rd(H + kKoPoints, &ko) && std::isfinite(ko) && ko <= 0.0f) {
            club_rope(victim, dir);
            return;
        }
        log::info("[strike] the club's hit did not knock down (knock-out points %.1f left): no rope throw, %s", ko,
                  t_kd_rolled && !t_kd ? "the little push" : "the club's shove");
    }
    const bool little = t_kd_rolled && !t_kd;
    float speed = std::min((m - 1.0f) * g_fling_base.load(std::memory_order_relaxed), g_fling_max.load(std::memory_order_relaxed));
    if (little) speed *= g_push_no_kd.load(std::memory_order_relaxed);
    const float lift_at = g_lift_at.load(std::memory_order_relaxed);
    const float vy = !little && m >= lift_at ? g_lift.load(std::memory_order_relaxed) * std::sqrt(m - lift_at + 1.0f) : 0.0f;
    const float ms = g_fling_ms.load(std::memory_order_relaxed);
    if (fps_move::shove(victim, dir[0] * speed, dir[2] * speed, vy, ms)) {
        g_shoves.fetch_add(1, std::memory_order_relaxed);
        log::info("[strike] the %s's knockback x%.1f: actor %p shoved %.1f m/s along (%.2f %.2f), lift %.1f m/s, %.0f ms", name(k), m,
                  reinterpret_cast<void*>(victim), speed, dir[0], dir[2], vy, ms);
    } else {
        g_shove_refused.fetch_add(1, std::memory_order_relaxed);
        log::limited("strike.shove", 10, "[strike] the %s's knockback x%.1f: the shove refused (no mover hook, or four shoves running)", name(k), m);
    }
}

std::string status() {
    Pub c[kCand];
    copy_pub(c);
    int fit = 0, tracked = 0, down = 0;
    for (const Pub& p : c) tracked += p.obj ? 1 : 0, fit += p.fit ? 1 : 0, down += p.fit && p.rag ? 1 : 0;
    auto u = [](const std::atomic<uint64_t>& a) { return static_cast<unsigned long long>(a.load()); };
    char b[1100];
    std::snprintf(b, sizeof(b),
                  "strike: on %d, fists by %s, chop %d | tracker: ticks %llu, refreshes %llu, bone reads %llu, tracked %d (fit %d, ragdolled %d) | sweeps %llu, "
                  "touches %llu, crafted %llu, plain %llu, direct %llu (made %llu), landed %llu | kicks homed %llu, none %llu, lunges %llu | hand swings %llu | "
                  "hits: punch %llu chop %llu kick %llu air kick %llu stomp %llu knife %llu, not classed %llu | knock-downs %llu, rolls missed %llu, stomp "
                  "knock-outs kept %llu (put back %llu), terrors %llu (fled %llu), shoves %llu (refused %llu) | %s",
                  g_on.load() ? 1 : 0, fist_mode_name(), g_chop.load() ? 1 : 0, u(g_ticks), u(g_refreshes), u(g_bone_reads), tracked, fit, down, u(g_sweeps),
                  u(g_touches), u(g_crafted), u(g_plain), u(g_direct), u(g_direct_ok), u(g_landed), u(g_homed), u(g_home_none), u(g_lunges), u(g_swings),
                  u(g_hits_by[kPunch]), u(g_hits_by[kChop]), u(g_hits_by[kKick]), u(g_hits_by[kAirKick]), u(g_hits_by[kStomp]), u(g_hits_by[kKnife]),
                  u(g_unclassed), u(g_knockdowns), u(g_kd_missed), u(g_perm_ko), u(g_perm_undone), u(g_terrors), u(g_terror_fled), u(g_shoves), u(g_shove_refused),
                  fps_move::shove_status().c_str());
    char cb[420];
    std::snprintf(cb, sizeof(cb), " | club (%s): frames held %llu, swings %llu, touches %llu, hits %llu | ClubFling %d: launched %llu (no touch noted %llu), "
                  "knocked down where they landed %llu; rope throws %llu (failed %llu, four already on %llu)",
                  g_club_mode.load() == 0 ? "off" : g_club_mode.load() == 2 ? "any" : "top", u(g_club_frames), u(g_club_swings), u(g_club_hits),
                  u(g_hits_by[kClub]), g_club_fling.load(), u(g_cf_launched), u(g_cf_no_note), u(g_cf_landed_kd), u(g_cf_roped), u(g_cf_rope_fail),
                  u(g_cf_rope_busy));
    return std::string(b) + cb;
}

}
