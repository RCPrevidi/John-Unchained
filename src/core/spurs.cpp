#include "core/spurs.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <sstream>
#include <string>

#include "core/api.h"
#include "core/audio.h"
#include "core/config.h"
#include "core/d3d_hooks.h"
#include "core/fps_move.h"
#include "core/log.h"

namespace rdrvr::spurs {
namespace {

std::atomic<bool> g_on{true}, g_walk_on{true}, g_snap_on{true};
std::atomic<float> g_walk_vol{0.045f}, g_run_vol{0.0825f}, g_run_speed{4.0f}, g_crouch{0.6f}, g_kick_vol{0.7f}, g_tap_vol{0.8f};
std::atomic<float> g_snap_vol{0.7f}, g_min_speed{0.6f}, g_rate0{0.95f}, g_rate_per{0.5f}, g_tap_gap{45.0f}, g_sprint_rate{1.5f};
std::atomic<uint64_t> g_steps{0}, g_kicks{0}, g_taps{0}, g_snaps{0};
std::atomic<float> g_speed_show{0.0f};

struct Later {
    double due;
    float gain, pan;
};
std::mutex g_mu;
Later g_later[8];
int g_later_n = 0;

bool g_have = false;
float g_pos[3] = {};
double g_last_ms = 0.0;
float g_speed = 0.0f;
float g_phase = 0.5f;
int g_foot = 0;

void later(double due, float gain, float pan) {
    std::lock_guard lk(g_mu);
    if (g_later_n < 8) g_later[g_later_n++] = {due, gain, pan};
}

void step_jingle(uint32_t flags) {
    const float rs = std::max(0.5f, g_run_speed.load(std::memory_order_relaxed));
    const float t = std::clamp((g_speed - 1.4f) / std::max(0.1f, rs - 1.4f), 0.0f, 1.0f);
    float gain = g_walk_vol.load(std::memory_order_relaxed) + t * (g_run_vol.load(std::memory_order_relaxed) - g_walk_vol.load(std::memory_order_relaxed));
    if (flags & RDRVR_ACTOR_CROUCHING) gain *= g_crouch.load(std::memory_order_relaxed);
    g_foot ^= 1;
    audio::var(audio::Var::Spur, gain, g_foot ? 0.12f : -0.12f);
    g_steps.fetch_add(1, std::memory_order_relaxed);
}

void frame() {
    const double now = log::now_ms();
    {
        std::lock_guard lk(g_mu);
        for (int i = 0; i < g_later_n;) {
            if (g_later[i].due <= now) {
                audio::var(audio::Var::Spur, g_later[i].gain, g_later[i].pan);
                g_later[i] = g_later[--g_later_n];
            } else {
                ++i;
            }
        }
    }
    RdrvrActorState st{};
    const bool ok = api::actor_state(&st) && st.actor;
    const bool foot = ok && !(st.flags & (RDRVR_ACTOR_MOUNTED | RDRVR_ACTOR_DRIVING | RDRVR_ACTOR_PASSENGER | RDRVR_ACTOR_VEHICLE));
    if (!ok || !g_have) {
        g_have = ok;
        if (ok) std::copy(st.pos, st.pos + 3, g_pos);
        g_last_ms = now;
        g_speed = 0.0f;
        return;
    }
    const double dt = (now - g_last_ms) * 0.001;
    g_last_ms = now;
    const float dx = st.pos[0] - g_pos[0], dz = st.pos[2] - g_pos[2];
    std::copy(st.pos, st.pos + 3, g_pos);
    if (dt <= 0.0 || dt > 0.25) return;
    float v = static_cast<float>(std::sqrt(dx * dx + dz * dz) / dt);
    if (v > 12.0f) v = 0.0f;
    g_speed += (v - g_speed) * static_cast<float>(std::min(1.0, dt / 0.15));
    g_speed_show.store(g_speed, std::memory_order_relaxed);
    if (!foot || !g_on.load(std::memory_order_relaxed) || !g_walk_on.load(std::memory_order_relaxed) ||
        g_speed < g_min_speed.load(std::memory_order_relaxed)) {
        g_phase = 0.5f;
        return;
    }
    const float base = g_rate0.load(std::memory_order_relaxed) + g_rate_per.load(std::memory_order_relaxed) * g_speed;
    const bool sprint = fps_move::sprinting();
    const float sr = sprint ? g_sprint_rate.load(std::memory_order_relaxed) : 1.0f;
    const float rate = std::clamp(base * sr, 1.4f, 3.2f * sr);
    g_phase += rate * static_cast<float>(dt);
    if (g_phase >= 1.0f) {
        g_phase -= std::floor(g_phase);
        step_jingle(st.flags);
    }
}

}

void kick(bool stomp) {
    if (!g_on.load(std::memory_order_relaxed)) return;
    audio::var(audio::Var::Spur, g_kick_vol.load(std::memory_order_relaxed) * (stomp ? 0.8f : 1.0f), 0.0f);
    g_kicks.fetch_add(1, std::memory_order_relaxed);
}

void spur_tap() {
    if (!g_on.load(std::memory_order_relaxed)) return;
    const float g = g_tap_vol.load(std::memory_order_relaxed);
    audio::var(audio::Var::Spur, g, -0.25f);
    later(log::now_ms() + g_tap_gap.load(std::memory_order_relaxed), g * 0.9f, 0.25f);
    if (g_taps.fetch_add(1, std::memory_order_relaxed) < 20) log::info("[spurs] a spur tap: both heels' jingles");
}

void reins_snap(int hand) {
    if (!g_snap_on.load(std::memory_order_relaxed)) return;
    audio::var(audio::Var::Reins, g_snap_vol.load(std::memory_order_relaxed), hand ? 0.35f : -0.35f);
    if (g_snaps.fetch_add(1, std::memory_order_relaxed) < 20) log::info("[spurs] the reins' snap (the %s hand's flick)", hand ? "right" : "left");
}

void init() {
    g_on = config::get_bool("Spurs", "Enabled", true);
    g_walk_on = config::get_bool("Spurs", "Walk", true);
    g_snap_on = config::get_bool("Spurs", "ReinsSnap", true);
    g_walk_vol = std::clamp(config::get_float("Spurs", "WalkVolume", 0.045f), 0.0f, 1.0f);
    g_run_vol = std::clamp(config::get_float("Spurs", "RunVolume", 0.0825f), 0.0f, 1.0f);
    g_sprint_rate = std::clamp(config::get_float("Spurs", "SprintRate", 1.5f), 1.0f, 2.5f);
    g_run_speed = std::clamp(config::get_float("Spurs", "RunSpeed", 4.0f), 1.5f, 10.0f);
    g_crouch = std::clamp(config::get_float("Spurs", "CrouchScale", 0.6f), 0.0f, 1.0f);
    g_kick_vol = std::clamp(config::get_float("Spurs", "KickVolume", 0.7f), 0.0f, 1.0f);
    g_tap_vol = std::clamp(config::get_float("Spurs", "TapVolume", 0.8f), 0.0f, 1.0f);
    g_snap_vol = std::clamp(config::get_float("Spurs", "ReinsSnapVolume", 0.7f), 0.0f, 1.0f);
    g_min_speed = std::clamp(config::get_float("Spurs", "MinSpeed", 0.6f), 0.1f, 5.0f);
    g_rate0 = std::clamp(config::get_float("Spurs", "StepRate", 0.95f), 0.5f, 3.0f);
    g_rate_per = std::clamp(config::get_float("Spurs", "StepRatePerMs", 0.5f), 0.0f, 2.0f);
    g_tap_gap = std::clamp(config::get_float("Spurs", "TapGapMs", 45.0f), 0.0f, 300.0f);
    audio::set_var_enabled(audio::Var::Spur, g_on.load());
    audio::set_var_enabled(audio::Var::Reins, g_snap_on.load());
    d3d::add_frame_end_listener([](uint64_t) { frame(); });
    log::info("[spurs] %s (walking %s %.2f-%.2f, from %.1f m/s, %.2f + %.2f steps/s per m/s, A's sprint x%.2f; kicks %.2f; spur taps %.2f, "
              "the heels %.0f ms apart); the reins' snap %s %.2f",
              g_on.load() ? "on" : "off", g_walk_on.load() ? "on" : "off", g_walk_vol.load(), g_run_vol.load(), g_min_speed.load(),
              g_rate0.load(), g_rate_per.load(), g_sprint_rate.load(), g_kick_vol.load(), g_tap_vol.load(), g_tap_gap.load(),
              g_snap_on.load() ? "on" : "off", g_snap_vol.load());
}

std::string command(const std::string& line) {
    std::istringstream in(line);
    std::string w, sub;
    in >> w >> sub;
    if (sub == "walk") {
        later(log::now_ms(), g_walk_vol.load(), 0.0f);
        return "OK a walking jingle";
    }
    if (sub == "kick") {
        kick(false);
        return "OK a kick's jingle";
    }
    if (sub == "tap") {
        spur_tap();
        return "OK a spur tap (both heels)";
    }
    if (sub == "snap") {
        reins_snap(1);
        return "OK the reins' snap";
    }
    char b[400];
    std::snprintf(b, sizeof b,
                  "spurs %s: %d jingles, %d snap(s) loaded; walking %s (%.2f-%.2f), kicks %.2f, taps %.2f, snap %s %.2f; speed now %.1f m/s; "
                  "steps %llu, kicks %llu, taps %llu, snaps %llu",
                  g_on.load() ? "on" : "off", audio::var_count(audio::Var::Spur), audio::var_count(audio::Var::Reins),
                  g_walk_on.load() ? "on" : "off", g_walk_vol.load(), g_run_vol.load(), g_kick_vol.load(), g_tap_vol.load(),
                  g_snap_on.load() ? "on" : "off", g_snap_vol.load(), g_speed_show.load(), static_cast<unsigned long long>(g_steps.load()),
                  static_cast<unsigned long long>(g_kicks.load()), static_cast<unsigned long long>(g_taps.load()),
                  static_cast<unsigned long long>(g_snaps.load()));
    return b;
}

}
