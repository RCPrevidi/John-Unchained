#include "core/reins.h"

#include <windows.h>
#include <Xinput.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#include "common/rdrvr_api.h"
#include "core/anchors.h"
#include "core/api.h"
#include "core/body.h"
#include "core/camera_lever.h"
#include "core/config.h"
#include "core/controllers.h"
#include "core/controls.h"
#include "core/dual.h"
#include "core/fps_move.h"
#include "core/hands.h"
#include "core/holster.h"
#include "core/log.h"
#include "core/menu.h"
#include "core/offhand.h"
#include "core/physics.h"
#include "core/pose.h"
#include "core/road.h"
#include "core/spurs.h"
#include "core/xr.h"

namespace rdrvr::reins {
namespace {

std::atomic<bool> g_on{true}, g_bend{true}, g_flick_on{true};
std::atomic<float> g_full{0.30f}, g_brake{0.30f}, g_hard{0.10f};
float g_sphere_drop = 0.15f;
bool g_spheres_need_trig = true;
float g_dead = 0.015f;
float g_reach = 0.25f;
float g_road_override = 0.5f;
std::atomic<bool> g_stick_add{true};
float g_stick_dead = 0.15f;
std::atomic<uint64_t> g_stick_adds{0};
std::atomic<bool> g_reins_road{true};
std::atomic<bool> g_neck_on{true};
float g_neck_r = 0.22f;
float g_neck_ahead = 0.80f;
float g_flick_drop = 0.15f;
float g_flick_speed = 2.0f;

constexpr float kGripOn = 0.6f, kGripOff = 0.35f;
constexpr double kPtFreshMs = 250.0;
constexpr double kFlickWindowMs = 200.0, kFlickCooldownMs = 350.0, kSpurTapMs = 90.0;
constexpr double kBlendInMs = 120.0, kBlendOutMs = 200.0;
constexpr float kFallback[3] = {0.0f, -0.55f, -0.40f};
constexpr float kFallbackReach = 0.30f;
constexpr int kPubPts = 9;
constexpr float kPlayerRopeM = 1.3f;
constexpr int kHist = 24;

float dist3(const float a[3], const float b[3]) {
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return std::sqrt(x * x + y * y + z * z);
}
int16_t to16(float v) {
    v = std::fmax(-1.0f, std::fmin(1.0f, v));
    return static_cast<int16_t>(std::lround(v * 32767.0f));
}
bool safe_copy(void* dst, uintptr_t src, size_t n) {
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(src), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void horse_to_rel(const float h[3], float out[3]) {
    const float ro = pose::ride_turn_deg() * 0.0174532925f;
    const float c = std::cos(ro), s = std::sin(ro);
    out[0] = h[0] * c - h[2] * s;
    out[1] = h[1];
    out[2] = h[0] * s + h[2] * c;
}

struct ReinPt {
    uintptr_t id = 0;
    float rel[kPubPts][3] = {};
    int n = 0;
    double ms = 0;
};
std::mutex g_pt_mutex;
ReinPt g_pts[4];
void publish(uintptr_t id, const float rel[][3], int n, double now) {
    std::lock_guard lock(g_pt_mutex);
    int slot = 0;
    for (int i = 0; i < 4; ++i) {
        if (g_pts[i].id == id) {
            slot = i;
            break;
        }
        if (g_pts[i].ms < g_pts[slot].ms) slot = i;
    }
    g_pts[slot].id = id;
    g_pts[slot].n = std::min(n, kPubPts);
    std::memcpy(g_pts[slot].rel, rel, sizeof(float) * 3 * g_pts[slot].n);
    g_pts[slot].ms = now;
}

struct HandHold {
    bool grip = false;
    bool held = false;
    double t0 = 0;
    float s0 = 0, d0 = 0;
    float p[3] = {};
    bool p_ok = false;
    float hy[kHist] = {};
    double ht[kHist] = {};
    int hn = 0, hi = 0;
    double last_flick = -1e9;
    bool stroke = false, s_fired = false;
    float s_drop = 0.0f, s_peak = 0.0f;
    double s_t0 = 0.0;
    bool trig = false;
};
HandHold g_h[2];
bool g_trig = false, g_aimed = false;
int g_zone = 0;
float g_ramp_d0 = 0.5f;
float g_aim_min = -35.0f, g_aim_max = 60.0f;
float g_down_slow = 1400.0f, g_down_fast = 350.0f;
float g_walk_stick = 0.40f;
float g_trot_v = 4.5f;
constexpr int kMaxGallops = 6;
float g_gallop_v[kMaxGallops] = {9.0f, 14.0f, 19.0f};
int g_ngallop = 3;
constexpr float kEaseOver = 2.0f;
int g_blevel = -1;
double g_down_ms = 0.0;
bool g_trig_was = false;
std::atomic<uint64_t> g_trig_brakes{0}, g_step_downs{0};
int max_step() { return 2 + g_ngallop; }
float step_speed(int k) { return k <= 0 ? 0.0f : k == 1 ? 0.8f : k == 2 ? g_trot_v : g_gallop_v[std::min(k, max_step()) - 3]; }
const char* step_name(int k) { return k <= 0 ? "standing" : k == 1 ? "the slowest walk" : k == 2 ? "the trot" : "a gallop"; }
int step_of_speed(float v) {
    if (v < 0.8f) return 0;
    int k = 1;
    for (int i = 2; i <= max_step(); ++i)
        if (step_speed(i) <= v + 1.0f) k = i;
    return k;
}
std::atomic<bool> g_pace_cfg{true};
bool g_going = false;
double g_still_ms = -1.0;
bool g_whip_up = false;
std::atomic<uint64_t> g_whips{0}, g_strokes_under{0}, g_goes{0};
std::atomic<bool> g_road_speed_cfg{true};
float g_jump_both = 1.0f;
constexpr int kGaits = 32;
float g_gait_v[kGaits] = {};
bool g_gait_road[kGaits] = {};
int g_gait_was = -2;
double g_gait_ms = 0.0, g_learn_ms = 0.0;
float g_lift_to = 0.0f;
bool g_on_road = false;
void stick_of(float steer, float pace, float thumb_y, float* ox, float* oy) {
    steer = std::fmin(1.0f, std::fmax(-1.0f, steer));
    if (pace > 0.0f) {
        const float t = steer * 1.5707963f;
        *ox = std::sin(t) * pace;
        *oy = std::cos(t) * pace;
    } else {
        *ox = steer;
        *oy = thumb_y;
    }
}
bool g_line = false;
float g_H[3] = {}, g_f[3] = {0, 0, -1}, g_r[3] = {1, 0, 0};
float g_line_ro = 0.0f;
float g_steer = 0.0f;
float g_head_d = 9.0f;
int g_nheld = 0;
double g_brake_t0 = -1.0, g_a_until = 0.0, g_log_ms = 0.0, g_ride_t0 = -1.0;
uint64_t g_seen_at_ride = 0;
bool g_none_logged = false, g_hard_was = false;
std::atomic<bool> g_want[2] = {false, false}, g_held_pub[2] = {false, false};
std::atomic<bool> g_blend_on[2] = {false, false};
std::atomic<double> g_blend_t[2] = {0.0, 0.0};
std::atomic<uint64_t> g_rope_seen{0}, g_rope_far{0}, g_rope_bent{0}, g_grabs{0}, g_flicks{0}, g_hards{0}, g_fallback_grabs{0};

std::atomic<bool> g_road_cfg{true}, g_wagon_cfg{true}, g_hold_gait{true};
int g_wagon_taps = 3;
int g_seat = 0;
std::atomic<int> g_seat_pub{0};
RdrvrActorState g_st{};
bool g_road_cand = false;
bool g_road_on = false;
double g_road_slow_ms = -1.0;
float g_road_target = 0.0f;
double g_hold_tap_ms = -1e9;
float g_fresh_max = 0.0f;
bool g_wagon_road = false;
bool g_player_a_was = false;
int g_spur_left = 0;
double g_spur_next = 0.0;
std::atomic<uint64_t> g_road_starts{0}, g_hold_taps{0}, g_wagon_flicks{0}, g_neck_pushes{0};

bool road_weapon(const RdrvrActorState& st) {
    if (dual::state().on) return true;
    const int w = st.weapon;
    return w >= 0 && w != 21 && w != 22 && !(w >= 26 && w <= 28);
}

bool hand_empty(int c, const RdrvrActorState& st) {
    if (c == controls::gun_hand() && st.weapon >= 0) return false;
    const dual::State ds = dual::state();
    if (ds.on && ds.ctrl == c) return false;
    return !holster::grip_wanted(c) && !holster::grip_consumed(c) && !physics::holding(c) && !offhand::held(c);
}
float side_of(const float p[3]) { return (p[0] - g_H[0]) * g_r[0] + (p[2] - g_H[2]) * g_r[2]; }
void set_axes() {
    const float ahead[3] = {0.0f, 0.0f, -g_neck_ahead};
    float N[3];
    horse_to_rel(ahead, N);
    float fx = N[0] - g_H[0], fz = N[2] - g_H[2];
    const float l = std::sqrt(fx * fx + fz * fz);
    if (l < 0.05f) {
        const float fwd[3] = {0, 0, -1};
        horse_to_rel(fwd, N);
        fx = N[0];
        fz = N[2];
    } else {
        fx /= l;
        fz /= l;
    }
    g_f[0] = fx;
    g_f[1] = 0;
    g_f[2] = fz;
    g_r[0] = -fz;
    g_r[1] = 0;
    g_r[2] = fx;
    g_line_ro = pose::ride_turn_deg();
}

void start(int c, double now, const float head[3], float d, bool from_rope) {
    HandHold& h = g_h[c];
    if (!g_line) {
        std::memcpy(g_H, head, sizeof(g_H));
        set_axes();
        g_line = true;
    }
    h.held = true;
    h.t0 = now;
    h.s0 = side_of(h.p);
    h.d0 = dist3(h.p, g_H);
    h.hn = h.hi = 0;
    g_blend_t[c].store(now, std::memory_order_relaxed);
    g_blend_on[c].store(true, std::memory_order_relaxed);
    controllers::pulse(c, 0.35f, 40);
    const uint64_t n = g_grabs.fetch_add(1, std::memory_order_relaxed) + 1;
    if (!from_rope) g_fallback_grabs.fetch_add(1, std::memory_order_relaxed);
    if (n <= 200 || n % 100 == 0)
        log::info("[reins] the %s hand takes the reins %.2f m from %s | the line from the head (%.2f %.2f %.2f) along (%.2f %.2f), the "
                  "hand %.2f m to its side and %.2f m from the head (the %llu. grab)",
                  c ? "right" : "left", d, from_rope ? "the rein's held point" : "the fallback point (no rein rope seen)", g_H[0], g_H[1],
                  g_H[2], g_f[0], g_f[2], h.s0, h.d0, static_cast<unsigned long long>(n));
}
void stop(int c, double now, const char* why) {
    HandHold& h = g_h[c];
    if (!h.held) return;
    h.held = false;
    g_blend_t[c].store(now, std::memory_order_relaxed);
    g_blend_on[c].store(false, std::memory_order_relaxed);
    log::info("[reins] the %s hand lets the reins go (%s, held %.1f s)", c ? "right" : "left", why, (now - h.t0) / 1000.0);
    if (!g_h[0].held && !g_h[1].held) g_line = false;
}

void stroke_of(const HandHold& h, double now, float* drop, float* peak, float* v_now) {
    *drop = *peak = *v_now = 0.0f;
    if (h.hn < 3) return;
    const int last = (h.hi + kHist - 1) % kHist, prev = (h.hi + kHist - 2) % kHist;
    float ymax = -1e9f;
    for (int i = 0; i < h.hn; ++i) {
        if (now - h.ht[i] > kFlickWindowMs) continue;
        ymax = std::fmax(ymax, h.hy[i]);
        for (int j = 0; j < h.hn; ++j) {
            const double span = h.ht[i] - h.ht[j];
            if (span < 15.0 || span > 60.0 || now - h.ht[j] > kFlickWindowMs) continue;
            *peak = std::fmax(*peak, static_cast<float>((h.hy[j] - h.hy[i]) / (span / 1000.0)));
        }
    }
    *drop = std::fmax(0.0f, ymax - h.hy[last]);
    const double dt = (h.ht[last] - h.ht[prev]) / 1000.0;
    if (dt > 0.0) *v_now = static_cast<float>((h.hy[prev] - h.hy[last]) / dt);
}
double g_last_whip = -1e9;
bool flick(HandHold& h, int c, double now) {
    float drop = 0.0f, peak = 0.0f, vn = 0.0f;
    stroke_of(h, now, &drop, &peak, &vn);
    if (!h.stroke) {
        if (drop < 0.04f || peak < 0.6f) return false;
        h.stroke = true;
        h.s_fired = false;
        h.s_drop = h.s_peak = 0.0f;
        h.s_t0 = now;
    }
    h.s_drop = std::fmax(h.s_drop, drop);
    h.s_peak = std::fmax(h.s_peak, peak);
    bool fire = false;
    if (!h.s_fired && h.s_drop >= g_flick_drop && h.s_peak >= g_flick_speed && now - g_last_whip >= kFlickCooldownMs) {
        h.s_fired = fire = true;
        g_last_whip = now;
    }
    if (now - h.s_t0 > 300.0 || (vn < 0.2f && now - h.s_t0 > 40.0)) {
        h.stroke = false;
        if (!h.s_fired) g_strokes_under.fetch_add(1, std::memory_order_relaxed);
        log::limited("reins.stroke", 1500, "[reins] a stroke of the %s hand: %.3f m down, %.2f m/s at its fastest: %s (the gate %.2f m, %.2f m/s)",
                     c ? "right" : "left", h.s_drop, h.s_peak, h.s_fired ? "a whip" : "under the whip's gate", g_flick_drop, g_flick_speed);
    }
    return fire;
}

bool palm_of(const body::BodyPoints& bp, int c, float out[3]) {
    for (int j = 0; j < 2; ++j) {
        if (bp.ctrl[j] != c || !bp.hand_ok[j]) continue;
        for (int k = 0; k < 3; ++k) out[k] = bp.hand[j][k] - bp.target_rot[j][k * 3 + 2] * 0.08f;
        return true;
    }
    return false;
}
float blend(int c, double now) {
    const bool on = g_blend_on[c].load(std::memory_order_relaxed);
    const double t = g_blend_t[c].load(std::memory_order_relaxed);
    if (on) return static_cast<float>(std::fmin(1.0, (now - t) / kBlendInMs));
    return static_cast<float>(std::fmax(0.0, 1.0 - (now - t) / kBlendOutMs));
}

}

void init() {
    g_on = config::get_bool("Horse", "Reins", true);
    g_bend = config::get_bool("Horse", "ReinsBend", true);
    g_flick_on = config::get_bool("Horse", "ReinsFlick", true);
    g_full = std::fmin(0.80f, std::fmax(0.05f, config::get_float("Horse", "ReinsFullTurn", 0.30f)));
    g_hard = std::fmin(0.50f, std::fmax(0.05f, config::get_float("Horse", "ReinsHardSphere", 0.10f)));
    g_brake = std::fmin(0.80f, std::fmax(g_hard.load() + 0.02f, config::get_float("Horse", "ReinsRBSphere", 0.30f)));
    g_sphere_drop = std::fmin(0.40f, std::fmax(0.0f, config::get_float("Horse", "ReinsSphereDrop", 0.15f)));
    g_spheres_need_trig = config::get_bool("Horse", "ReinsSpheresNeedTrigger", true);
    g_road_speed_cfg = config::get_bool("Horse", "ReinsRoadSpeed", true);
    g_jump_both = std::fmin(4.0f, std::fmax(1.0f, config::get_float("Horse", "ReinsJumpBoth", 1.0f)));
    g_down_slow = std::fmin(5000.0f, std::fmax(100.0f, config::get_float("Horse", "ReinsStepDownSlowMs", 1400.0f)));
    g_down_fast = std::fmin(g_down_slow, std::fmax(100.0f, config::get_float("Horse", "ReinsStepDownFastMs", 350.0f)));
    g_walk_stick = std::fmin(1.0f, std::fmax(0.15f, config::get_float("Horse", "ReinsWalkStick", 0.40f)));
    g_trot_v = std::fmin(10.0f, std::fmax(1.5f, config::get_float("Horse", "ReinsTrotSpeed", 4.5f)));
    {
        const std::string gs = config::get_string("Horse", "ReinsGallopSpeeds", "9 14 19");
        float tmp[kMaxGallops] = {};
        int k = 0;
        const char* s = gs.c_str();
        char* end = nullptr;
        while (k < kMaxGallops) {
            const float x = std::strtof(s, &end);
            if (end == s) break;
            s = end;
            if (x > (k ? tmp[k - 1] : g_trot_v) && x <= 40.0f) tmp[k++] = x;
        }
        if (k > 0) {
            std::memcpy(g_gallop_v, tmp, sizeof(tmp));
            g_ngallop = k;
        }
    }
    g_road_override = std::fmin(1.0f, std::fmax(0.05f, config::get_float("Horse", "ReinsRoadOverride", 0.5f)));
    g_stick_add = config::get_bool("Horse", "ReinsStick", true);
    g_stick_dead = std::fmin(0.5f, std::fmax(0.0f, config::get_float("Horse", "ReinsStickDead", 0.15f)));
    g_reins_road = config::get_bool("Horse", "ReinsRoad", true);
    g_neck_on = config::get_bool("Horse", "ReinsNeckCollision", true);
    g_neck_r = std::fmin(0.5f, std::fmax(0.05f, config::get_float("Horse", "ReinsNeckRadius", 0.22f)));
    g_dead = std::fmin(0.10f, std::fmax(0.0f, config::get_float("Horse", "ReinsDeadZone", 0.015f)));
    g_reach = std::fmin(0.60f, std::fmax(0.05f, config::get_float("Horse", "ReinsReach", 0.25f)));
    g_neck_ahead = std::fmin(2.0f, std::fmax(0.3f, config::get_float("Horse", "ReinsNeckAhead", 0.80f)));
    g_flick_drop = std::fmin(0.50f, std::fmax(0.02f, config::get_float("Horse", "ReinsFlickDrop", 0.15f)));
    g_flick_speed = std::fmin(8.0f, std::fmax(0.2f, config::get_float("Horse", "ReinsFlickSpeed", 2.0f)));
    g_pace_cfg = config::get_bool("Horse", "ReinsPace", true);
    g_aim_min = std::fmin(0.0f, std::fmax(-90.0f, config::get_float("Horse", "ReinsAimPitchMin", -35.0f)));
    g_aim_max = std::fmin(90.0f, std::fmax(0.0f, config::get_float("Horse", "ReinsAimPitchMax", 60.0f)));
    log::info("[reins] [Horse] Reins %d: riding, an empty hand gripping the reins (%.2f m) steers (full turn %.2f m sideways, dead "
              "zone %.3f); a holding hand's trigger lets the forward stick go (the game slows the horse); spheres %.2f m under the "
              "headset%s: within %.2f m RB held, within %.2f m the hard stop (RB + the stick back); a gun aimed %.0f..%.0f deg: the "
              "trigger does not brake, the hard sphere holds RB; a whip (a stroke down of %.2f m reaching %.2f m/s) = an A tap (%d); "
              "the rope drawn to the hand %d; the line to %.2f m ahead",
              g_on.load() ? 1 : 0, g_reach, g_full.load(), g_dead, g_sphere_drop, g_spheres_need_trig ? " (with the trigger)" : " (no trigger needed)",
              g_brake.load(), g_hard.load(), g_aim_min, g_aim_max, g_flick_drop, g_flick_speed, g_flick_on.load() ? 1 : 0, g_bend.load() ? 1 : 0,
              g_neck_ahead);
    log::info("[reins] ReinsPace %d: the game's own pace (his A untouched, a whip = an A tap; the stick held forward from his first A or "
              "whip until the horse stands after a brake); the trigger steps down (as 12-07: every %.0f ms at the press's place to %.0f ms "
              "at the RB sphere; steps 0.8, %.1f, then %d gallop(s) %.1f %.1f %.1f m/s; the stick eased to %.2f over a step); "
              "ReinsRoadSpeed %d (held reins: the ground speed lifted to the gait's road speed); ReinsJumpBoth %.2f (both hands: the jump's height x)",
              g_pace_cfg.load() ? 1 : 0, g_down_slow, g_down_fast, g_trot_v, g_ngallop, g_gallop_v[0], g_gallop_v[1], g_gallop_v[2],
              g_walk_stick, g_road_speed_cfg.load() ? 1 : 0, g_jump_both);
    g_road_cfg = config::get_bool("Horse", "RoadFollow", true);
    g_hold_gait = config::get_bool("Horse", "RoadHoldGait", false);
    g_wagon_cfg = config::get_bool("Horse", "ReinsWagon", true);
    g_wagon_taps = std::min(8, std::max(1, config::get_int("Horse", "ReinsWagonSpurTaps", 3)));
    log::info("[reins] [Horse] RoadFollow %d (a horse, the reins free, a gun or a throwable in hand, the stick centred: the road "
              "followed, the gait held %d); ReinsWagon %d (both hands: a flick = %d spur taps and the road followed until A or a hard "
              "stick push; RB held within the brake sphere, the hard brake within the hard one)",
              g_road_cfg.load() ? 1 : 0, g_hold_gait.load() ? 1 : 0, g_wagon_cfg.load() ? 1 : 0, g_wagon_taps);
    road::init();
}

void frame(double now) {
    RdrvrActorState st{};
    const bool have = api::actor_state(&st) && st.actor;
    const bool horse = have && st.mount != 0 && (st.flags & RDRVR_ACTOR_MOUNTED) && !(st.flags & RDRVR_ACTOR_VEHICLE);
    const bool wagon = have && st.mount != 0 && (st.flags & RDRVR_ACTOR_VEHICLE) && !(st.flags & RDRVR_ACTOR_PASSENGER);
    const bool able = g_on.load(std::memory_order_relaxed) && (horse || (wagon && g_wagon_cfg.load(std::memory_order_relaxed))) &&
                      pose::anchor_active() && !menu::visible();
    const int seat = horse ? 1 : wagon ? 2 : 0;
    if (seat != g_seat) {
        if (g_road_on) log::info("[reins] the road following ends (off the horse)");
        if (g_wagon_road) log::info("[reins] the wagon's road following ends (off the bench)");
        g_road_on = g_wagon_road = false;
        g_fresh_max = 0.0f;
        g_spur_left = 0;
    }
    g_seat = seat;
    g_seat_pub.store(able ? seat : 0, std::memory_order_relaxed);
    g_st = st;
    if (horse) {
        if (g_ride_t0 < 0) {
            g_ride_t0 = now;
            for (int i = 0; i < kGaits; ++i) {
                g_gait_v[i] = 0.0f;
                g_gait_road[i] = false;
            }
            g_gait_was = -2;
            g_seen_at_ride = g_rope_seen.load(std::memory_order_relaxed);
            g_none_logged = false;
        } else if (!g_none_logged && now - g_ride_t0 > 5000.0 && g_rope_seen.load(std::memory_order_relaxed) == g_seen_at_ride) {
            g_none_logged = true;
            log::info("[reins] riding 5 s and no rein rope drawn (rope flag +0x8d2): the grab uses the fallback point; far ropes %llu",
                      static_cast<unsigned long long>(g_rope_far.load()));
        }
    } else {
        g_ride_t0 = -1.0;
    }
    float head[3] = {};
    bool head_ok = false;
    {
        xr::EyeView v[2];
        if (able && xr::eye_views_peek(v)) {
            float c[3];
            for (int k = 0; k < 3; ++k) c[k] = (v[0].position[k] + v[1].position[k]) * 0.5f;
            head_ok = camera_lever::local_rel(c, head);
        }
    }
    ReinPt pts[4];
    {
        std::lock_guard lock(g_pt_mutex);
        std::memcpy(pts, g_pts, sizeof(pts));
    }
    if (g_line && std::fabs(pose::ride_turn_deg() - g_line_ro) > 0.5f) {
        float keep[2] = {0, 0};
        for (int c = 0; c < 2; ++c)
            if (g_h[c].held) keep[c] = side_of(g_h[c].p) - g_h[c].s0;
        set_axes();
        for (int c = 0; c < 2; ++c)
            if (g_h[c].held) g_h[c].s0 = side_of(g_h[c].p) - keep[c];
    }
    for (int c = 0; c < 2; ++c) {
        HandHold& h = g_h[c];
        const hands::Hand hd = hands::get(c);
        const bool was = h.grip;
        h.grip = hd.grip > (was ? kGripOff : kGripOn);
        h.trig = hd.trigger > (h.trig ? 0.35f : 0.55f);
        const float* lp = hd.grip_valid ? hd.grip_pos : (hd.valid ? hd.pos : nullptr);
        h.p_ok = able && lp && camera_lever::local_rel(lp, h.p);
        float best = 1e9f;
        bool from_rope = false;
        if (h.p_ok) {
            for (const ReinPt& q : pts) {
                if (!q.id || now - q.ms > kPtFreshMs) continue;
                for (int j = 0; j < q.n; ++j) {
                    const float d = dist3(q.rel[j], h.p);
                    if (d < best) {
                        best = d;
                        from_rope = true;
                    }
                }
            }
            if (!from_rope) {
                float fb[3];
                horse_to_rel(kFallback, fb);
                best = dist3(fb, h.p);
            }
        }
        const bool empty = able && hand_empty(c, st);
        const bool in_reach = h.p_ok && empty && best <= (from_rope ? g_reach : kFallbackReach);
        if (h.grip && !was && !h.held && in_reach && head_ok) start(c, now, head, best, from_rope);
        else if (h.held && (!h.grip || !h.p_ok)) stop(c, now, !able ? "not riding" : !h.grip ? "the hand opened" : "no hand");
        if (h.held) {
            h.ht[h.hi] = now;
            h.hy[h.hi] = h.p[1];
            h.hi = (h.hi + 1) % kHist;
            if (h.hn < kHist) ++h.hn;
        }
        g_want[c].store(h.held || in_reach, std::memory_order_relaxed);
        g_held_pub[c].store(h.held, std::memory_order_relaxed);
    }
    int n = 0;
    float ss = 0.0f, hd = 0.0f;
    float neck[3] = {head[0], head[1] - g_sphere_drop, head[2]};
    for (int c = 0; c < 2; ++c) {
        const HandHold& h = g_h[c];
        if (!h.held) continue;
        ss += side_of(h.p) - h.s0;
        hd += head_ok ? dist3(h.p, neck) : 9.0f;
        ++n;
    }
    g_nheld = n;
    g_steer = n ? ss / n : 0.0f;
    g_head_d = n ? hd / n : 9.0f;
    const float hard_r = g_hard.load(std::memory_order_relaxed), rb_r = g_brake.load(std::memory_order_relaxed);
    {
        bool trig = false;
        for (int c = 0; c < 2; ++c) trig = trig || (g_h[c].held && g_h[c].trig);
        float pitch = 0.0f;
        const bool aimed = n && holster::barrel_pitch(&pitch) && pitch >= g_aim_min && pitch <= g_aim_max;
        if (aimed != g_aimed && n)
            log::limited("reins.aim", 60, "[reins] %s", aimed ? "a gun aimed forward: the trigger does not brake; the hard sphere holds RB"
                                                                : "no gun aimed forward: the trigger brakes again");
        g_aimed = aimed;
        const bool tb = trig && !aimed;
        if (tb && !g_trig) {
            g_ramp_d0 = std::fmax(g_head_d, rb_r + 0.10f);
            const uint64_t k = g_trig_brakes.fetch_add(1, std::memory_order_relaxed) + 1;
            if (k <= 100)
                log::info("[reins] the trigger brakes (the %llu. time): the hands %.2f m from the spheres' centre; the steps down quicken "
                          "from %.2f m in to the RB sphere (%.2f m), the hard stop within %.2f m",
                          static_cast<unsigned long long>(k), g_head_d, g_ramp_d0, rb_r, hard_r);
        }
        g_trig = tb;
        const bool zones = !aimed && (tb || !g_spheres_need_trig);
        int zone = 0;
        if (n) {
            if (aimed) zone = g_head_d <= hard_r ? 2 : 0;
            else if (zones && g_head_d <= hard_r) zone = 3;
            else if (zones && g_head_d <= rb_r) zone = 2;
            else if (tb) zone = 1;
        }
        if (zone != g_zone && n)
            log::limited("reins.zone", 1000, "[reins] the brake: %s (the hands %.2f m from the spheres' centre, %.1f m/s)",
                         zone == 3 ? "the hard stop (RB + the stick back)" : zone == 2 ? (aimed ? "RB held (a gun aimed)" : "RB held")
                         : zone == 1                                            ? "the trigger steps the pace down"
                                                                                : "off",
                         g_head_d, road::speed());
        g_zone = zone;
    }
    const bool both = g_h[0].held && g_h[1].held;
    const bool braking_now = g_zone != 0;
    if (n && (seat == 1 || both) && g_flick_on.load(std::memory_order_relaxed) && !braking_now) {
        for (int c = 0; c < 2; ++c) {
            HandHold& h = g_h[c];
            if (!h.held || !flick(h, c, now)) continue;
            h.last_flick = now;
            spurs::reins_snap(c);
            const uint64_t f = g_flicks.fetch_add(1, std::memory_order_relaxed) + 1;
            if (seat == 2) {
                g_spur_left = g_wagon_taps;
                g_spur_next = now;
                if (!g_wagon_road) log::info("[reins] the wagon's road following begins (a whip: %d spur taps)", g_wagon_taps);
                g_wagon_road = true;
                g_wagon_flicks.fetch_add(1, std::memory_order_relaxed);
            } else {
                g_a_until = now + kSpurTapMs;
                g_whip_up = true;
                g_whips.fetch_add(1, std::memory_order_relaxed);
            }
            if (f <= 100 || f % 50 == 0)
                log::info("[reins] a whip of the %s hand: %s (%.3f m down, %.2f m/s; the %llu. whip)", c ? "right" : "left",
                          seat == 2 ? "a wagon: a burst of A taps" : "A tapped (the game's spur)", h.s_drop, h.s_peak,
                          static_cast<unsigned long long>(f));
        }
    }
    g_road_cand = seat == 1 && n == 0 && g_road_cfg.load(std::memory_order_relaxed) && road_weapon(st) && pose::anchor_active() &&
                  !menu::visible();
    if (!g_road_cand && g_road_on) {
        g_road_on = false;
        log::info("[reins] the road following ends (%s)", n ? "a hand took the reins" : "no gun or throwable in hand");
    }
    const bool reins_road = seat == 1 && n > 0 && g_reins_road.load(std::memory_order_relaxed);
    road::frame(now, st, (g_road_cand && (g_road_on || road::speed() > 1.0f)) || reins_road || (seat == 2 && g_wagon_road));
    if (g_road_on || (seat == 1 && n > 0)) road::ask_freshness(now, st.mount);
    if (n && now - g_log_ms >= 1000.0) {
        g_log_ms = now;
        const int gait = fps_move::horse_gait();
        log::info("[reins] held by %d hand(s): steer %+.3f m (%+.2f of full), %.3f m from the spheres' centre (%s), the stick forward %d, "
                  "gait %d (its road speed %.1f, %s), lifted to %.1f, %s, %.1f m/s",
                  n, g_steer, std::fmax(-1.0f, std::fmin(1.0f, g_steer / g_full.load())), g_head_d,
                  g_zone == 3   ? "the hard stop"
                  : g_zone == 2 ? (g_aimed ? "a gun aimed: RB held" : "RB held")
                  : g_zone == 1 ? "the trigger: stepping down"
                  : g_aimed     ? "a gun aimed: no brake"
                                : "no brake",
                  g_going ? 1 : 0, gait, gait >= 0 && gait < kGaits ? g_gait_v[gait] : 0.0f,
                  gait >= 0 && gait < kGaits && g_gait_road[gait] ? "from a road" : "not yet from a road", g_lift_to,
                  g_on_road ? "on a road" : "off the road", road::speed());
    }
}

namespace {

float gait_road_speed(double now, float v, bool learn) {
    const int gait = fps_move::horse_gait();
    if (gait != g_gait_was) {
        log::limited("reins.gait", 3000, "[horse] gait %d -> %d at %.1f m/s (%s; its road speed %.1f%s)", g_gait_was, gait, v,
                     g_on_road ? "on a road" : "off the road", gait >= 0 && gait < kGaits ? g_gait_v[gait] : 0.0f,
                     gait >= 0 && gait < kGaits && g_gait_road[gait] ? ", from a road" : "");
        g_gait_was = gait;
        g_gait_ms = now;
    }
    const float dt = static_cast<float>(std::fmin(0.1, std::fmax(0.0, (now - g_learn_ms) / 1000.0)));
    g_learn_ms = now;
    if (gait < 0 || gait >= kGaits) return 0.0f;
    float& gv = g_gait_v[gait];
    if (learn && now - g_gait_ms > 1000.0 && v > 0.5f && fps_move::horse_grounded()) {
        if (g_on_road) {
            if (!g_gait_road[gait]) {
                g_gait_road[gait] = true;
                gv = v;
            }
            gv += (v - gv) * std::fmin(1.0f, dt / 1.0f);
        } else if (!g_gait_road[gait]) {
            gv += (v - gv) * std::fmin(1.0f, dt / (v > gv ? 0.5f : 10.0f));
        }
    }
    return gv;
}

double g_set_until = 0.0;
double g_stand_ms = -1.0;
bool g_reins_road_on = false, g_override = false, g_reins_was = false;
std::atomic<uint64_t> g_reins_road_frames{0}, g_reins_overrides{0};

void gait_hold(xinput::PadState& pad, double now, bool a_rise, bool braking) {
    const float v = road::speed();
    braking = braking || (pad.buttons & XINPUT_GAMEPAD_RIGHT_SHOULDER) != 0;
    if (a_rise) g_set_until = now + 1500.0;
    if (braking) g_road_target = std::fmin(g_road_target, v);
    else if (now < g_set_until || v > g_road_target + 0.5f) g_road_target = std::fmax(g_road_target, v);
    if (v < 0.6f && now >= g_set_until) {
        if (g_stand_ms < 0.0) g_stand_ms = now;
        else if (now - g_stand_ms > 2000.0) g_road_target = 0.0f;
    } else {
        g_stand_ms = -1.0;
    }
    float f = 0.0f;
    const bool fk = road::freshness(now, &f);
    if (fk) g_fresh_max = std::fmax(g_fresh_max, f);
    const bool fresh_ok = fk && g_fresh_max > 0.0f && f >= 0.35f * g_fresh_max;
    if (g_hold_gait.load(std::memory_order_relaxed) && !braking && fresh_ok && g_road_target > 1.0f && v < g_road_target - 0.8f &&
        now - g_hold_tap_ms > 500.0) {
        g_hold_tap_ms = now;
        g_a_until = now + kSpurTapMs;
        const uint64_t k = g_hold_taps.fetch_add(1, std::memory_order_relaxed) + 1;
        if (k <= 50 || k % 100 == 0)
            log::info("[reins] the gait held: a spur tap (%.1f m/s, held %.1f; freshness %.3f of %.3f; the %llu. tap)", v, g_road_target, f,
                      g_fresh_max, static_cast<unsigned long long>(k));
    }
}

void horse_road(xinput::PadState& pad, double now, bool a_rise) {
    const float sx = pad.lx / 32767.0f, sy = pad.ly / 32767.0f, smag = std::sqrt(sx * sx + sy * sy);
    const float v = road::speed();
    if (!g_road_cand) return;
    if (smag > 0.35f) {
        if (g_road_on) log::info("[reins] the road following yields to the stick (%.2f)", smag);
        g_road_on = false;
        return;
    }
    if (!g_road_on) {
        if (smag >= 0.25f || v < 1.5f) return;
        g_road_on = true;
        g_road_target = v;
        g_road_slow_ms = -1.0;
        const uint64_t k = g_road_starts.fetch_add(1, std::memory_order_relaxed) + 1;
        if (k <= 200 || k % 50 == 0)
            log::info("[reins] the road following begins (a gun or a throwable in hand, the reins free, the stick centred; the gait held "
                      "at %.1f m/s; the %llu. time)",
                      v, static_cast<unsigned long long>(k));
    }
    if (v < 0.6f) {
        if (g_road_slow_ms < 0.0) g_road_slow_ms = now;
        else if (now - g_road_slow_ms > 1000.0) {
            g_road_on = false;
            log::info("[reins] the road following ends (the horse stopped)");
            return;
        }
    } else {
        g_road_slow_ms = -1.0;
    }
    float x = 0.0f;
    bool on = false;
    road::steer(g_st, now, &x, &on);
    float ox = 0.0f, oy = 0.0f;
    stick_of(x, g_pace_cfg.load(std::memory_order_relaxed) ? 1.0f : 0.0f, pad.ly / 32767.0f, &ox, &oy);
    pad.lx = to16(ox);
    pad.ly = to16(oy);
    gait_hold(pad, now, a_rise, false);
}

}

void apply(xinput::PadState& pad, int seat, double now) {
    const bool player_a = (pad.buttons & XINPUT_GAMEPAD_A) != 0;
    const bool a_rise = player_a && !g_player_a_was;
    g_player_a_was = player_a;
    if (seat == 0 || seat != g_seat) {
        g_brake_t0 = -1.0;
        g_hard_was = false;
        fps_move::horse_set(0, 0.0f, 1.0f);
        return;
    }
    if (seat == 2) fps_move::horse_set(0, 0.0f, 1.0f);
    if (g_spur_left > 0 && now >= g_spur_next) {
        g_a_until = now + kSpurTapMs;
        g_spur_next = now + 250.0;
        --g_spur_left;
    }
    const float hard_r = g_hard.load(std::memory_order_relaxed);
    if (seat == 2) {
        const bool both = g_h[0].held && g_h[1].held;
        const bool rb = both && g_trig, hard = rb && g_head_d <= hard_r;
        const float sx = pad.lx / 32767.0f, sy = pad.ly / 32767.0f;
        if (g_wagon_road && (a_rise || std::sqrt(sx * sx + sy * sy) > 0.85f)) {
            g_wagon_road = false;
            log::info("[reins] the wagon's road following ends (%s)", a_rise ? "A pressed" : "the stick pushed hard");
        }
        if (g_wagon_road && !hard) {
            float x = 0.0f;
            bool on = false;
            road::steer(g_st, now, &x, &on);
            pad.lx = to16(x);
        }
        if (hard) {
            pad.lx = 0;
            pad.ly = to16(-1.0f);
            if (!g_hard_was) log::info("[reins] the wagon's hard brake (RB + the stick back): the hands %.3f m from the headset", g_head_d);
        }
        g_hard_was = hard;
        if (rb) pad.buttons |= XINPUT_GAMEPAD_RIGHT_SHOULDER;
        if (now < g_a_until) pad.buttons |= XINPUT_GAMEPAD_A;
        return;
    }
    if (g_nheld == 0) {
        g_brake_t0 = -1.0;
        g_hard_was = false;
        if (g_reins_was) {
            g_reins_was = false;
            if (g_reins_road_on) log::info("[reins] the reins let go: the road no longer steers");
            g_reins_road_on = g_override = false;
        }
        g_lift_to = 0.0f;
        fps_move::horse_set(g_st.mount, 0.0f, 1.0f);
        horse_road(pad, now, a_rise);
        if (now < g_a_until) pad.buttons |= XINPUT_GAMEPAD_A;
        return;
    }
    const float full = g_full.load(std::memory_order_relaxed);
    const float a = std::fabs(g_steer);
    float sn = a <= g_dead ? 0.0f : std::fmin(1.0f, (a - g_dead) / std::fmax(0.01f, full - g_dead));
    if (g_steer < 0.0f) sn = -sn;
    if (g_stick_add.load(std::memory_order_relaxed)) {
        const float sx = pad.lx / 32767.0f, ax = std::fabs(sx);
        const float st = ax <= g_stick_dead ? 0.0f : std::copysign((ax - g_stick_dead) / std::fmax(0.05f, 1.0f - g_stick_dead), sx);
        if (st != 0.0f) {
            const uint64_t k = g_stick_adds.fetch_add(1, std::memory_order_relaxed) + 1;
            if (k == 1 || k % 2000 == 0)
                log::info("[reins] the stick adds %+.2f to the reins' %+.2f (%llu frames so far)", st, sn, static_cast<unsigned long long>(k));
        }
        sn = std::fmin(1.0f, std::fmax(-1.0f, sn + st));
    }
    const float v = road::speed();
    const bool pace_on = g_pace_cfg.load(std::memory_order_relaxed);
    const float thumb_y = pad.ly / 32767.0f;
    if (!g_reins_was) {
        g_reins_was = true;
        g_override = false;
        g_going = v > 1.0f;
        g_still_ms = -1.0;
        g_trig_was = false;
        g_blevel = -1;
        log::limited("reins.grab", 500, "[reins] the grab at %.1f m/s: %s", v,
                     g_going ? "the stick held forward (the horse keeps its pace)" : "standing until his A or a whip");
    }
    const bool whip = g_whip_up;
    g_whip_up = false;
    if (a_rise || whip) spurs::spur_tap();
    if (pace_on && (a_rise || whip) && !g_going) {
        g_going = true;
        g_goes.fetch_add(1, std::memory_order_relaxed);
        log::limited("reins.go", 500, "[reins] the pace: the stick held forward from now (%s at %.1f m/s)", whip ? "a whip" : "his A", v);
    }
    const bool rb = g_zone >= 2, hard = g_zone == 3;
    const bool braking = g_zone != 0;
    if (g_going && braking && v < 0.6f) {
        if (g_still_ms < 0.0) {
            g_still_ms = now;
        } else if (now - g_still_ms > 700.0) {
            g_going = false;
            g_still_ms = -1.0;
            log::limited("reins.stand", 500, "[reins] the pace: the horse stands after the brake: the forward stick off until his A or a whip");
        }
    } else {
        g_still_ms = -1.0;
    }
    float steer = sn;
    const float as = std::fabs(sn);
    if (g_override) {
        if (as < 0.7f * g_road_override) g_override = false;
    } else if (as >= g_road_override) {
        g_override = true;
        if (g_reins_road_on) g_reins_overrides.fetch_add(1, std::memory_order_relaxed);
    }
    bool road_now = false;
    g_on_road = false;
    if (g_reins_road.load(std::memory_order_relaxed) && !braking && !g_override) {
        float rx = 0.0f;
        bool on = false;
        if (road::steer(g_st, now, &rx, &on) && on) {
            steer = rx;
            road_now = true;
            g_on_road = true;
            g_reins_road_frames.fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (road_now != g_reins_road_on) {
        log::info("[reins] reins held: %s", road_now ? "on a road, the road steers"
                                            : g_override ? "a hard pull: the reins steer"
                                            : braking    ? "braking: the reins steer"
                                                         : "no road under the horse: the reins steer");
        g_reins_road_on = road_now;
    }
    {
        const float rb_r = g_brake.load(std::memory_order_relaxed);
        if (g_trig && !g_trig_was) {
            g_blevel = std::max(0, step_of_speed(v) - 1);
            g_down_ms = now;
            g_step_downs.fetch_add(1, std::memory_order_relaxed);
            log::limited("reins.step", 2000, "[reins] the brake: step %d (%s, %.1f m/s) at %.1f m/s (the trigger)", g_blevel, step_name(g_blevel),
                         step_speed(g_blevel), v);
        } else if (g_zone == 1 && g_blevel > 0) {
            const double u = std::fmin(1.0, std::fmax(0.0, (g_head_d - rb_r) / std::fmax(0.02f, g_ramp_d0 - rb_r)));
            const double period = g_down_fast + (g_down_slow - g_down_fast) * u;
            if (now - g_down_ms >= period) {
                g_down_ms = now;
                --g_blevel;
                g_step_downs.fetch_add(1, std::memory_order_relaxed);
                log::limited("reins.step", 2000, "[reins] the brake: step %d (%s, %.1f m/s) at %.1f m/s (the trigger's steps)", g_blevel,
                             step_name(g_blevel), step_speed(g_blevel), v);
            }
        }
        if (g_zone >= 2) {
            g_down_ms = now;
            g_blevel = g_blevel < 0 ? step_of_speed(v) : std::min(g_blevel, step_of_speed(v));
        }
        if (g_zone == 0) g_blevel = -1;
        g_trig_was = g_trig;
    }
    float m = 0.0f;
    if (pace_on && g_going && thumb_y >= -0.3f) {
        if (g_zone == 0) m = 1.0f;
        else if (g_zone <= 2 && g_blevel >= 0)
            m = g_blevel == 0 ? 0.0f : g_blevel == 1 || v > step_speed(g_blevel) + kEaseOver ? g_walk_stick : 1.0f;
    }
    const float road_v = gait_road_speed(now, v, m > 0.5f);
    g_lift_to = g_road_speed_cfg.load(std::memory_order_relaxed) && m > 0.5f ? road_v : 0.0f;
    const bool both = g_h[0].held && g_h[1].held;
    fps_move::horse_set(g_st.mount, g_lift_to, both ? g_jump_both : 1.0f);
    float ox = 0.0f, oy = 0.0f;
    stick_of(steer, m, thumb_y, &ox, &oy);
    if (hard) {
        ox = 0.0f;
        oy = -1.0f;
    }
    if (hard && !g_hard_was) {
        const uint64_t k = g_hards.fetch_add(1, std::memory_order_relaxed) + 1;
        if (k <= 100)
            log::info("[reins] the hard brake (RB + the stick back): the hands %.3f m from the spheres' centre (the %llu. time)", g_head_d,
                      static_cast<unsigned long long>(k));
    }
    g_hard_was = hard;
    pad.lx = to16(ox);
    pad.ly = to16(oy);
    if (rb) pad.buttons |= XINPUT_GAMEPAD_RIGHT_SHOULDER;
    if (now < g_a_until) pad.buttons |= XINPUT_GAMEPAD_A;
}

namespace {

struct RopeDiag {
    uintptr_t id = 0;
    uint8_t f[3] = {};
    int n = 0;
    float kd = 0, pd = 0, rel[3] = {};
    bool rel_ok = false, taken = false;
};
std::mutex g_diag_mutex;
RopeDiag g_diag[8];
int g_ndiag = 0;
double g_diag_ms = 0.0;
uint64_t g_diag_logs = 0;

void diag_add(const RopeDiag& d) {
    std::lock_guard lock(g_diag_mutex);
    for (int i = 0; i < g_ndiag; ++i)
        if (g_diag[i].id == d.id) {
            if (d.kd < g_diag[i].kd) g_diag[i] = d;
            return;
        }
    if (g_ndiag < 8) {
        g_diag[g_ndiag++] = d;
        return;
    }
    int worst = 0;
    for (int i = 1; i < 8; ++i)
        if (g_diag[i].kd > g_diag[worst].kd) worst = i;
    if (d.kd < g_diag[worst].kd) g_diag[worst] = d;
}
void diag_flush(double now) {
    std::lock_guard lock(g_diag_mutex);
    if (now - g_diag_ms < 1000.0) return;
    g_diag_ms = now;
    if (g_ndiag && g_seat_pub.load(std::memory_order_relaxed) != 0 && (g_diag_logs < 120 || g_diag_logs % 10 == 0)) {
        char line[1400];
        int at = std::snprintf(line, sizeof(line), "[reins] ropes near (seat %d):", g_seat_pub.load());
        for (int i = 0; i < g_ndiag && at < static_cast<int>(sizeof(line)) - 160; ++i) {
            const RopeDiag& d = g_diag[i];
            at += std::snprintf(line + at, sizeof(line) - at, " | %p flags %d%d%d, %d pts, cam %.2f m, palm %.2f m, rel (%.2f %.2f %.2f)%s",
                                reinterpret_cast<void*>(d.id), d.f[0], d.f[1], d.f[2], d.n, d.kd, d.pd, d.rel_ok ? d.rel[0] : 0.0f,
                                d.rel_ok ? d.rel[1] : 0.0f, d.rel_ok ? d.rel[2] : 0.0f, d.taken ? " TAKEN" : "");
        }
        log::info("%s", line);
    }
    if (g_ndiag) ++g_diag_logs;
    g_ndiag = 0;
}
void sag_curve(const float a[3], const float b[3], float sag, float t, float out[3]) {
    float m[3];
    for (int c = 0; c < 3; ++c) m[c] = (a[c] + b[c]) * 0.5f;
    m[1] -= 2.0f * sag;
    const float u = 1.0f - t;
    for (int c = 0; c < 3; ++c) out[c] = u * u * a[c] + 2.0f * u * t * m[c] + t * t * b[c];
}

}

bool rope_points(RopePointsFn orig, uintptr_t lod, uint64_t cam, uintptr_t model, uintptr_t pts, uintptr_t ld, uint32_t p6, uint32_t p7,
                 bool in_lasso) {
    if (!orig || !pts || in_lasso || !g_on.load(std::memory_order_relaxed) ||
        *reinterpret_cast<const DWORD*>(anchors::addr(anchors::Id::RenderThreadId)) != GetCurrentThreadId())
        return false;
    const double now = log::now_ms();
    diag_flush(now);
    int32_t n = 0;
    uint8_t fl[3] = {};
    if (!safe_copy(&n, pts + 0x800, sizeof(n)) || n < 2 || n > 128) return false;
    if (!safe_copy(fl, pts - 0xb0 + 0x8d0, 3)) return false;
    const int seat = g_seat_pub.load(std::memory_order_relaxed);
    if (!fl[2] && seat == 0) return false;
    alignas(16) static thread_local float buf[0x810 / 4];
    if (!safe_copy(buf, pts, 0x804)) return false;
    body::BodyPoints bp{};
    if (!body::body_points(&bp) || !bp.cam_ok) return false;
    const float* cp = bp.cam + 12;
    int k = 0;
    float kd = 1e9f;
    for (int i = 0; i < n; ++i) {
        const float d = dist3(buf + i * 4, cp);
        if (d < kd) {
            kd = d;
            k = i;
        }
    }
    float* Pk = buf + k * 4;
    RopeDiag dg;
    dg.id = pts;
    std::memcpy(dg.f, fl, 3);
    dg.n = n;
    dg.kd = kd;
    dg.pd = 1e9f;
    for (int c = 0; c < 2; ++c) {
        float palm[3];
        if (palm_of(bp, c, palm))
            for (int i = 0; i < n; ++i) dg.pd = std::fmin(dg.pd, dist3(buf + i * 4, palm));
    }
    float rel[3] = {}, turn = 0.0f;
    dg.rel_ok = kd <= 3.0f && camera_lever::world_to_local_rel(bp.cam, Pk, rel, &turn);
    if (dg.rel_ok) std::memcpy(dg.rel, rel, sizeof(rel));
    const bool zone = dg.rel_ok && rel[2] <= 0.1f && rel[2] >= -1.2f && rel[1] <= -0.05f && rel[1] >= -1.0f && std::fabs(rel[0]) <= 0.7f;
    dg.taken = (fl[2] && kd <= kPlayerRopeM) || (seat != 0 && kd <= 1.2f && zone);
    if (kd <= 3.0f || fl[2]) diag_add(dg);
    if (!dg.taken) {
        if (fl[2]) g_rope_far.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    const uint64_t seen = g_rope_seen.fetch_add(1, std::memory_order_relaxed) + 1;
    if (dg.rel_ok) {
        float pr[kPubPts][3];
        std::memcpy(pr[0], rel, sizeof(pr[0]));
        int np = 1;
        for (int j = 1; j <= (kPubPts - 1) / 2; ++j)
            for (int sgn = -1; sgn <= 1; sgn += 2) {
                const int i = k + sgn * 2 * j;
                float t = 0.0f;
                if (i >= 0 && i < n && np < kPubPts && camera_lever::world_to_local_rel(bp.cam, buf + i * 4, pr[np], &t)) ++np;
            }
        publish(pts, pr, np, now);
        if (seen <= 6 || seen % 20000 == 0)
            log::info("[reins] the player's reins (%llu seen; flags %d%d%d): %d points, the held point #%d %.2f m from the camera (the "
                      "ends %.2f / %.2f m), recentred (%.2f %.2f %.2f)",
                      static_cast<unsigned long long>(seen), fl[0], fl[1], fl[2], n, k, kd, dist3(buf, cp), dist3(buf + (n - 1) * 4, cp),
                      rel[0], rel[1], rel[2]);
    }
    if (!g_bend.load(std::memory_order_relaxed)) return false;
    float w[2] = {blend(0, now), blend(1, now)};
    if (w[0] <= 0.0f && w[1] <= 0.0f) return false;
    float palm[2][3] = {};
    bool pok[2] = {false, false};
    for (int c = 0; c < 2; ++c) pok[c] = w[c] > 0.0f && palm_of(bp, c, palm[c]) && dist3(palm[c], Pk) < 2.0f;
    if (!pok[0] && !pok[1]) return false;
    float s[128];
    s[0] = 0.0f;
    for (int i = 1; i < n; ++i) s[i] = s[i - 1] + dist3(buf + i * 4, buf + (i - 1) * 4);
    float E0[3], E1[3];
    std::memcpy(E0, buf, sizeof(E0));
    std::memcpy(E1, buf + (n - 1) * 4, sizeof(E1));
    const int one = pok[0] && pok[1] ? (w[0] >= w[1] ? 0 : 1) : (pok[0] ? 0 : 1);
    const float* T = palm[one];
    const bool two = pok[0] && pok[1];
    const float w2 = two ? std::fmin(w[0], w[1]) : 0.0f;
    int ha = 0, hb = 1;
    if (two && dist3(E0, palm[1]) + dist3(E1, palm[0]) < dist3(E0, palm[0]) + dist3(E1, palm[1])) {
        ha = 1;
        hb = 0;
    }
    const float L0 = dist3(E0, palm[ha]), dab = dist3(palm[ha], palm[hb]), Lm = std::fmax(0.05f, dab * 1.25f), L1 = dist3(palm[hb], E1);
    const float Lt = std::fmax(1e-3f, L0 + Lm + L1);
    const float wt = std::fmax(w[0] * (pok[0] ? 1.0f : 0.0f), w[1] * (pok[1] ? 1.0f : 0.0f));
    for (int i = 0; i < n; ++i) {
        float q[3];
        if (i <= k) sag_curve(E0, T, 0.10f * dist3(E0, T), k > 0 ? s[i] / std::fmax(1e-4f, s[k]) : 1.0f, q);
        else sag_curve(T, E1, 0.10f * dist3(E1, T), (s[i] - s[k]) / std::fmax(1e-4f, s[n - 1] - s[k]), q);
        if (w2 > 0.0f) {
            float q2[3];
            const float u = s[i] / std::fmax(1e-4f, s[n - 1]) * Lt;
            if (u <= L0) sag_curve(E0, palm[ha], 0.10f * L0, u / std::fmax(1e-4f, L0), q2);
            else if (u <= L0 + Lm) sag_curve(palm[ha], palm[hb], 0.14f * Lm, (u - L0) / Lm, q2);
            else sag_curve(palm[hb], E1, 0.10f * L1, (u - L0 - Lm) / std::fmax(1e-4f, L1), q2);
            for (int c = 0; c < 3; ++c) q[c] += (q2[c] - q[c]) * w2;
        }
        float* p = buf + i * 4;
        for (int c = 0; c < 3; ++c) p[c] += (q[c] - p[c]) * wt;
    }
    if (g_neck_on.load(std::memory_order_relaxed)) {
        float B[3], f[3] = {0, 0, 0};
        for (int c = 0; c < 3; ++c) B[c] = (E0[c] + E1[c]) * 0.5f;
        f[0] = B[0] - cp[0];
        f[2] = B[2] - cp[2];
        const float fl2 = std::sqrt(f[0] * f[0] + f[2] * f[2]);
        if (fl2 > 0.2f) {
            f[0] /= fl2;
            f[2] /= fl2;
            const float S[3] = {B[0] - f[0] * 0.76f, B[1] - 0.18f, B[2] - f[2] * 0.76f};
            const float P[3] = {B[0] - f[0] * 0.30f, B[1] + 0.12f, B[2] - f[2] * 0.30f};
            const float ax[3] = {P[0] - S[0], P[1] - S[1], P[2] - S[2]};
            const float al2 = ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2];
            int pushed = 0;
            for (int i = 1; i < n - 1; ++i) {
                float* p = buf + i * 4;
                const float d0[3] = {p[0] - S[0], p[1] - S[1], p[2] - S[2]};
                const float t = std::fmax(0.0f, std::fmin(1.0f, (d0[0] * ax[0] + d0[1] * ax[1] + d0[2] * ax[2]) / al2));
                const float X[3] = {S[0] + ax[0] * t, S[1] + ax[1] * t, S[2] + ax[2] * t};
                float d[3] = {p[0] - X[0], p[1] - X[1], p[2] - X[2]};
                const float dl = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                const float r = g_neck_r * (1.0f - 0.2f * t) + 0.015f;
                if (dl >= r) continue;
                if (dl < 1e-4f) {
                    d[0] = 0.0f;
                    d[1] = 1.0f;
                    d[2] = 0.0f;
                } else {
                    for (int c = 0; c < 3; ++c) d[c] /= dl;
                }
                for (int c = 0; c < 3; ++c) p[c] = X[c] + d[c] * r;
                ++pushed;
            }
            if (pushed) g_neck_pushes.fetch_add(1, std::memory_order_relaxed);
        }
    }
    orig(lod, cam, model, reinterpret_cast<uintptr_t>(buf), ld, p6, p7);
    g_rope_bent.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool grip_wanted(int c) { return c >= 0 && c < 2 && g_want[c].load(std::memory_order_relaxed); }
bool holding(int c) { return c >= 0 && c < 2 && g_held_pub[c].load(std::memory_order_relaxed); }
bool any_held() { return holding(0) || holding(1); }

bool enabled() { return g_on.load(); }
void set_enabled(bool on, bool save) {
    if (g_on.exchange(on) != on) log::info("[reins] [Horse] Reins %d", on ? 1 : 0);
    if (save) config::set("Horse", "Reins", on ? "1" : "0");
}
float full_turn_m() { return g_full.load(); }
void set_full_turn_m(float m, bool save) {
    m = std::fmin(0.80f, std::fmax(0.05f, m));
    g_full = m;
    char b[32];
    std::snprintf(b, sizeof(b), "%.2f", m);
    if (save) config::set("Horse", "ReinsFullTurn", b);
}
float brake_m() { return g_brake.load(); }
void set_brake_m(float m, bool save) {
    m = std::fmin(0.80f, std::fmax(g_hard.load() + 0.02f, m));
    g_brake = m;
    char b[32];
    std::snprintf(b, sizeof(b), "%.2f", m);
    if (save) config::set("Horse", "ReinsRBSphere", b);
}
float hard_m() { return g_hard.load(); }
void set_hard_m(float m, bool save) {
    m = std::fmin(0.50f, std::fmax(0.05f, m));
    g_hard = m;
    char b[32];
    std::snprintf(b, sizeof(b), "%.2f", m);
    if (save) config::set("Horse", "ReinsHardSphere", b);
}

bool stick_add() { return g_stick_add.load(); }
void set_stick_add(bool on, bool save) {
    if (g_stick_add.exchange(on) != on) log::info("[reins] [Horse] ReinsStick %d", on ? 1 : 0);
    if (save) config::set("Horse", "ReinsStick", on ? "1" : "0");
}
bool reins_road() { return g_reins_road.load(); }
void set_reins_road(bool on, bool save) {
    if (g_reins_road.exchange(on) != on) log::info("[reins] [Horse] ReinsRoad %d", on ? 1 : 0);
    if (save) config::set("Horse", "ReinsRoad", on ? "1" : "0");
}
bool road_follow() { return g_road_cfg.load(); }
void set_road_follow(bool on, bool save) {
    if (g_road_cfg.exchange(on) != on) log::info("[reins] [Horse] RoadFollow %d", on ? 1 : 0);
    if (save) config::set("Horse", "RoadFollow", on ? "1" : "0");
}
bool wagon() { return g_wagon_cfg.load(); }
void set_wagon(bool on, bool save) {
    if (g_wagon_cfg.exchange(on) != on) log::info("[reins] [Horse] ReinsWagon %d", on ? 1 : 0);
    if (save) config::set("Horse", "ReinsWagon", on ? "1" : "0");
}

std::string status() {
    char b[480];
    std::snprintf(b, sizeof(b),
                  "reins %d (held %d %d; grabs %llu, by the fallback point %llu; rein ropes seen %llu, far %llu, bent %llu; whips %llu (a "
                  "horse's %llu), strokes under the gate %llu, hard brakes %llu; the stick held forward %llu times) | ",
                  g_on.load() ? 1 : 0, g_held_pub[0].load() ? 1 : 0, g_held_pub[1].load() ? 1 : 0, static_cast<unsigned long long>(g_grabs.load()),
                  static_cast<unsigned long long>(g_fallback_grabs.load()), static_cast<unsigned long long>(g_rope_seen.load()),
                  static_cast<unsigned long long>(g_rope_far.load()), static_cast<unsigned long long>(g_rope_bent.load()),
                  static_cast<unsigned long long>(g_flicks.load()), static_cast<unsigned long long>(g_whips.load()),
                  static_cast<unsigned long long>(g_strokes_under.load()), static_cast<unsigned long long>(g_hards.load()),
                  static_cast<unsigned long long>(g_goes.load()));
    return b + fps_move::horse_status();
}

}
