#include "core/road.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "core/api.h"
#include "core/config.h"
#include "core/log.h"

namespace rdrvr::road {
namespace {

constexpr uint32_t kStartQuery = 0x0E018669u;
constexpr uint32_t kGetPoint = 0xE531DCAEu;
constexpr uint32_t kNumPoints = 0x8E551A7Cu;
constexpr uint32_t kDestroy = 0xDF93BD7Cu;
constexpr uint32_t kFreshness = 0xB8665D8Au;
constexpr int kMaxPts = 40;
constexpr double kStageTimeoutMs = 700.0;

int g_mask = 0x60;
double g_query_ms = 150.0;
float g_ahead = 7.0f;
float g_radius = 11.0f;
float g_spacing = 2.5f;
int g_npts = 32;
float g_on_m = 5.0f;
float g_join_m = 14.0f;
float g_look_min = 6.0f, g_look_max = 14.0f;
float g_full_deg = 30.0f;
float g_tau = 0.15f;

uint64_t f32bits(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}
float bitsf(uint64_t v) {
    const uint32_t u = static_cast<uint32_t>(v);
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}
bool result(uint64_t id, RdrvrNativeResult* r) { return id && api::wait_native(id, r, 0); }

int g_stage = 0;
uint64_t g_start_id = 0, g_num_id = 0, g_pt_id[kMaxPts] = {};
bool g_pt_done[kMaxPts] = {}, g_num_done = false;
float g_new[kMaxPts][3] = {};
bool g_new_ok[kMaxPts] = {};
int g_new_num = -1;
double g_stage_t = 0.0, g_last_query = -1e9;
float g_pts[kMaxPts][3] = {};
int g_n = 0;
double g_pts_ms = -1e9;
std::atomic<uint64_t> g_queries{0}, g_no_handle{0}, g_timeouts{0}, g_samples_empty{0};
std::atomic<int> g_last_n{0}, g_last_num{-1};

uint64_t g_sp_tick = 0;
float g_sp_pos[3] = {};
double g_sp_ms = -1.0;
float g_speed = 0.0f;

uint64_t g_fr_id = 0;
double g_fr_ask = -1e9, g_fr_ms = -1e9;
float g_fr = 0.0f;

float g_x = 0.0f;
double g_x_ms = 0.0;
bool g_was_road = false, g_was_on = false;
uint64_t g_road_logs = 0;

void finish_points(double now) {
    int k = 0;
    for (int i = 0; i < g_npts; ++i)
        if (g_new_ok[i]) std::memcpy(g_pts[k++], g_new[i], sizeof(g_pts[0]));
    g_n = k;
    g_pts_ms = now;
    g_last_n.store(k, std::memory_order_relaxed);
    g_last_num.store(g_new_num, std::memory_order_relaxed);
    if (!k) g_samples_empty.fetch_add(1, std::memory_order_relaxed);
    g_stage = 0;
}

void query_step(double now, const RdrvrActorState& st, bool want) {
    if (g_stage == 0) {
        if (!want || now - g_last_query < g_query_ms || !st.mount) return;
        const float h = st.mount_heading * 0.0174532925f;
        const float c[3] = {st.mount_pos[0] - std::sin(h) * g_ahead, st.mount_pos[1], st.mount_pos[2] - std::cos(h) * g_ahead};
        const uint64_t a[8] = {2,
                               f32bits(c[0]) | (f32bits(c[1]) << 32),
                               f32bits(c[2]),
                               static_cast<uint64_t>(static_cast<uint32_t>(g_mask)),
                               f32bits(0.0f),
                               f32bits(g_radius),
                               f32bits(g_spacing),
                               0};
        g_start_id = api::queue_native(kStartQuery, a, 8);
        g_last_query = now;
        g_stage = 1;
        g_stage_t = now;
        g_queries.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (g_stage == 1) {
        RdrvrNativeResult r{};
        if (result(g_start_id, &r)) {
            const uint32_t q = static_cast<uint32_t>(r.value);
            if (!q) {
                g_no_handle.fetch_add(1, std::memory_order_relaxed);
                g_n = 0;
                g_pts_ms = now;
                g_stage = 0;
                return;
            }
            const uint64_t an[1] = {q};
            g_num_id = api::queue_native(kNumPoints, an, 1);
            g_num_done = false;
            g_new_num = -1;
            for (int i = 0; i < g_npts; ++i) {
                const uint64_t ap[3] = {q, static_cast<uint64_t>(i), 0};
                g_pt_id[i] = api::queue_native(kGetPoint, ap, 3, 3);
                g_pt_done[i] = g_new_ok[i] = false;
            }
            api::queue_native(kDestroy, an, 1);
            g_stage = 2;
            g_stage_t = now;
        } else if (now - g_stage_t > kStageTimeoutMs) {
            g_timeouts.fetch_add(1, std::memory_order_relaxed);
            api::cancel_op(g_start_id);
            g_stage = 0;
        }
        return;
    }
    bool all = true;
    RdrvrNativeResult r{};
    if (!g_num_done) {
        if (result(g_num_id, &r)) {
            g_num_done = true;
            g_new_num = static_cast<int>(static_cast<int32_t>(r.value));
        } else {
            all = false;
        }
    }
    for (int i = 0; i < g_npts; ++i) {
        if (g_pt_done[i]) continue;
        if (result(g_pt_id[i], &r)) {
            g_pt_done[i] = true;
            if ((r.value & 0xff) != 0 && std::isfinite(r.vec[0]) && std::isfinite(r.vec[1]) && std::isfinite(r.vec[2])) {
                std::memcpy(g_new[i], r.vec, sizeof(g_new[i]));
                g_new_ok[i] = true;
            }
        } else {
            all = false;
        }
    }
    if (all) {
        finish_points(now);
    } else if (now - g_stage_t > kStageTimeoutMs) {
        g_timeouts.fetch_add(1, std::memory_order_relaxed);
        finish_points(now);
    }
}

float wrap180(float d) { return std::fmod(d + 540.0f, 360.0f) - 180.0f; }

}

void init() {
    g_mask = config::get_int("Horse", "RoadMask", 0x60);
    g_query_ms = std::fmax(50.0, static_cast<double>(config::get_float("Horse", "RoadQueryMs", 150.0f)));
    g_ahead = std::fmin(30.0f, std::fmax(0.0f, config::get_float("Horse", "RoadQueryAhead", 7.0f)));
    g_radius = std::fmin(60.0f, std::fmax(3.0f, config::get_float("Horse", "RoadQueryRadius", 11.0f)));
    g_spacing = std::fmin(10.0f, std::fmax(0.5f, config::get_float("Horse", "RoadSpacing", 2.5f)));
    g_npts = std::min(kMaxPts, std::max(4, config::get_int("Horse", "RoadPoints", 32)));
    g_on_m = std::fmin(20.0f, std::fmax(1.0f, config::get_float("Horse", "RoadOnM", 5.0f)));
    g_join_m = std::fmin(40.0f, std::fmax(3.0f, config::get_float("Horse", "RoadJoinM", 14.0f)));
    g_look_min = std::fmin(30.0f, std::fmax(2.0f, config::get_float("Horse", "RoadLookMin", 6.0f)));
    g_look_max = std::fmin(40.0f, std::fmax(g_look_min, config::get_float("Horse", "RoadLookMax", 14.0f)));
    g_full_deg = std::fmin(90.0f, std::fmax(5.0f, config::get_float("Horse", "RoadFullDeg", 30.0f)));
    g_tau = std::fmin(1.0f, std::fmax(0.0f, config::get_float("Horse", "RoadSmoothing", 0.15f)));
    log::info("[road] the road sampled with the game's curve query (kinds 0x%x, every %.0f ms, %.1f m ahead within %.1f m, points "
              "%.1f m apart, %d read); on the road within %.1f m, joined within %.1f m; look-ahead %.1f-%.1f m, full push at %.0f deg",
              g_mask, g_query_ms, g_ahead, g_radius, g_spacing, g_npts, g_on_m, g_join_m, g_look_min, g_look_max, g_full_deg);
}

void frame(double now, const RdrvrActorState& st, bool want) {
    if (st.mount) {
        if (g_sp_ms < 0.0) {
            std::memcpy(g_sp_pos, st.mount_pos, sizeof(g_sp_pos));
            g_sp_ms = now;
            g_sp_tick = st.tick;
        } else if (st.tick != g_sp_tick && now - g_sp_ms >= 100.0) {
            const double dt = (now - g_sp_ms) / 1000.0;
            const float dx = st.mount_pos[0] - g_sp_pos[0], dz = st.mount_pos[2] - g_sp_pos[2];
            const float v = static_cast<float>(std::sqrt(dx * dx + dz * dz) / dt);
            if (dt < 1.0 && v < 40.0f) {
                const float a = static_cast<float>(1.0 - std::exp(-dt / 0.3));
                g_speed += (v - g_speed) * a;
            } else {
                g_speed = 0.0f;
            }
            std::memcpy(g_sp_pos, st.mount_pos, sizeof(g_sp_pos));
            g_sp_ms = now;
            g_sp_tick = st.tick;
        }
    } else {
        g_sp_ms = -1.0;
        g_speed = 0.0f;
    }
    query_step(now, st, want && st.mount != 0);
    if (g_fr_id) {
        RdrvrNativeResult r{};
        if (result(g_fr_id, &r)) {
            g_fr_id = 0;
            g_fr = bitsf(r.value);
            g_fr_ms = now;
        } else if (now - g_fr_ask > 2000.0) {
            g_fr_id = 0;
        }
    }
}

bool steer(const RdrvrActorState& st, double now, float* x, bool* on_road) {
    *x = 0.0f;
    *on_road = false;
    const double dts = g_x_ms > 0.0 ? (now - g_x_ms) / 1000.0 : 0.0;
    g_x_ms = now;
    if (!st.mount || g_n <= 0 || now - g_pts_ms > 1500.0) {
        g_x = 0.0f;
        if (g_was_road) log::info("[road] no road near (%d points sampled): straight on", g_n);
        g_was_road = false;
        return false;
    }
    const float h = st.mount_heading * 0.0174532925f;
    const float fx = -std::sin(h), fz = -std::cos(h), rx = std::cos(h), rz = -std::sin(h);
    const float px = st.mount_pos[0], pz = st.mount_pos[2];
    float al[kMaxPts], sd[kMaxPts];
    int near_i = -1;
    float near_d = 1e9f;
    for (int i = 0; i < g_n; ++i) {
        const float dx = g_pts[i][0] - px, dz = g_pts[i][2] - pz;
        al[i] = dx * fx + dz * fz;
        sd[i] = dx * rx + dz * rz;
        const float d = std::sqrt(dx * dx + dz * dz);
        if (d < near_d) {
            near_d = d;
            near_i = i;
        }
    }
    const float look = std::fmin(g_look_max, std::fmax(g_look_min, 1.3f * g_speed));
    int tgt = -1;
    const bool on = near_d <= g_on_m;
    if (on) {
        bool used[kMaxPts] = {};
        int cur = near_i;
        used[cur] = true;
        float dx0 = fx, dz0 = fz;
        for (int step = 0; step < 20 && al[cur] < look; ++step) {
            int best = -1;
            float best_turn = 1e9f;
            for (int i = 0; i < g_n; ++i) {
                if (used[i] || al[i] <= al[cur] + 0.3f) continue;
                const float ex = g_pts[i][0] - g_pts[cur][0], ez = g_pts[i][2] - g_pts[cur][2];
                const float dd = std::sqrt(ex * ex + ez * ez);
                if (dd < 0.8f || dd > 4.5f) continue;
                const float c = std::fmax(-1.0f, std::fmin(1.0f, (ex * dx0 + ez * dz0) / dd));
                const float turn = std::acos(c) * 57.29578f;
                if (turn > 60.0f) continue;
                if (turn < best_turn) {
                    best_turn = turn;
                    best = i;
                }
            }
            if (best < 0) break;
            const float ex = g_pts[best][0] - g_pts[cur][0], ez = g_pts[best][2] - g_pts[cur][2];
            const float dd = std::sqrt(ex * ex + ez * ez);
            dx0 = ex / dd;
            dz0 = ez / dd;
            cur = best;
            used[cur] = true;
        }
        if (al[cur] > 1.0f) tgt = cur;
    } else {
        float best = 1e9f;
        for (int i = 0; i < g_n; ++i) {
            if (al[i] < 3.0f) continue;
            const float d = std::sqrt(al[i] * al[i] + sd[i] * sd[i]);
            const float ang = std::fabs(std::atan2(sd[i], al[i])) * 57.29578f;
            if (d > g_join_m || ang > 55.0f) continue;
            const float score = d + 0.15f * ang;
            if (score < best) {
                best = score;
                tgt = i;
            }
        }
    }
    if (tgt < 0) {
        g_x += (0.0f - g_x) * static_cast<float>(g_tau > 0.0f && dts > 0.0 ? 1.0 - std::exp(-dts / g_tau) : 1.0);
        if (g_was_road) log::info("[road] the road gives no point ahead (%d points, the nearest %.1f m): straight on", g_n, near_d);
        g_was_road = false;
        *x = g_x;
        return false;
    }
    const float ang = std::atan2(sd[tgt], al[tgt]) * 57.29578f;
    const float want = std::fmax(-1.0f, std::fmin(1.0f, ang / g_full_deg));
    const float a = g_tau > 0.0f && dts > 0.0 && dts < 0.5 ? static_cast<float>(1.0 - std::exp(-dts / g_tau)) : 1.0f;
    g_x += (want - g_x) * a;
    *x = g_x;
    *on_road = on;
    if (!g_was_road || on != g_was_on) {
        const uint64_t k = ++g_road_logs;
        if (k <= 200 || k % 100 == 0)
            log::info("[road] %s: the point %.1f m ahead, %.1f m %s (%.0f deg), %d points sampled (the query had %d), the nearest %.1f m, "
                      "speed %.1f m/s",
                      on ? "on the road" : "joining a road", al[tgt], std::fabs(sd[tgt]), sd[tgt] >= 0 ? "right" : "left", ang, g_n,
                      g_last_num.load(), near_d, g_speed);
    }
    g_was_road = true;
    g_was_on = on;
    return true;
}

float speed() { return g_speed; }

void ask_freshness(double now, int32_t mount) {
    if (!mount || g_fr_id || now - g_fr_ask < 600.0) return;
    const uint64_t a[1] = {static_cast<uint64_t>(static_cast<uint32_t>(mount))};
    g_fr_id = api::queue_native(kFreshness, a, 1);
    g_fr_ask = now;
}
bool freshness(double now, float* f) {
    if (now - g_fr_ms > 2000.0) return false;
    *f = g_fr;
    return true;
}

std::string status() {
    char b[256];
    std::snprintf(b, sizeof(b), "road: queries %llu (no handle %llu, timed out %llu, empty %llu), last %d points (of %d), speed %.1f m/s, freshness %.3f",
                  static_cast<unsigned long long>(g_queries.load()), static_cast<unsigned long long>(g_no_handle.load()),
                  static_cast<unsigned long long>(g_timeouts.load()), static_cast<unsigned long long>(g_samples_empty.load()),
                  g_last_n.load(), g_last_num.load(), g_speed, g_fr);
    return b;
}

}
