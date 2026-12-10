#include "core/flywheel.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#include "core/audio.h"
#include "core/config.h"
#include "core/controllers.h"
#include "core/hands.h"
#include "core/holster.h"
#include "core/kit/john_grab.h"
#include "core/log.h"

namespace rdrvr::flywheel {
namespace {

constexpr double kTwoPi = 6.283185307179586;
constexpr double kPi = 3.141592653589793;
constexpr double kG = 9.81;
constexpr double kViscous = 0.3;
constexpr double kStickRate = 1.5;
constexpr double kHangRampMs = 500.0;
constexpr double kHangViscous = 1.5;
constexpr double kOutMs = 120.0;

std::atomic<bool> g_on{true};
std::atomic<float> g_max_turns{8.0f}, g_spin_time{6.0f}, g_flick_speed{8.0f}, g_gravity{12.0f}, g_hang_gravity{40.0f};
std::atomic<float> g_tap_ms{200.0f}, g_window_ms{300.0f}, g_sway{1.0f}, g_tick_amp{0.25f}, g_catch_amp{0.6f}, g_volume{0.8f};
std::atomic<bool> g_reverse{false};
std::atomic<bool> g_ring_reload{true};
std::atomic<uint64_t> g_ring_loads{0}, g_ring_empty{0}, g_ring_rounds{0};
std::atomic<bool> g_hit_on{true};
std::atomic<float> g_hit_r{0.15f};
std::atomic<uint64_t> g_hits{0}, g_hit_loads{0};

struct Aff {
    double r[3][3];
    double t[3];
};
Aff aff_of(const float* m) {
    Aff a;
    for (int i = 0; i < 3; ++i) {
        for (int k = 0; k < 3; ++k) a.r[i][k] = m[i * 4 + k];
        a.t[i] = m[12 + i];
    }
    return a;
}
bool aff_inv(const Aff& a, Aff& o) {
    const double(*m)[3] = a.r;
    const double c00 = m[1][1] * m[2][2] - m[1][2] * m[2][1], c01 = m[1][2] * m[2][0] - m[1][0] * m[2][2], c02 = m[1][0] * m[2][1] - m[1][1] * m[2][0];
    const double det = m[0][0] * c00 + m[0][1] * c01 + m[0][2] * c02;
    if (!(std::fabs(det) > 1e-9)) return false;
    const double id = 1.0 / det;
    o.r[0][0] = c00 * id;
    o.r[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) * id;
    o.r[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) * id;
    o.r[1][0] = c01 * id;
    o.r[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) * id;
    o.r[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) * id;
    o.r[2][0] = c02 * id;
    o.r[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) * id;
    o.r[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) * id;
    for (int k = 0; k < 3; ++k) o.t[k] = -(a.t[0] * o.r[0][k] + a.t[1] * o.r[1][k] + a.t[2] * o.r[2][k]);
    return true;
}
Aff aff_mul(const Aff& a, const Aff& b) {
    Aff o;
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k) o.r[i][k] = a.r[i][0] * b.r[0][k] + a.r[i][1] * b.r[1][k] + a.r[i][2] * b.r[2][k];
    for (int k = 0; k < 3; ++k) o.t[k] = a.t[0] * b.r[0][k] + a.t[1] * b.r[1][k] + a.t[2] * b.r[2][k] + b.t[k];
    return o;
}
void vec_by(const double v[3], const Aff& a, double o[3]) {
    for (int k = 0; k < 3; ++k) o[k] = v[0] * a.r[0][k] + v[1] * a.r[1][k] + v[2] * a.r[2][k];
}
void pt_by(const double v[3], const Aff& a, double o[3]) {
    vec_by(v, a, o);
    for (int k = 0; k < 3; ++k) o[k] += a.t[k];
}
double dot(const double* a, const double* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
void cross(const double* a, const double* b, double* o) {
    o[0] = a[1] * b[2] - a[2] * b[1];
    o[1] = a[2] * b[0] - a[0] * b[2];
    o[2] = a[0] * b[1] - a[1] * b[0];
}
bool norm(double* v) {
    const double l = std::sqrt(dot(v, v));
    if (!(l > 1e-9)) return false;
    for (int k = 0; k < 3; ++k) v[k] /= l;
    return true;
}

void qmul(const float* a, const float* b, float* o) {
    o[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    o[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    o[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    o[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
}
bool omega(const float* q0, const float* q1, double dt_ms, float* w) {
    if (dt_ms < 5.0) return false;
    const float c0[4] = {-q0[0], -q0[1], -q0[2], q0[3]};
    float d[4];
    qmul(c0, q1, d);
    if (d[3] < 0)
        for (float& x : d) x = -x;
    const float s = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    const float ang = 2.0f * std::atan2(s, d[3]);
    const float k = s > 1e-6f ? ang / s / static_cast<float>(dt_ms * 0.001) : 0.0f;
    for (int i = 0; i < 3; ++i) w[i] = d[i] * k;
    return std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]) < 40.0f;
}

struct Ori {
    float q[4];
    double ms;
};
struct Flick {
    Ori ori[3] = {};
    int n = 0;
    double last_call = -1.0;
    double ms = -1e12;
    double episode = -1e12;
    float peak = 0.0f;
    int sign = 0;
    double blocked_ms = -1e12;
    float recent = 0.0f;
    double recent_ms = -1e12;
    double last_up = -1.0;
};
std::atomic<int> g_miss_logs{0};
Flick g_fl[2];

struct Spin {
    bool on = false;
    int kind = 0, weapon = -1, john = -1;
    int dir = 1;
    double start_ms = 0.0, called_ms = -1.0;
    bool pressed = false;
    double press_ms = 0.0;
    bool trig_was = true;
    bool trig_hold = false;
    double flick_used = -1e12;
    int boosts = 0;
    double theta = 0.0, w = 0.0;
    double last_ms = 0.0;
    bool r0_ok = false;
    Aff R0{};
    bool prev_ok = false;
    Aff Dprev{};
    double o_prev[3] = {}, v_prev[3] = {}, acc_f[3] = {};
    int nv = 0;
    bool hang = false;
    double hang_ms = 0.0;
    double turn_acc = 0.0, turns = 0.0;
    int ticks = 0;
    float tick_amp = 0.0f;
    bool logged_bad = false;
    bool out = false;
    double out_start = 0.0, out_th0 = 0.0, out_th1 = 0.0;
    double axle_w[3] = {1.0, 0.0, 0.0};
    bool axle_ok = false;
};
Spin g_sp[2];
std::mutex g_mu;
std::atomic<bool> g_pose_on[2] = {};
std::atomic<int> g_kind_john[3] = {-1, -1, -1};
std::atomic<uint64_t> g_starts{0}, g_catch_grip{0}, g_catch_trig{0}, g_ends{0}, g_boosts{0}, g_taps{0}, g_places{0}, g_flicks{0};
JohnHand::Quat g_pose_q[2][JohnHand::kJointCount];

const char* kind_name(int k) { return k == 2 ? "second gun" : "gun in hand"; }
double wmax() { return static_cast<double>(g_max_turns.load(std::memory_order_relaxed)) * kTwoPi; }
float pan_of(int h) { return h ? 0.5f : -0.5f; }

void make_pose() {
    for (int side = 0; side < 2; ++side) {
        JohnHand::HandDeg d{};
        d.j[0].curl = 90.0f;
        JohnHand::JointQuats(side ? JohnHand::kRight : JohnHand::kLeft, d, g_pose_q[side]);
    }
}

void axle_of(int weapon, const Aff& R0, double o[3], double xa[3], double p[3], double c[3]) {
    p[0] = 0.0;
    p[1] = 0.005;
    p[2] = -0.02;
    c[0] = 0.0;
    c[1] = 0.035;
    c[2] = 0.0;
#if defined(JOHN_GRAB_HAS_FLYWHEEL)
    float pv[3], cm[3];
    if (JohnGrab::FlywheelPivot(holster::weapon_token(weapon), pv, cm))
        for (int k = 0; k < 3; ++k) p[k] = pv[k], c[k] = cm[k];
#else
    (void)weapon;
#endif
    pt_by(p, R0, o);
    for (int k = 0; k < 3; ++k) xa[k] = R0.r[0][k];
}

void stop(int h, const char* why, double now) {
    Spin& s = g_sp[h];
    if (!s.on) return;
    s.on = false;
    s.pressed = false;
    if (s.john >= 0 && s.john < 2) g_pose_on[s.john].store(false, std::memory_order_relaxed);
    if (s.kind >= 1 && s.kind <= 2 && !s.out) g_kind_john[s.kind].store(-1, std::memory_order_relaxed);
    s.flick_used = g_fl[h].episode;
    log::info("[flywheel] the %s's spin in the %s hand ended (%s): %.1f s, %.1f turns, %d boosts%s", kind_name(s.kind),
              h ? "right" : "left", why, (now - s.start_ms) / 1000.0, s.turns, s.boosts, s.hang ? ", hanging at the end" : "");
}

void start(int h, int kind, int weapon, int john, double up_since, int sign, double now) {
    Spin& s = g_sp[h];
    const Flick& f = g_fl[h];
    s = Spin{};
    s.on = true;
    s.kind = kind;
    s.weapon = weapon;
    s.john = john;
    s.dir = (g_reverse.load(std::memory_order_relaxed) ? -1 : 1) * (sign >= 0 ? 1 : -1);
    s.w = s.dir * wmax();
    s.start_ms = now;
    s.called_ms = now;
    s.flick_used = f.episode;
    s.trig_was = hands::get(h).trigger > 0.35f;
    if (john >= 0 && john < 2) g_pose_on[john].store(true, std::memory_order_relaxed);
    g_kind_john[kind].store(john, std::memory_order_relaxed);
    g_starts.fetch_add(1, std::memory_order_relaxed);
    audio::fx(audio::Fx::FlySpin, g_volume.load(std::memory_order_relaxed), pan_of(h));
    log::info("[flywheel] the %s (%s) spun on John's %s index finger: the flick %.1f rad/s %s, %.0f ms %s the grip's let-go; %.1f turns/s %s",
              kind_name(kind), holster::weapon_token(weapon), john ? "right" : "left", f.peak, sign > 0 ? "up" : "down", std::fabs(f.ms - up_since),
              f.ms >= up_since ? "after" : "before", g_max_turns.load(), s.dir > 0 ? "(the muzzle up and over)" : "(the muzzle down and under)");
}

void caught(int h, const char* by, double now) {
    Spin& s = g_sp[h];
    controllers::pulse(h, g_catch_amp.load(std::memory_order_relaxed), 30);
    audio::fx(audio::Fx::FlyCatch, g_volume.load(std::memory_order_relaxed), pan_of(h));
    (std::strcmp(by, "trigger") ? g_catch_grip : g_catch_trig).fetch_add(1, std::memory_order_relaxed);
    if (std::strcmp(by, "trigger")) {
        const int d = std::fabs(s.w) > 1.0 ? (s.w > 0.0 ? 1 : -1) : s.dir;
        s.out = true;
        s.out_start = now;
        s.out_th0 = s.theta;
        s.out_th1 = d > 0 ? std::ceil(s.theta / kTwoPi) * kTwoPi : std::floor(s.theta / kTwoPi) * kTwoPi;
    }
    char why[64];
    std::snprintf(why, sizeof(why), "caught by its %s at %.0f deg", by, std::fmod(std::fabs(s.theta) * 57.29578, 360.0));
    stop(h, why, now);
}

}

void init() {
    g_on = config::get_bool("Flywheel", "Enabled", true);
    g_max_turns = std::clamp(config::get_float("Flywheel", "MaxSpeed", 8.0f), 0.5f, 15.0f);
    g_spin_time = std::clamp(config::get_float("Flywheel", "SpinTime", 6.0f), 0.5f, 30.0f);
    g_flick_speed = std::clamp(config::get_float("Flywheel", "FlickSpeed", 8.0f), 2.0f, 30.0f);
    g_window_ms = std::clamp(config::get_float("Flywheel", "FlickWindowMs", 300.0f), 50.0f, 1000.0f);
    g_tap_ms = std::clamp(config::get_float("Flywheel", "TapMs", 200.0f), 60.0f, 600.0f);
    g_gravity = std::clamp(config::get_float("Flywheel", "Gravity", 12.0f), 0.0f, 120.0f);
    g_hang_gravity = std::clamp(config::get_float("Flywheel", "HangGravity", 40.0f), 0.0f, 120.0f);
    g_sway = std::clamp(config::get_float("Flywheel", "HandSway", 1.0f), 0.0f, 2.0f);
    g_tick_amp = std::clamp(config::get_float("Flywheel", "TickStrength", 0.25f), 0.0f, 1.0f);
    g_catch_amp = std::clamp(config::get_float("Flywheel", "CatchStrength", 0.6f), 0.0f, 1.0f);
    g_volume = std::clamp(config::get_float("Flywheel", "SoundVolume", 0.8f), 0.0f, 1.0f);
    g_reverse = config::get_bool("Flywheel", "ReverseDirection", false);
    g_ring_reload = config::get_bool("Flywheel", "RingReload", true);
    g_hit_on = config::get_bool("Flywheel", "HitBoost", true);
    g_hit_r = std::clamp(config::get_float("Flywheel", "HitRadius", 0.15f), 0.05f, 0.4f);
    audio::set_flywheel_fx_enabled(g_on.load());
    make_pose();
#if defined(JOHN_GRAB_HAS_FLYWHEEL)
    const char* pose = "the Blender kit's FlywheelHold";
#else
    const char* pose = "the index bent 90 deg, the rest flat (no kit pose yet)";
#endif
    log::info("[flywheel] %s: %.1f turns/s, run-down %.1f s, flick %.1f rad/s within %.0f ms of the let-go, tap %.0f ms, gravity %.0f "
              "(hanging %.0f), hand sway %.1f, a ring reloads it %s, the other hand's hit boosts it %s (within %.2f m); the hand: %s",
              g_on.load() ? "on" : "off", g_max_turns.load(), g_spin_time.load(), g_flick_speed.load(), g_window_ms.load(), g_tap_ms.load(),
              g_gravity.load(), g_hang_gravity.load(), g_sway.load(), g_ring_reload.load() ? "on" : "off", g_hit_on.load() ? "on" : "off",
              g_hit_r.load(), pose);
}

bool enabled() { return g_on.load(std::memory_order_relaxed); }
void set_enabled(bool on, bool save) {
    if (g_on.exchange(on) != on) log::info("[flywheel] %s", on ? "on" : "off");
    audio::set_flywheel_fx_enabled(on);
    if (save) config::set("Flywheel", "Enabled", on ? "1" : "0");
}
namespace {
void save_f(const char* key, float v) {
    char b[32];
    std::snprintf(b, sizeof(b), "%.2f", v);
    config::set("Flywheel", key, b);
}
}
float max_turns() { return g_max_turns.load(std::memory_order_relaxed); }
void set_max_turns(float v, bool save) {
    g_max_turns = std::clamp(std::isfinite(v) ? v : 8.0f, 0.5f, 15.0f);
    if (save) save_f("MaxSpeed", g_max_turns.load());
}
float spin_time() { return g_spin_time.load(std::memory_order_relaxed); }
void set_spin_time(float v, bool save) {
    g_spin_time = std::clamp(std::isfinite(v) ? v : 6.0f, 0.5f, 30.0f);
    if (save) save_f("SpinTime", g_spin_time.load());
}
float flick_speed() { return g_flick_speed.load(std::memory_order_relaxed); }
void set_flick_speed(float v, bool save) {
    g_flick_speed = std::clamp(std::isfinite(v) ? v : 8.0f, 2.0f, 30.0f);
    if (save) save_f("FlickSpeed", g_flick_speed.load());
}
bool ring_reload() { return g_on.load(std::memory_order_relaxed) && g_ring_reload.load(std::memory_order_relaxed); }
void set_ring_reload(bool on, bool save) {
    if (g_ring_reload.exchange(on) != on) log::info("[flywheel] a holster's ring reloads the spinning gun: %s", on ? "on" : "off");
    if (save) config::set("Flywheel", "RingReload", on ? "1" : "0");
}
bool hit_boost() { return g_on.load(std::memory_order_relaxed) && g_hit_on.load(std::memory_order_relaxed); }
void set_hit_boost(bool on, bool save) {
    if (g_hit_on.exchange(on) != on) log::info("[flywheel] the other hand's hit boosts the spinning gun: %s", on ? "on" : "off");
    if (save) config::set("Flywheel", "HitBoost", on ? "1" : "0");
}
float hit_radius() { return g_hit_r.load(std::memory_order_relaxed); }
bool hit(int h, const float r[3], const float v[3], float speed, int rounds_held, double now) {
    if (h < 0 || h > 1 || !hit_boost()) return false;
    std::lock_guard lk(g_mu);
    Spin& s = g_sp[h];
    if (!s.on || s.out) return false;
    int sign = 0;
    if (s.axle_ok) {
        const double c[3] = {static_cast<double>(r[1]) * v[2] - static_cast<double>(r[2]) * v[1], static_cast<double>(r[2]) * v[0] - static_cast<double>(r[0]) * v[2],
                             static_cast<double>(r[0]) * v[1] - static_cast<double>(r[1]) * v[0]};
        const double tq = c[0] * s.axle_w[0] + c[1] * s.axle_w[1] + c[2] * s.axle_w[2];
        const double rl = std::sqrt(static_cast<double>(r[0]) * r[0] + static_cast<double>(r[1]) * r[1] + static_cast<double>(r[2]) * r[2]);
        if (std::fabs(tq) > 0.25 * rl * speed) sign = tq > 0.0 ? 1 : -1;
    }
    const bool from_hang = s.hang;
    if (from_hang) {
        if (sign) s.dir = sign;
        s.hang = false;
    }
    s.w = s.dir * wmax();
    ++s.boosts;
    g_boosts.fetch_add(1, std::memory_order_relaxed);
    g_hits.fetch_add(1, std::memory_order_relaxed);
    audio::fx(audio::Fx::FlySpin, g_volume.load(std::memory_order_relaxed), pan_of(h));
    log::info("[flywheel] the other hand hit the spinning %s (%.1f m/s, %.2f m from the gun hand, its turn %s)%s: back to %.1f turns/s%s",
              kind_name(s.kind), speed, std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]), sign > 0 ? "+" : sign < 0 ? "-" : "none",
              from_hang ? " from hanging" : "", g_max_turns.load(), rounds_held > 0 ? ", the rounds in that hand go in" : "");
    (void)now;
    return true;
}
void hit_loaded(int rounds) {
    if (rounds > 0) g_hit_loads.fetch_add(1, std::memory_order_relaxed);
}
void ring_reloaded(int h, int rounds) {
    (void)h;
    if (rounds > 0) {
        g_ring_loads.fetch_add(1, std::memory_order_relaxed);
        g_ring_rounds.fetch_add(static_cast<uint64_t>(rounds), std::memory_order_relaxed);
    } else {
        g_ring_empty.fetch_add(1, std::memory_order_relaxed);
    }
}
float gravity() { return g_gravity.load(std::memory_order_relaxed); }
void set_gravity(float v, bool save) {
    g_gravity = std::clamp(std::isfinite(v) ? v : 12.0f, 0.0f, 120.0f);
    if (save) save_f("Gravity", g_gravity.load());
}

Hold hand_frame(int h, int kind, int weapon, int john, bool grip_down, double up_since, bool gun_ok, bool in_zone, double now) {
    if (h < 0 || h > 1) return Hold::None;
    Flick& f = g_fl[h];
    const hands::Hand hc = hands::get(h);
    bool have = false;
    float wv[3] = {};
    if (hc.valid) {
        if (f.last_call >= 0.0 && now - f.last_call > 100.0) f.n = 0;
        f.ori[f.n % 3] = {{hc.rot[0], hc.rot[1], hc.rot[2], hc.rot[3]}, now};
        ++f.n;
        if (f.n >= 3) have = omega(f.ori[(f.n - 3) % 3].q, f.ori[(f.n - 1) % 3].q, now - f.ori[(f.n - 3) % 3].ms, wv);
    } else {
        f.n = 0;
    }
    f.last_call = now;
    if (!gun_ok) f.blocked_ms = now;
    const float fs = g_flick_speed.load(std::memory_order_relaxed);
    if (have) {
        if (now - f.recent_ms > 400.0) f.recent = 0.0f;
        if (std::fabs(wv[0]) >= f.recent) f.recent = std::fabs(wv[0]), f.recent_ms = now;
    }
    if (have && std::fabs(wv[0]) >= fs) {
        if (now - f.ms > 150.0) {
            f.episode = now;
            f.peak = 0.0f;
            g_flicks.fetch_add(1, std::memory_order_relaxed);
        }
        if (std::fabs(wv[0]) > f.peak) {
            f.peak = std::fabs(wv[0]);
            f.sign = wv[0] > 0.0f ? 1 : -1;
        }
        f.ms = now;
    }
    std::lock_guard lk(g_mu);
    Spin& s = g_sp[h];
    const bool trig = hc.trigger > (s.trig_was ? 0.35f : 0.55f);
    const bool trig_press = trig && !s.trig_was;
    s.trig_was = trig;
    if (s.trig_hold) {
        if (trig && kind != 0 && !grip_down) return Hold::TriggerCaught;
        s.trig_hold = false;
        return Hold::None;
    }
    if (!s.on) {
        if (!g_on.load(std::memory_order_relaxed) || kind < 1 || kind > 2 || weapon < 0 || weapon > 7 || !gun_ok || in_zone || grip_down ||
            up_since < 0.0 || trig)
            return Hold::None;
        const double win = g_window_ms.load(std::memory_order_relaxed);
        if (f.episode > s.flick_used && f.episode > f.blocked_ms + 300.0 && f.ms >= up_since - win && f.ms <= now) {
            start(h, kind, weapon, john, up_since, f.sign, now);
            return Hold::Spinning;
        }
        if (up_since != f.last_up) {
            f.last_up = up_since;
            if (f.recent >= 0.5f * fs && f.recent < fs && now - f.recent_ms < 500.0 && g_miss_logs.fetch_add(1, std::memory_order_relaxed) < 40)
                log::info("[flywheel] the %s hand let go %.0f ms after a pitch of %.1f rad/s, under FlickSpeed %.1f: no spin", h ? "right" : "left",
                          now - f.recent_ms, f.recent, fs);
        }
        return Hold::None;
    }
    s.called_ms = now;
    if (kind != s.kind || weapon != s.weapon || !g_on.load(std::memory_order_relaxed)) {
        stop(h, kind != s.kind ? "no longer that gun's hand" : weapon != s.weapon ? "another weapon" : "turned off", now);
        return Hold::None;
    }
    if (!gun_ok) {
        stop(h, "Dead Eye, a duel, a reload or the gun opened", now);
        return Hold::None;
    }
    if (trig_press) {
        caught(h, "trigger", now);
        s.trig_hold = true;
        return Hold::TriggerCaught;
    }
    const double wm = wmax();
    if (grip_down && !s.pressed) {
        s.pressed = true;
        s.press_ms = now;
    }
    if (s.pressed && grip_down && now - s.press_ms >= g_tap_ms.load(std::memory_order_relaxed)) {
        caught(h, "grip", now);
        return Hold::None;
    }
    if (s.pressed && !grip_down) {
        s.pressed = false;
        g_taps.fetch_add(1, std::memory_order_relaxed);
        char why[64];
        std::snprintf(why, sizeof(why), "a grip tap (%.0f ms): holstered", now - s.press_ms);
        stop(h, why, now);
        return Hold::Holster;
    }
    if (f.episode > s.flick_used && f.ms > s.start_ms + 100.0) {
        s.flick_used = f.episode;
        if (s.hang) {
            s.dir = (g_reverse.load(std::memory_order_relaxed) ? -1 : 1) * (f.sign >= 0 ? 1 : -1);
            s.hang = false;
        }
        s.w = s.dir * wm;
        ++s.boosts;
        g_boosts.fetch_add(1, std::memory_order_relaxed);
        audio::fx(audio::Fx::FlySpin, g_volume.load(std::memory_order_relaxed), pan_of(h));
        log::info("[flywheel] a flick (%.1f rad/s): back to %.1f turns/s", f.peak, g_max_turns.load());
    }
    return Hold::Spinning;
}

void frame(double now) {
    int ticks[2] = {0, 0};
    float amp[2] = {0.0f, 0.0f};
    {
        std::lock_guard lk(g_mu);
        for (int h = 0; h < 2; ++h) {
            Spin& s = g_sp[h];
            if (s.on && now - s.called_ms > 60.0) stop(h, "its gun no longer kept in the hand", now);
            if (s.out && now - s.out_start > kOutMs + 150.0) {
                s.out = false;
                int was = s.john;
                if (s.kind >= 1 && s.kind <= 2) g_kind_john[s.kind].compare_exchange_strong(was, -1);
            }
            if (!s.on) {
                s.ticks = 0;
                continue;
            }
            ticks[h] = s.ticks;
            amp[h] = s.tick_amp;
            s.ticks = 0;
        }
    }
    for (int h = 0; h < 2; ++h)
        if (ticks[h] > 0 && amp[h] > 0.01f) controllers::pulse(h, amp[h], 12);
}

int john_of(int kind) { return kind >= 1 && kind <= 2 ? g_kind_john[kind].load(std::memory_order_relaxed) : -1; }

bool place(int kind, const float D_in[16], float m[16]) {
    if (kind < 1 || kind > 2) return false;
    const double now = log::now_ms();
    std::lock_guard lk(g_mu);
    Spin* sp = nullptr;
    int hh = -1;
    for (int h = 0; h < 2; ++h)
        if ((g_sp[h].on || g_sp[h].out) && g_sp[h].kind == kind) sp = &g_sp[h], hh = h;
    if (!sp) return false;
    Spin& s = *sp;
    if (s.out && now - s.out_start >= kOutMs) {
        s.out = false;
        int was = s.john;
        g_kind_john[kind].compare_exchange_strong(was, -1);
        return false;
    }
    const Aff D = aff_of(D_in);
    Aff Di;
    if (!aff_inv(D, Di)) return false;
    if (!s.r0_ok) {
        const Aff R = aff_mul(aff_of(m), Di);
        double x[3] = {R.r[0][0], R.r[0][1], R.r[0][2]}, y[3] = {R.r[1][0], R.r[1][1], R.r[1][2]}, z[3] = {R.r[2][0], R.r[2][1], R.r[2][2]}, c[3];
        cross(x, y, c);
        if (!(dot(c, z) > 0.5) || !(R.t[0] * R.t[0] + R.t[1] * R.t[1] + R.t[2] * R.t[2] < 1.0)) {
            if (!s.logged_bad) log::warn("[flywheel] the %s's grip in the wrist is no rigid frame near the hand: not spun", kind_name(kind));
            s.logged_bad = true;
            return false;
        }
        s.R0 = R;
        s.r0_ok = true;
    }
    double o[3], xa[3], p[3], cm[3];
    axle_of(s.weapon, s.R0, o, xa, p, cm);
    double xb[3] = {xa[0], xa[1], xa[2]};
    if (!norm(xb)) return false;
    const double rx[3] = {s.R0.r[0][0], s.R0.r[0][1], s.R0.r[0][2]};
    if (dot(rx, xb) < 0.0)
        for (double& v : xb) v = -v;
    double yb[3] = {s.R0.r[1][0], s.R0.r[1][1], s.R0.r[1][2]};
    const double yd = dot(yb, xb);
    for (int k = 0; k < 3; ++k) yb[k] -= yd * xb[k];
    if (!norm(yb)) return false;
    double zb[3];
    cross(xb, yb, zb);
    double aw[3], ow[3];
    vec_by(xb, D, aw);
    if (!norm(aw)) return false;
    for (int k = 0; k < 3; ++k) s.axle_w[k] = aw[k];
    s.axle_ok = true;
    pt_by(o, D, ow);
    double dt = !s.out && s.last_ms > 0.0 ? (now - s.last_ms) * 0.001 : 0.0;
    s.last_ms = now;
    if (!(dt >= 0.0)) dt = 0.0;
    if (dt > 0.05) dt = 0.05;
    double wh = 0.0;
    if (s.prev_ok && dt > 1e-4) {
        double up[3], un[3], cr[3];
        vec_by(yb, s.Dprev, up);
        vec_by(yb, D, un);
        const double a1 = dot(up, aw), a2 = dot(un, aw);
        for (int k = 0; k < 3; ++k) up[k] -= a1 * aw[k], un[k] -= a2 * aw[k];
        cross(up, un, cr);
        const double ang = std::atan2(dot(cr, aw), dot(up, un));
        wh = ang / dt;
        if (!std::isfinite(wh) || std::fabs(wh) > 60.0) wh = 0.0;
    }
    if (dt > 1e-4) {
        if (s.nv >= 1) {
            double v[3];
            for (int k = 0; k < 3; ++k) v[k] = (ow[k] - s.o_prev[k]) / dt;
            if (s.nv >= 2) {
                const double kf = std::min(1.0, dt / 0.08);
                for (int k = 0; k < 3; ++k) s.acc_f[k] += ((v[k] - s.v_prev[k]) / dt - s.acc_f[k]) * kf;
                const double al = std::sqrt(dot(s.acc_f, s.acc_f));
                if (!std::isfinite(al)) std::memset(s.acc_f, 0, sizeof(s.acc_f));
                else if (al > 30.0)
                    for (double& a : s.acc_f) a *= 30.0 / al;
            }
            std::memcpy(s.v_prev, v, sizeof(v));
        }
        std::memcpy(s.o_prev, ow, sizeof(ow));
        s.nv = std::min(s.nv + 1, 3);
    }
    const double sway = g_sway.load(std::memory_order_relaxed);
    double ge[3] = {-sway * s.acc_f[0], -kG - sway * s.acc_f[1], -sway * s.acc_f[2]};
    for (double& g : ge) g /= kG;
    const double wm = wmax();
    const double st = g_spin_time.load(std::memory_order_relaxed);
    const double mu = kViscous * wm / (std::exp(kViscous * st) - 1.0);
    const double g0 = g_gravity.load(std::memory_order_relaxed), gh = g_hang_gravity.load(std::memory_order_relaxed);
    const double ramp = s.hang ? std::min(1.0, (now - s.hang_ms) / kHangRampMs) : 0.0;
    const double G = g0 + (gh - g0) * ramp;
    const double kv = kViscous + (kHangViscous - kViscous) * ramp;
    const double dc[3] = {cm[0] - p[0], cm[1] - p[1], cm[2] - p[2]};
    const int n = dt > 0.0 ? std::max(1, static_cast<int>(std::ceil(dt / 0.004))) : 0;
    const double hstep = n ? dt / n : 0.0;
    for (int i = 0; i < n; ++i) {
        const double c = std::cos(s.theta), sn = std::sin(s.theta);
        double r[3], rw[3], tq[3];
        for (int k = 0; k < 3; ++k) r[k] = dc[0] * xb[k] + dc[1] * (c * yb[k] + sn * zb[k]) + dc[2] * (-sn * yb[k] + c * zb[k]);
        vec_by(r, D, rw);
        const double ra = dot(rw, aw);
        for (int k = 0; k < 3; ++k) rw[k] -= ra * aw[k];
        double ag = 0.0;
        if (norm(rw)) {
            cross(rw, ge, tq);
            ag = G * dot(tq, aw);
        }
        const double wr = s.w - wh;
        const double af = -mu * std::clamp(wr / kStickRate, -1.0, 1.0) - kv * wr;
        s.w += (ag + af) * hstep;
        s.w = std::clamp(s.w, -2.5 * wm, 2.5 * wm);
        const double dth = (s.w - wh) * hstep;
        s.theta += dth;
        if (!s.hang) {
            s.turn_acc += std::fabs(dth);
            s.turns += std::fabs(dth) / kTwoPi;
        }
    }
    if (s.theta > kPi || s.theta < -kPi) s.theta = std::remainder(s.theta, kTwoPi);
    const double wr = s.w - wh;
    if (!s.hang && n && wr * s.dir < -1.0) {
        s.hang = true;
        s.hang_ms = now;
        log::info("[flywheel] the %s no longer goes over the top after %.1f s (%.1f turns): it hangs and swings on the finger", kind_name(s.kind),
                  (now - s.start_ms) / 1000.0, s.turns);
    }
    if (s.turn_acc >= kTwoPi) {
        s.turn_acc = std::fmod(s.turn_acc, kTwoPi);
        ++s.ticks;
        s.tick_amp = g_tick_amp.load(std::memory_order_relaxed) * static_cast<float>(std::min(1.0, std::fabs(wr) / wm));
    }
    double theta_draw = s.theta;
    if (s.out) {
        const double t = std::clamp((now - s.out_start) / kOutMs, 0.0, 1.0);
        theta_draw = s.out_th0 + (s.out_th1 - s.out_th0) * (1.0 - (1.0 - t) * (1.0 - t));
    }
    const double c = std::cos(theta_draw), sn = std::sin(theta_draw);
    double X[3], Y[3], Z[3], O[3];
    for (int k = 0; k < 3; ++k) {
        X[k] = xb[k];
        Y[k] = c * yb[k] + sn * zb[k];
        Z[k] = -sn * yb[k] + c * zb[k];
        O[k] = o[k] - (p[0] * X[k] + p[1] * Y[k] + p[2] * Z[k]);
    }
    double Xw[3], Yw[3], Zw[3], Ow[3];
    vec_by(X, D, Xw);
    vec_by(Y, D, Yw);
    vec_by(Z, D, Zw);
    pt_by(O, D, Ow);
    for (int k = 0; k < 3; ++k) {
        m[k] = static_cast<float>(Xw[k]);
        m[4 + k] = static_cast<float>(Yw[k]);
        m[8 + k] = static_cast<float>(Zw[k]);
        m[12 + k] = static_cast<float>(Ow[k]);
    }
    s.Dprev = D;
    s.prev_ok = true;
    if (g_places.fetch_add(1, std::memory_order_relaxed) < 3)
        log::info("[flywheel] placed: the %s spun in the %s hand's grip, the pivot at (%.2f %.2f %.2f) world, %.0f deg", kind_name(kind),
                  hh ? "right" : "left", ow[0], ow[1], ow[2], s.theta * 57.29578);
    return true;
}

bool hand_pose(int j, JohnHand::Quat out[JohnHand::kJointCount], uint32_t* skip_kit) {
    if (j < 0 || j > 1 || !g_pose_on[j].load(std::memory_order_relaxed)) return false;
#if defined(JOHN_GRAB_HAS_FLYWHEEL)
    float ax[12];
    JohnGrab::FlywheelHold(j ? JohnHand::kRight : JohnHand::kLeft, out, ax);
#else
    std::memcpy(out, g_pose_q[j], sizeof(g_pose_q[j]));
#endif
    if (skip_kit) *skip_kit = 0x7u;
    return true;
}

std::string status() {
    char b[512];
    std::snprintf(b, sizeof(b), "flywheel %s: spins %llu, caught by the grip %llu / the trigger %llu, boosts %llu, holstered by a tap %llu, "
                  "flicks %llu, placements %llu, ring reloads %llu (%llu rounds; %llu with nothing to load, RingReload %s), the other hand's hits "
                  "%llu (%llu loaded it, HitBoost %s); now: left %s, right %s",
                  g_on.load() ? "on" : "off", static_cast<unsigned long long>(g_starts.load()), static_cast<unsigned long long>(g_catch_grip.load()),
                  static_cast<unsigned long long>(g_catch_trig.load()), static_cast<unsigned long long>(g_boosts.load()),
                  static_cast<unsigned long long>(g_taps.load()), static_cast<unsigned long long>(g_flicks.load()),
                  static_cast<unsigned long long>(g_places.load()), static_cast<unsigned long long>(g_ring_loads.load()),
                  static_cast<unsigned long long>(g_ring_rounds.load()), static_cast<unsigned long long>(g_ring_empty.load()),
                  g_ring_reload.load() ? "on" : "off", static_cast<unsigned long long>(g_hits.load()), static_cast<unsigned long long>(g_hit_loads.load()),
                  g_hit_on.load() ? "on" : "off", g_sp[0].on ? "spinning" : "-", g_sp[1].on ? "spinning" : "-");
    return b;
}

}
