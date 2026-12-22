#include "core/knife_fight.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "core/api.h"
#include "core/audio.h"
#include "core/camera_lever.h"
#include "core/climb.h"
#include "core/config.h"
#include "core/controllers.h"
#include "core/fps_move.h"
#include "core/hands.h"
#include "core/holster.h"
#include "core/log.h"
#include "core/strike.h"

namespace rdrvr::knife_fight {
namespace {
using knife_motion::Move;

std::atomic<bool> g_on{true}, g_blade_hits{true}, g_down{false}, g_held{false}, g_trigger{false};
std::atomic<float> g_angle{0.0f};
std::atomic<double> g_taken_ms{-1e12};
bool g_flip = true, g_home = true;
float g_dash = 1.0f, g_dash_thrust = 2.0f, g_dash_speed = 8.0f, g_dash_wait = 1.0f, g_dash_safe = 0.5f;
float g_swing_at = 3.0f, g_thrust_at = 1.5f, g_volume = 1.0f, g_draw_volume = 0.3f;
constexpr double kTapMs = 250.0, kTurnMs = 160.0, kFreshMs = 250.0, kMeantMs = 450.0, kHeardMs = 350.0;
constexpr float kReach = 0.55f;
constexpr float kAhead = 0.64f;
constexpr float kPi = 3.14159265f;

knife_motion::Trigger s_trig;
int s_ctrl = -1;
double s_last_held = -1e12, s_last_frame = -1e12, s_fresh_from = -1e12, s_heard = -1e12, s_pull_from = -1e12, s_dashed = -1e12, s_hit = -1e12;
Move s_meant = Move::None;
double s_meant_ms = -1e12;
float s_meant_v[3] = {}, s_meant_peak = 0.0f;
unsigned s_serial = 0;
double s_dash_until = -1e12;
uint32_t s_to = 0;
float s_way[3] = {};
uint64_t s_probe = 0;
unsigned n_flips = 0, n_swings = 0, n_thrusts = 0, n_dashes = 0, n_homed = 0, n_edges = 0;

void sound(audio::Fx f, float k, int ctrl) {
    if (g_volume * k > 0.0f) audio::fx(f, std::min(1.0f, g_volume * k), ctrl ? 0.35f : -0.35f);
}
void quat_rows_y(const float q[4], float* face_y, float* up_end_y) {
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    *face_y = 1.0f - 2.0f * (x * x + z * z);
    *up_end_y = -(2.0f * (y * z - w * x));
}
uint64_t f32bits(float f) {
    uint32_t u = 0;
    std::memcpy(&u, &f, 4);
    return u;
}
uint64_t pack2(float a, float b) { return f32bits(a) | (f32bits(b) << 32); }
void end_dash(double now, const char* why) {
    if (now < s_dash_until) {
        fps_move::dash_end();
        log::info("[knife] the dash ends: %s", why);
    }
    s_dash_until = -1e12;
    s_to = 0;
    if (s_probe) api::cancel_op(s_probe), s_probe = 0;
}
void look_down(const RdrvrActorState& st) {
    const float x = st.pos[0] + s_way[0] * 0.7f, z = st.pos[2] + s_way[2] * 0.7f, y = st.pos[1];
    const uint64_t a[7] = {0, pack2(x, y + 0.9f), f32bits(z), pack2(x, y - 1.0f), f32bits(z), static_cast<uint64_t>(static_cast<uint32_t>(st.actor)), 0};
    s_probe = api::queue_native(0x720F2CA7u, a, 7, 1);
}
void run_dash(const RdrvrActorState& st, double now) {
    if (now >= s_dash_until) {
        if (s_dash_until > 0.0) end_dash(now, "");
        return;
    }
    if (s_probe) {
        RdrvrNativeResult r{};
        if (api::wait_native(s_probe, &r, 0)) {
            s_probe = 0;
            if (!(r.value & 0xff)) {
                ++n_edges;
                end_dash(now, "no ground ahead");
                return;
            }
        }
    }
    if (!s_probe) look_down(st);
    float d = 0.0f;
    if (s_to && strike::person_distance(s_to, st.pos, &d) && d < kReach) end_dash(now, "near enough");
}
const char* not_free(bool blocked, double now) {
    if (blocked) return "riding, a menu or Dead Eye";
    if (holster::game_gate() & 3) return "the game holds his controls";
    if (climb::holding() || fps_move::climbing(now)) return "he climbs";
    if (fps_move::player_in_air() || fps_move::hop_busy()) return "he is in the air";
    if (!fps_move::hooked()) return "FpsMove is off";
    return nullptr;
}
void go(const RdrvrActorState& st, const float look[3], Move m, const knife_motion::Out& o, bool blocked, double now) {
    const bool thrust = m == Move::Thrust;
    const float far_ = thrust ? g_dash_thrust : g_dash;
    if (!(far_ > 0.0f) || now - s_dashed < g_dash_wait * 1000.0) return;
    const char* what = thrust ? "thrust" : "slash";
    if (const char* why = not_free(blocked, now)) {
        log::info("[knife] a %s with the trigger held, no dash: %s", what, why);
        return;
    }
    s_way[0] = look[0], s_way[1] = 0.0f, s_way[2] = look[2];
    float len = far_, d = 0.0f;
    uint32_t obj = 0;
    if (g_home && strike::person_ahead(look, st.pos, far_ + kReach + 1.2f, kAhead, 0.8f, &obj, &d, s_way)) {
        len = std::clamp(d - kReach, 0.0f, far_);
        ++n_homed;
    }
    s_dashed = now;
    s_trig.used();
    const float ms = 1000.0f * len / g_dash_speed;
    fps_move::shield(now + ms + g_dash_safe * 1000.0);
    log::info("[knife] a %s (hand %.1f m/s, point %.1f, along the blade %.2f): the dash %.2f m %s", what, o.hand, o.point, o.along, len,
              obj ? "toward a person" : "ahead, nobody near");
    if (len < 0.10f) return;
    s_to = obj;
    s_dash_until = now + ms;
    ++n_dashes;
    fps_move::dash(s_way[0] * g_dash_speed, s_way[2] * g_dash_speed, ms, now);
    if (!s_probe) look_down(st);
}
}

void init() {
    auto f = [](const char* k, float def, float lo, float hi) {
        const float v = config::get_float("Knife", k, def);
        return std::isfinite(v) ? std::clamp(v, lo, hi) : def;
    };
    g_on = config::get_bool("Knife", "KnifeFight", true);
    g_blade_hits = config::get_bool("Gestures", "KnifeBladeHits", true);
    g_flip = config::get_bool("Knife", "Flip", true);
    g_home = config::get_bool("Knife", "DashHome", true);
    g_dash = f("Dash", 1.0f, 0.0f, 5.0f);
    g_dash_thrust = f("DashThrust", 2.0f, 0.0f, 5.0f);
    g_dash_speed = f("DashSpeed", 8.0f, 1.0f, 20.0f);
    g_dash_wait = f("DashWait", 1.0f, 0.0f, 30.0f);
    g_dash_safe = f("DashSafe", 0.5f, 0.0f, 10.0f);
    g_swing_at = f("SwingAt", 3.0f, 0.5f, 20.0f);
    g_thrust_at = f("ThrustAt", 1.5f, 0.3f, 10.0f);
    g_volume = f("SoundVolume", 0.8f, 0.0f, 1.0f);
    g_draw_volume = f("DrawVolume", 0.3f, 0.0f, 1.0f);
    audio::set_knife_fx_enabled(g_on && g_volume > 0.0f);
    log::info("[knife] KnifeFight %d: turned over by a trigger tap %d, dashes %.1f / %.1f m at %.1f m/s, %.1f s apart, unhurt %.1f s after; swing %.1f, "
              "thrust %.1f m/s",
              g_on.load() ? 1 : 0, g_flip ? 1 : 0, g_dash, g_dash_thrust, g_dash_speed, g_dash_wait, g_dash_safe, g_swing_at, g_thrust_at);
}
bool enabled() { return g_on.load(std::memory_order_relaxed); }
bool owns_trigger() { return enabled() && g_blade_hits.load(std::memory_order_relaxed); }
bool in_hand() { return enabled() && g_held.load(std::memory_order_relaxed); }
bool turning(double now) { return enabled() && now - s_fresh_from < kFreshMs; }

void taken(int ctrl) {
    if (!enabled() || ctrl < 0 || ctrl > 1) return;
    const hands::Hand h = hands::get(ctrl);
    float face = 1.0f, up = 0.0f;
    if (h.grip_valid) quat_rows_y(h.grip_rot, &face, &up);
    const bool down = h.grip_valid && knife_motion::comes_point_down(up, face);
    g_down.store(down, std::memory_order_relaxed);
    g_angle.store(down ? kPi : 0.0f, std::memory_order_relaxed);
    g_taken_ms.store(log::now_ms(), std::memory_order_relaxed);
    s_trig.taken();
    sound(audio::Fx::KnifeDraw, g_draw_volume, ctrl);
    log::info("[knife] drawn by the %s hand, point %s (the controller's upper end %.2f up, its face %.2f)", ctrl ? "right" : "left", down ? "down" : "up", up, face);
}
void turn(float* x, float* y) {
    const float a = g_angle.load(std::memory_order_relaxed);
    if (a == 0.0f || !enabled()) return;
    const float c = std::cos(a), s = std::sin(a);
    for (int k = 0; k < 3; ++k) {
        const float px = x[k], py = y[k];
        x[k] = c * px + s * py;
        y[k] = c * py - s * px;
    }
}

void frame(const Frame* f, const RdrvrActorState* st, double now) {
    if (!enabled()) return;
    if (!f || !st || !st->actor) {
        if (s_ctrl >= 0) end_dash(now, "the knife is put away");
        s_ctrl = -1;
        g_held.store(false, std::memory_order_relaxed);
        g_trigger.store(false, std::memory_order_relaxed);
        return;
    }
    const hands::Hand h = hands::get(f->ctrl);
    if (s_ctrl != f->ctrl) {
        if (now - g_taken_ms.load(std::memory_order_relaxed) > 3000.0 && now - s_last_held > 1000.0) {
            g_down.store(false, std::memory_order_relaxed);
            g_angle.store(0.0f, std::memory_order_relaxed);
        }
        s_ctrl = f->ctrl;
        s_trig.taken();
        s_fresh_from = now;
        g_held.store(true, std::memory_order_relaxed);
    }
    s_last_held = now;
    if (s_trig.counts && std::fabs(hands::get(1).stick[1]) > 0.5f) s_trig.used();
    if (s_trig.step(h.trigger, now, kTapMs) && g_flip && !f->blocked) {
        g_down.store(!g_down.load(std::memory_order_relaxed), std::memory_order_relaxed);
        s_fresh_from = now;
        ++n_flips;
        sound(audio::Fx::KnifeFlip, 1.0f, f->ctrl);
        controllers::pulse(f->ctrl, 0.3f, 20);
        log::info("[knife] turned over: point %s", g_down.load() ? "down" : "up");
    }
    g_trigger.store(s_trig.down, std::memory_order_relaxed);
    {
        const float to = g_down.load(std::memory_order_relaxed) ? kPi : 0.0f, was = g_angle.load(std::memory_order_relaxed);
        const float step = kPi * static_cast<float>(std::clamp(now - s_last_frame, 1.0, 100.0) / kTurnMs);
        if (was != to) g_angle.store(std::fabs(to - was) <= step ? to : was + (to > was ? step : -step), std::memory_order_relaxed);
    }
    s_last_frame = now;
    run_dash(*st, now);
    if (!f->measured || now - s_fresh_from < kFreshMs) return;

    float look[3];
    if (!camera_lever::head_forward(look)) return;
    const float ll = std::sqrt(look[0] * look[0] + look[2] * look[2]);
    if (!(ll > 1e-3f)) return;
    look[0] /= ll, look[1] = 0.0f, look[2] /= ll;
    knife_motion::In in{};
    float bl = 0.0f;
    for (int k = 0; k < 3; ++k) in.blade[k] = f->tip[k] - f->hilt[k], bl += in.blade[k] * in.blade[k];
    bl = std::sqrt(bl);
    if (!(bl > 0.02f)) return;
    for (int k = 0; k < 3; ++k) {
        in.blade[k] /= bl;
        in.hand[k] = f->hand_v[k];
        in.point[k] = f->hand_v[k] + (f->tip_v[k] - f->hand_v[k]) * knife_motion::kPoint / bl;
        in.look[k] = look[k];
        in.from_head[k] = f->hilt[k] - f->head[k] - f->hand_v[k] * knife_motion::kSpanMs / 1000.0f;
    }
    in.right = f->ctrl == 1;
    in.swing_at = g_swing_at;
    in.thrust_at = g_thrust_at;
    const knife_motion::Out o = knife_motion::classify(in);
    const double since = now - s_pull_from;
    if (since > 300.0 && since < 1500.0 && o.hand >= knife_motion::kHand && o.along < -0.6f) {
        s_pull_from = -1e12;
        sound(audio::Fx::KnifePull, 1.0f, f->ctrl);
    }
    if (o.kind == Move::None || f->blocked) return;
    const bool going = now - s_meant_ms < kMeantMs;
    if (!(o.kind == Move::Swing && going && s_meant == Move::Thrust)) {
        if (!going || s_meant != o.kind) {
            ++s_serial;
            s_meant_peak = 0.0f;
            o.kind == Move::Thrust ? ++n_thrusts : ++n_swings;
        }
        s_meant = o.kind;
        s_meant_ms = now;
        if (o.point > s_meant_peak) s_meant_peak = o.point, std::memcpy(s_meant_v, f->tip_v, sizeof(s_meant_v));
    }
    if (now - s_heard >= kHeardMs) {
        s_heard = now;
        if (s_meant == Move::Thrust) s_pull_from = now;
        if (now - s_hit > kMeantMs) sound(s_meant == Move::Thrust ? audio::Fx::KnifeThrust : audio::Fx::KnifeSwing, 1.0f, f->ctrl);
    }
    if (s_trig.down) go(*st, look, s_meant, o, f->blocked, now);
}
Move meant(double now, float vel[3], unsigned* serial) {
    if (!enabled() || s_ctrl < 0 || now - s_meant_ms > kMeantMs) return Move::None;
    std::memcpy(vel, s_meant_v, sizeof(s_meant_v));
    *serial = s_serial;
    return s_meant;
}
void hit(bool thrust, double now) {
    if (!enabled()) return;
    s_hit = now;
    if (!thrust) sound(audio::Fx::KnifeHit, 1.0f, s_ctrl);
}
std::string status() {
    char b[260];
    std::snprintf(b, sizeof(b), "knife fight %d: in hand %d (controller %d), point %s, trigger %d; turned over %u, slashes %u, thrusts %u, dashes %u (toward a person %u, "
                  "stopped at an edge %u)",
                  g_on.load() ? 1 : 0, g_held.load() ? 1 : 0, s_ctrl, g_down.load() ? "down" : "up", g_trigger.load() ? 1 : 0, n_flips, n_swings, n_thrusts, n_dashes,
                  n_homed, n_edges);
    return b;
}
}
