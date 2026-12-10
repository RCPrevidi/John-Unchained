#include "core/casings.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <sstream>
#include <string>

#include "core/actions.h"
#include "core/api.h"
#include "core/audio.h"
#include "core/config.h"
#include "core/controls.h"
#include "core/d3d_hooks.h"
#include "core/log.h"

namespace rdrvr::casings {
namespace {

constexpr double kG = 9.81;
constexpr int kWeapons = 64;
constexpr int kQueue = 32;
constexpr int kMaxSpent = 9;

std::atomic<bool> g_on{true};
std::atomic<float> g_volume{0.5f}, g_pan{0.35f}, g_h_stand{1.3f}, g_h_crouch{0.8f}, g_h_mounted{2.3f}, g_h_driving{1.9f};
std::atomic<float> g_eject_up{1.2f}, g_gap_min{60.0f}, g_gap_max{260.0f}, g_cycle_ms{350.0f}, g_jitter_ms{40.0f};
std::atomic<int> g_test_drops{0};
std::atomic<uint64_t> g_sched{0}, g_played{0}, g_lost{0};
std::atomic<bool> g_drawn{false};
std::mutex g_ej_mu;
Eject g_ej[kQueue];
int g_ej_n = 0;
std::atomic<uint64_t> g_ejects{0};

struct Drop {
    double due;
    float pan;
};
Drop g_q[kQueue];
int g_qn = 0;
int g_pending[kWeapons] = {};
int g_spent[kWeapons] = {};
bool g_have = false, g_reloading = false;
uint64_t g_shots = 0, g_cycles = 0, g_opens = 0, g_strokes = 0;
uint32_t g_rng = 0x9e3779b9u;

uint32_t rnd() {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}
double urand(double a, double b) { return a + (b - a) * static_cast<double>(rnd() % 10001u) / 10000.0; }

double fall_ms(double v, double h) {
    h = std::max(0.05, h);
    return 1000.0 * (v + std::sqrt(v * v + 2.0 * kG * h)) / kG;
}

double stance_height(uint32_t flags) {
    if (flags & RDRVR_ACTOR_MOUNTED) return g_h_mounted.load(std::memory_order_relaxed);
    if (flags & (RDRVR_ACTOR_DRIVING | RDRVR_ACTOR_PASSENGER)) return g_h_driving.load(std::memory_order_relaxed);
    if (flags & RDRVR_ACTOR_CROUCHING) return g_h_crouch.load(std::memory_order_relaxed);
    return g_h_stand.load(std::memory_order_relaxed);
}

float hand_pan() {
    const float p = g_pan.load(std::memory_order_relaxed);
    return controls::gun_hand() ? p : -p;
}

void push_eject(int w, int n, bool opened, double ms) {
    std::lock_guard lk(g_ej_mu);
    if (g_ej_n >= kQueue) {
        for (int i = 1; i < g_ej_n; ++i) g_ej[i - 1] = g_ej[i];
        --g_ej_n;
    }
    g_ej[g_ej_n++] = {w, n, opened, ms};
    g_ejects.fetch_add(1, std::memory_order_relaxed);
}

void schedule(double due) {
    if (g_qn >= kQueue) {
        g_lost.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    g_q[g_qn++] = {due, hand_pan()};
    g_sched.fetch_add(1, std::memory_order_relaxed);
}

double thrown(double now, double after, uint32_t flags, int w) {
    const double d = after + fall_ms(g_eject_up.load(std::memory_order_relaxed), stance_height(flags)) +
                     urand(0.0, g_jitter_ms.load(std::memory_order_relaxed));
    push_eject(w, 1, false, now + after);
    if (!g_drawn.load(std::memory_order_relaxed)) schedule(now + d);
    return d;
}

double opened(double now, int n, uint32_t flags, int w) {
    const double first = fall_ms(0.0, stance_height(flags) - 0.2) + urand(0.0, g_jitter_ms.load(std::memory_order_relaxed));
    const double lo = g_gap_min.load(std::memory_order_relaxed), hi = std::max(lo, static_cast<double>(g_gap_max.load(std::memory_order_relaxed)));
    push_eject(w, n, true, now);
    if (g_drawn.load(std::memory_order_relaxed)) return first;
    double t = now + first;
    for (int i = 0; i < n; ++i) {
        schedule(t);
        t += urand(lo, hi);
    }
    return first;
}

const char* cls_name(int c) {
    static const char* const n[] = {"none", "a case each shot", "a case each worked action", "the spent ones when opened"};
    return n[(c >= 0 && c <= 3) ? c : 0];
}

void frame() {
    const double now = log::now_ms();
    for (int i = 0; i < g_qn;) {
        if (g_q[i].due <= now) {
            audio::casing(g_volume.load(std::memory_order_relaxed), g_q[i].pan);
            g_played.fetch_add(1, std::memory_order_relaxed);
            g_q[i] = g_q[--g_qn];
        } else {
            ++i;
        }
    }
    const actions::CasingView v = actions::casing_view();
    RdrvrActorState st{};
    const bool have_st = api::actor_state(&st);
    const bool reloading = have_st && (st.weapon_flags & RDRVR_WEAPON_RELOADING) != 0;
    const uint32_t fl = have_st ? st.flags : 0u;
    if (const int n = g_test_drops.exchange(0, std::memory_order_relaxed); n > 0)
        log::info("[casings] test: %d drops as an opened gun's, the first after %.0f ms", n, opened(now, n, fl, v.weapon));
    if (!g_have || !g_on.load(std::memory_order_relaxed)) {
        g_have = true;
        g_shots = v.shots;
        g_cycles = v.cycles;
        g_opens = v.opens;
        g_strokes = v.strokes;
        g_reloading = reloading;
        return;
    }
    const uint64_t ds = std::min<uint64_t>(v.shots - g_shots, 8), dc = std::min<uint64_t>(v.cycles - g_cycles, 8),
                   dop = std::min<uint64_t>(v.opens - g_opens, 4), dst = std::min<uint64_t>(v.strokes - g_strokes, 8);
    g_shots = v.shots;
    g_cycles = v.cycles;
    g_opens = v.opens;
    g_strokes = v.strokes;
    const bool reload_start = reloading && !g_reloading;
    g_reloading = reloading;
    const int w = v.weapon;
    if (w < 0 || w >= kWeapons || v.cls == 0) return;
    for (uint64_t i = 0; i < ds; ++i) {
        if (v.cls == 1) {
            const double d = thrown(now, 30.0, fl, w);
            log::info("[casings] weapon %d: shot, a case lands in %.0f ms", w, d);
        } else if (v.cls == 2) {
            if (v.manual && v.needs) {
                ++g_pending[w];
                log::info("[casings] weapon %d: shot, its case out when the action is worked (%d waiting)", w, g_pending[w]);
            } else {
                const double d = thrown(now, g_cycle_ms.load(std::memory_order_relaxed), fl, w);
                log::info("[casings] weapon %d: shot, worked by the game: a case lands in %.0f ms", w, d);
            }
        } else {
            g_spent[w] = std::min(g_spent[w] + 1, kMaxSpent);
        }
    }
    if (v.cls == 2) {
        for (uint64_t i = 0; i < dst && g_pending[w] > 0; ++i) {
            --g_pending[w];
            const double d = thrown(now, 0.0, fl, w);
            log::info("[casings] weapon %d: the action opened, a case lands in %.0f ms (%d waiting)", w, d, g_pending[w]);
        }
        for (uint64_t i = 0; i < dc && g_pending[w] > 0; ++i) {
            --g_pending[w];
            const double d = thrown(now, 0.0, fl, w);
            log::info("[casings] weapon %d: the action worked (no opening seen), a case lands in %.0f ms (%d waiting)", w, d, g_pending[w]);
        }
        if (!v.needs && g_pending[w] > 0) {
            log::info("[casings] weapon %d: ready without a stroke: %d case(s) out", w, g_pending[w]);
            for (; g_pending[w] > 0; --g_pending[w]) thrown(now, g_cycle_ms.load(std::memory_order_relaxed), fl, w);
        }
    }
    if (v.cls == 3 && g_spent[w] > 0 && (dop > 0 || (!v.manual && reload_start))) {
        const int n = g_spent[w];
        g_spent[w] = 0;
        const double d = opened(now, n, fl, w);
        log::info("[casings] weapon %d: %s, %d spent case(s), the first lands in %.0f ms", w, dop > 0 ? "opened" : "the game's reload", n, d);
    }
}

}

void init() {
    g_on = config::get_bool("Casings", "Enabled", true);
    g_volume = std::clamp(config::get_float("Casings", "Volume", 0.5f), 0.0f, 1.0f);
    g_pan = std::clamp(config::get_float("Casings", "Pan", 0.35f), 0.0f, 1.0f);
    g_h_stand = std::clamp(config::get_float("Casings", "HeightStand", 1.3f), 0.1f, 4.0f);
    g_h_crouch = std::clamp(config::get_float("Casings", "HeightCrouch", 0.8f), 0.1f, 4.0f);
    g_h_mounted = std::clamp(config::get_float("Casings", "HeightMounted", 2.3f), 0.1f, 4.0f);
    g_h_driving = std::clamp(config::get_float("Casings", "HeightDriving", 1.9f), 0.1f, 4.0f);
    g_eject_up = std::clamp(config::get_float("Casings", "EjectUp", 1.2f), 0.0f, 5.0f);
    g_gap_min = std::clamp(config::get_float("Casings", "GapMinMs", 60.0f), 0.0f, 2000.0f);
    g_gap_max = std::clamp(config::get_float("Casings", "GapMaxMs", 260.0f), 0.0f, 2000.0f);
    g_cycle_ms = std::clamp(config::get_float("Casings", "CycleMs", 350.0f), 0.0f, 2000.0f);
    g_jitter_ms = std::clamp(config::get_float("Casings", "JitterMs", 40.0f), 0.0f, 500.0f);
    audio::set_casings_enabled(g_on.load());
    d3d::add_frame_end_listener([](uint64_t) { frame(); });
    log::info("[casings] %s: volume %.2f, pan %.2f; heights stand %.2f crouch %.2f mounted %.2f driving %.2f m; eject up %.1f m/s "
              "(standing: a thrown case lands %.0f ms after it leaves); gaps %.0f-%.0f ms, the game's cycle %.0f ms, jitter %.0f ms",
              g_on.load() ? "on" : "off", g_volume.load(), g_pan.load(), g_h_stand.load(), g_h_crouch.load(), g_h_mounted.load(),
              g_h_driving.load(), g_eject_up.load(), fall_ms(g_eject_up.load(), g_h_stand.load()), g_gap_min.load(), g_gap_max.load(),
              g_cycle_ms.load(), g_jitter_ms.load());
}

int take_ejects(Eject* out, int max) {
    std::lock_guard lk(g_ej_mu);
    const int n = std::min(max, g_ej_n);
    for (int i = 0; i < n; ++i) out[i] = g_ej[i];
    for (int i = n; i < g_ej_n; ++i) g_ej[i - n] = g_ej[i];
    g_ej_n -= n;
    return n;
}

void set_drawn(bool on) {
    if (g_drawn.exchange(on) != on) log::info("[casings] %s", on ? "a drawer times the drops now (landed())" : "the fall model times the drops again");
}
bool drawn() { return g_drawn.load(std::memory_order_relaxed); }

void landed(float pan, float scale) {
    audio::casing(g_volume.load(std::memory_order_relaxed) * std::clamp(scale, 0.0f, 1.0f), std::clamp(pan, -1.0f, 1.0f));
    g_played.fetch_add(1, std::memory_order_relaxed);
}

std::string command(const std::string& line) {
    std::istringstream in(line);
    std::string w, sub;
    in >> w >> sub;
    if (sub == "drop") {
        int n = 1;
        in >> n;
        n = std::clamp(n, 1, kMaxSpent);
        g_test_drops.store(n, std::memory_order_relaxed);
        return "OK " + std::to_string(n) + " drop(s) at the next frame end (" + std::to_string(audio::casing_variants()) + " sounds loaded)";
    }
    char b[640];
    std::snprintf(b, sizeof b,
                  "casings %s: %d sounds loaded; volume %.2f, pan %.2f; heights %.2f / %.2f / %.2f / %.2f m, eject up %.1f m/s, gaps %.0f-%.0f ms, "
                  "cycle %.0f ms; drops scheduled %llu, played %llu, lost (queue full) %llu; ejects %llu, timed by %s. Classes: 1 %s, 2 %s, 3 %s",
                  g_on.load() ? "on" : "off", audio::casing_variants(), g_volume.load(), g_pan.load(), g_h_stand.load(), g_h_crouch.load(),
                  g_h_mounted.load(), g_h_driving.load(), g_eject_up.load(), g_gap_min.load(), g_gap_max.load(), g_cycle_ms.load(),
                  static_cast<unsigned long long>(g_sched.load()), static_cast<unsigned long long>(g_played.load()),
                  static_cast<unsigned long long>(g_lost.load()), static_cast<unsigned long long>(g_ejects.load()),
                  g_drawn.load() ? "the drawer (landed())" : "the fall model", cls_name(1), cls_name(2), cls_name(3));
    return b;
}

}
