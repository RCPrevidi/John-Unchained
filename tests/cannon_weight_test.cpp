#include <cmath>
#include <cstdio>

#include "core/cannon_weight.h"

using namespace rdrvr::cannon;
static int g_bad = 0;
static void check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    g_bad += !ok;
}
struct Gun {
    float yaw = 0.0f, q[5] = {};
    int i = 0;
    void step(float p, float dt) {
        const float late = q[i];
        q[i] = p, i = (i + 1) % 5;
        const float m = std::fabs(late);
        if (m > 0.265f) yaw += (late < 0 ? -1.0f : 1.0f) * 40.0f * (m - 0.265f) / 0.735f * dt;
    }
};
int main() {
    const float dt = 1.0f / 80.0f, sp = 12.0f;
    {
        Gun g;
        Axis a;
        a.reset(0.0f);
        float fastest = 0.0f, most = 0.0f, t_there = -1.0f, first = 0.0f, still = 0.0f;
        for (int i = 0; i < 80 * 8; ++i) {
            const float y0 = g.yaw;
            a.toward(30.0f, g.yaw, sp, dt);
            g.step(push(std::remainder(a.at - g.yaw, 360.0f), kDead, kFullDeg), dt);
            const float v = std::fabs(g.yaw - y0) / dt;
            fastest = std::fmax(fastest, v), most = std::fmax(most, g.yaw);
            if (i == 40) first = g.yaw;
            if (t_there < 0 && g.yaw > 29.0f) t_there = i * dt;
            if (i > 80 * 6) still = std::fmax(still, v);
        }
        std::printf("      30 degrees: there in %.1f s, at most %.1f deg/s, over by %.2f, after 0.5 s %.2f\n", t_there, fastest, most - 30.0f, first);
        check(fastest < 1.4f * sp, "a cannon never turns much faster than CannonTurnSpeed");
        check(t_there > 2.5f && t_there < 5.0f, "30 degrees takes about 3 seconds");
        check(most < 30.3f && std::fabs(g.yaw - 30.0f) < 1.0f, "it stops where the hand points, no swinging past");
        check(first > 0.2f && first < 2.0f, "it starts slowly: under 2 degrees in the first half second");
        check(still < 0.01f, "and then stands still");
    }
    {
        Gun g;
        Axis a;
        a.reset(0.0f);
        float lo = 0.0f, hi = 0.0f;
        for (int i = 0; i < 80 * 6; ++i) {
            a.toward((i / 8) % 2 ? 1.5f : -1.5f, g.yaw, sp, dt);
            g.step(push(a.at - g.yaw, kDead, kFullDeg), dt);
            if (i == 160) check(std::fabs(g.yaw) < 1.0f, "a hand starting to shake: under 1 degree, once"), lo = hi = g.yaw;
            lo = std::fmin(lo, g.yaw), hi = std::fmax(hi, g.yaw);
        }
        check(hi - lo < 0.2f, "a shaking hand (3 degrees, 5 times a second) after 2 s does not move it");
    }
    {
        Axis a;
        a.reset(179.0f);
        for (int i = 0; i < 40; ++i) a.toward(-175.0f, 179.0f, sp, dt);
        check(std::remainder(a.at - 179.0f, 360.0f) > 0.0f, "past 180 it takes the short way");
        a.reset(0.0f);
        for (int i = 0; i < 800; ++i) a.toward(50.0f, 0.0f, sp, dt);
        check(std::fabs(a.at) <= Axis::leash(sp) + 1e-4f && push(a.at, kDead, kFullDeg) < 0.6f, "a barrel at its stop: no wind-up, no full push");
    }
    {
        Axis a;
        a.reset(5.0f);
        a.toward(NAN, 5.0f, sp, dt), a.toward(9.0f, NAN, sp, dt), a.toward(9.0f, 5.0f, 0.0f, dt), a.toward(9.0f, 5.0f, sp, 0.0f), a.move(NAN, 5.0f, sp, dt);
        check(a.at == 5.0f && a.v == 0.0f && push(NAN, kDead, kFullDeg) == 0.0f, "no numbers, no speed, no time: nothing moves");
        for (int i = 0; i < 160; ++i) a.move(1e9f, a.at, sp, dt);
        check(std::fabs(a.v - sp) < 1e-3f, "the stick held full: CannonTurnSpeed");
    }
    {
        bool same = true;
        for (float e = -30.0f; e <= 30.0f; e += 0.37f) {
            const float m = std::fabs(e), p = 0.30f + 0.70f * std::fmin(1.0f, (m - 1.0f) / 9.0f), was = m < 1.0f ? 0.0f : e < 0.0f ? -p : p;
            same = same && std::fabs(was - push(e, 1.0f, 10.0f)) < 1e-6f;
        }
        check(same, "the Gatling's push unchanged");
    }
    std::printf("%s\n", g_bad ? "FAILED" : "all ok");
    return g_bad;
}
