#include <cstdio>
#include <limits>

#include "core/hand_filter.h"

using namespace rdrvr::hand_filter;
static int g_bad = 0;
static void ok(bool v, const char* what) {
    std::printf("%s  %s\n", v ? "ok  " : "FAIL", what);
    if (!v) ++g_bad;
}
constexpr float kDeg = 0.0174532925f;
constexpr int64_t kFrame = 11111111;
static void yaw(float a, float q[4]) { q[0] = q[2] = 0, q[1] = std::sin(a / 2), q[3] = std::cos(a / 2); }
static float yaw_of(const float q[4]) { return 2 * std::atan2(q[1], q[3]); }
static float tremor(float k) {
    State s;
    float lo = 1e9f, hi = -1e9f;
    for (int i = 0; i < 900; ++i) {
        const float t = i / 90.0f, a = 0.25f * kDeg * (std::sin(31.4f * t) + std::sin(8.2f * t));
        float q[4];
        const float p[3] = {0, 0, 0};
        yaw(a, q);
        s = step(s, p, q, (i + 1) * kFrame, k);
        if (i > 270) lo = std::fmin(lo, yaw_of(s.q)), hi = std::fmax(hi, yaw_of(s.q));
    }
    return (hi - lo) / kDeg;
}
static float swing(float k, float deg) {
    State s;
    const float p[3] = {0, 0, 0};
    float q[4];
    yaw(0, q);
    s = step(s, p, q, kFrame, k);
    yaw(deg * kDeg, q);
    for (int i = 2; i < 2000; ++i) {
        s = step(s, p, q, i * kFrame, k);
        if (yaw_of(s.q) > 0.9f * deg * kDeg) return (i - 1) / 90.0f;
    }
    return 99.0f;
}
int main() {
    const float plain = tremor(1), steady = tremor(0.12f);
    std::printf("tremor 1.0 deg: as smoothed always %.2f, steadied %.2f | a 10 deg swing %.2f s, steadied %.2f s\n", plain, steady, swing(1, 10), swing(0.12f, 10));
    ok(steady < 0.16f && steady < 0.3f * plain, "steadied: under a sixth of the tremor left");
    ok(swing(0.12f, 10) < 0.4f && swing(1, 10) < 0.1f, "a real swing still arrives in under 0.4 s");
    ok(swing(0.12f, 0.5f) > 0.7f, "a small correction comes slowly");
    {
        State s;
        float q[4];
        const float p[3] = {0, 0, 0}, p2[3] = {0.02f, 0, 0};
        yaw(0, q);
        s = step(s, p, q, kFrame, 0.12f);
        for (int i = 2; i < 12; ++i) s = step(s, p2, q, i * kFrame, 0.12f);
        const float at = s.p[0];
        s = step(s, p2, q, 12 * kFrame, 1);
        ok(at < 0.012f && s.p[0] - at < 0.006f, "the trigger let go: no jump");
        for (int i = 13; i < 60; ++i) s = step(s, p2, q, i * kFrame, 1);
        ok(std::fabs(s.p[0] - 0.02f) < 0.001f, "and half a second later the hand's own pose");
    }
    {
        State s;
        const float p[3] = {1, 2, 3}, q[4] = {0, 0, 0, 1}, n[4] = {0, 0, 0, -1};
        s = step(s, p, q, 5, 0.12f);
        ok(s.ok && s.p[0] == 1 && s.q[3] == 1, "the first sample: as located");
        s = step(s, p, n, 5 + kFrame, 0.12f);
        ok(s.q[3] == 1 && s.w < 1e-3f, "the same turn with the other sign: no turn");
        const float far_p[3] = {9, 9, 9};
        ok(step(s, far_p, q, 5 + 90 * kFrame, 0.12f).p[0] == 9, "after a gap: as located");
        ok(step(s, far_p, q, 1, 0.12f).p[0] == 9, "a time that goes back: as located");
        const float opp[4] = {0, 1, 0, 0};
        const State o = step(s, p, opp, 5 + 2 * kFrame, 0.12f);
        ok(std::fabs(o.q[0] * o.q[0] + o.q[1] * o.q[1] + o.q[2] * o.q[2] + o.q[3] * o.q[3] - 1) < 1e-4f, "half a turn at once: still a true turn");
    }
    std::printf(g_bad ? "%d FAILED\n" : "all ok\n", g_bad);
    return g_bad != 0;
}
