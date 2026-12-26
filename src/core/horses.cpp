#include "core/horses.h"

#include <windows.h>

#include <cstdio>

#include "common/rdrvr_api.h"
#include "core/api.h"
#include "core/gun_melee.h"
#include "core/log.h"

namespace rdrvr::horses {
namespace {

constexpr uint32_t kIsHorse = 0xDB0D0478u;
constexpr uint32_t kGetRider = 0x88A283E5u;
constexpr uint32_t kAllowRide = 0x0318FF2Au;
constexpr double kScanMs = 250.0;
constexpr float kRange = 12.0f;
constexpr int kNear = 8, kKnown = 96;

struct Known {
    uint32_t id = 0;
    uint64_t req = 0;
    int horse = 0;
};
struct Seen {
    Horse h;
    horse_hold::Speed speed;
};
Known g_known[kKnown];
int g_known_n = 0;
Seen g_near[kNear];
int g_near_n = 0;
double g_scan_ms = -1e12;

struct Ride {
    uint32_t id = 0;
    uint64_t rider = 0, allow = 0;
    int answer = 0;
    const char* why = "";
};
Ride g_ride;

bool peek(uintptr_t at, void* out, size_t n) {
    SIZE_T got = 0;
    return at && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(at), out, n, &got) && got == n;
}
bool read_frame(uint32_t id, horse_hold::Frame* f) {
    const uintptr_t actor = gun_melee::actor_ptr(id);
    uintptr_t mover = 0;
    float m[16];
    return actor && peek(actor + 0x88, &mover, sizeof(mover)) && peek(mover + 0x40, m, sizeof(m)) && horse_hold::make_frame(m, m + 4, m + 8, m + 12, f);
}
bool place(uint32_t id, float out[3]) {
    const uintptr_t actor = gun_melee::actor_ptr(id);
    uintptr_t mover = 0;
    return actor && peek(actor + 0x88, &mover, sizeof(mover)) && peek(mover + 0x70, out, 12) && std::isfinite(out[0] + out[1] + out[2]);
}
int is_horse(uint32_t id) {
    for (int i = 0; i < g_known_n; ++i) {
        Known& k = g_known[i];
        if (k.id != id) continue;
        RdrvrNativeResult r{};
        if (k.horse == 0 && k.req && api::wait_native(k.req, &r, 0)) k.horse = (r.value & 0xff) ? 1 : -1, k.req = 0;
        return k.horse;
    }
    if (g_known_n == kKnown) {
        for (Known& k : g_known)
            if (k.req) api::cancel_op(k.req);
        g_known_n = 0;
    }
    Known k;
    k.id = id;
    const uint64_t a[1] = {id};
    k.req = api::queue_native(kIsHorse, a, 1);
    if (k.req) g_known[g_known_n++] = k;
    return 0;
}
void look(Seen& s, double now) {
    s.speed.see(s.h.frame.o, now);
    for (int k = 0; k < 3; ++k) s.h.vel[k] = s.speed.v[k];
    s.h.speed = s.speed.level();
}

}

void forget() { g_near_n = 0; }

void frame(const float john[3], uint32_t john_object, double now) {
    if (now - g_scan_ms >= kScanMs) {
        g_scan_ms = now;
        static uint32_t ids[1024];
        const int n = gun_melee::actor_handles(ids, 1024, true);
        Seen keep[kNear];
        int kept = 0;
        for (int i = 0; i < n && kept < kNear; ++i) {
            float p[3];
            if (ids[i] == john_object || !place(ids[i], p) || horse_hold::dist(p, john) > kRange || is_horse(ids[i]) != 1) continue;
            Seen& s = keep[kept++];
            s.h.id = ids[i];
            for (int j = 0; j < g_near_n; ++j)
                if (g_near[j].h.id == ids[i]) s = g_near[j];
        }
        g_near_n = kept;
        for (int i = 0; i < kept; ++i) g_near[i] = keep[i];
    }
    for (int i = 0; i < g_near_n;) {
        if (read_frame(g_near[i].h.id, &g_near[i].h.frame)) look(g_near[i++], now);
        else g_near[i] = g_near[--g_near_n];
    }
}

float nearest(const float palm[3], Horse* out, float point[3]) {
    float best = 1e9f;
    for (int i = 0; i < g_near_n; ++i) {
        float l[3], q[3];
        horse_hold::to_local(g_near[i].h.frame, palm, l);
        const float d = horse_hold::nearest(l, q);
        if (d >= best) continue;
        best = d;
        *out = g_near[i].h;
        horse_hold::to_world(g_near[i].h.frame, q, point);
    }
    return best;
}

bool get(uint32_t id, Horse* out) {
    for (int i = 0; i < g_near_n; ++i)
        if (g_near[i].h.id == id) {
            *out = g_near[i].h;
            return true;
        }
    return false;
}

void ask(uint32_t id) {
    if (g_ride.rider) api::cancel_op(g_ride.rider);
    if (g_ride.allow) api::cancel_op(g_ride.allow);
    g_ride = Ride{};
    g_ride.id = id;
    const uint64_t a[1] = {id};
    g_ride.rider = api::queue_native(kGetRider, a, 1);
    g_ride.allow = api::queue_native(kAllowRide, a, 1);
}

int may_ride(const char** why) {
    Ride& r = g_ride;
    RdrvrNativeResult v{};
    if (r.rider && api::wait_native(r.rider, &v, 0)) {
        r.rider = 0;
        const uint32_t who = static_cast<uint32_t>(v.value);
        if (who != 0 && who != 0xffffffffu) r.answer = -1, r.why = "it has a rider";
    }
    if (r.allow && api::wait_native(r.allow, &v, 0)) {
        r.allow = 0;
        if (!(v.value & 0xff) && r.answer == 0) r.answer = -1, r.why = "the game does not let John ride it";
    }
    if (r.id && r.answer == 0 && !r.rider && !r.allow) r.answer = 1;
    *why = r.why;
    return r.answer;
}

std::string text(const float john[3]) {
    std::string s = "horses near: " + std::to_string(g_near_n);
    for (int i = 0; i < g_near_n; ++i) {
        const Horse& h = g_near[i].h;
        char b[200];
        std::snprintf(b, sizeof(b), "\n  %u: %.2f m away, faces %.0f deg, %.1f m/s", h.id, horse_hold::dist(h.frame.o, john),
                      std::atan2(-h.frame.f[0], -h.frame.f[2]) * 57.29578f, h.speed);
        s += b;
    }
    return s;
}

}
