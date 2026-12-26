#include <cstdio>
#include <limits>

#include "core/horse_hold.h"

using namespace rdrvr::horse_hold;
static int g_bad = 0;
#define CHECK(x) do { if (!(x)) { ++g_bad; std::printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)

static Frame facing(float deg, float x, float y, float z) {
    const float h = deg * 0.0174532925f, s = std::sin(h), c = std::cos(h);
    const float r[3] = {c, 0, -s}, u[3] = {0, 1, 0}, b[3] = {s, 0, c}, p[3] = {x, y, z};
    Frame f;
    CHECK(make_frame(r, u, b, p, &f));
    return f;
}

int main() {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    {
        for (float d = -180.0f; d <= 180.0f; d += 30.0f) {
            const Frame f = facing(d, 100.0f, 5.0f, -40.0f);
            const float w[3] = {101.2f, 6.1f, -39.5f};
            float l[3], b[3];
            to_local(f, w, l), to_world(f, l, b);
            CHECK(dist(w, b) < 1e-3f);
            CHECK(std::fabs(f.f[0] + std::sin(d * 0.0174532925f)) < 1e-5f && std::fabs(f.f[2] + std::cos(d * 0.0174532925f)) < 1e-5f);
        }
        const float x[3] = {1, 0, 0}, y[3] = {0, 1, 0}, z[3] = {0, 0, 1}, mz[3] = {0, 0, -1}, o[3] = {}, bad[3] = {nan, 0, 0}, up_side[3] = {0, 0, 1}, ny[3] = {0, -1, 0};
        Frame f;
        CHECK(make_frame(x, y, z, o, &f));
        CHECK(!make_frame(x, y, mz, o, &f));
        CHECK(!make_frame(o, o, o, o, &f));
        CHECK(!make_frame(bad, y, z, o, &f));
        CHECK(!make_frame(x, y, z, bad, &f));
        CHECK(!make_frame(x, up_side, ny, o, &f));
        CHECK(!make_frame(x, x, z, o, &f));
    }
    {
        float p[3] = {0.5f, 1.18f, 0.0f}, q[3];
        CHECK(std::fabs(nearest(p, q) - 0.2f) < 1e-3f && std::fabs(q[0] - 0.30f) < 1e-3f);
        p[0] = -0.5f;
        CHECK(std::fabs(nearest(p, q) - 0.2f) < 1e-3f && std::fabs(q[0] + 0.30f) < 1e-3f);
        p[0] = 0.1f;
        CHECK(nearest(p, q) == 0.0f && std::fabs(q[0] - 0.30f) < 1e-3f);
        p[0] = 0.0f;
        CHECK(nearest(p, q) == 0.0f && std::isfinite(q[0] + q[1] + q[2]) && std::fabs(q[1] - 1.48f) < 1e-3f);
        const float neck[3] = {0.25f, 1.7f, 0.93f}, far_off[3] = {5.0f, 1.0f, 0.0f};
        CHECK(nearest(neck, q) < 0.12f);
        CHECK(nearest(far_off, q) > 4.0f);
        CHECK(at_horn(kHorn));
        const float rump[3] = {0.0f, 1.5f, -0.6f}, near_horn[3] = {0.2f, 1.55f, 0.25f};
        CHECK(!at_horn(rump) && at_horn(near_horn));
        CHECK(nearest(kHorn, q) < 0.05f);
    }
    {
        const float flank[3] = {0.30f, 1.18f, 0.0f}, left[3] = {-0.30f, 1.18f, 0.0f}, back[3] = {0.0f, 1.48f, -0.3f}, axis[3] = {0.0f, 1.18f, 0.0f};
        const float junk[3] = {nan, nan, nan};
        float n[3], w[3];
        normal(flank, n);
        CHECK(n[0] > 0.999f);
        turn(facing(90.0f, 5, 5, 5), n, w);
        CHECK(std::fabs(len(w) - 1.0f) < 1e-4f && std::fabs(w[2] + 1.0f) < 1e-3f);
        normal(left, n);
        CHECK(n[0] < -0.999f);
        normal(back, n);
        CHECK(n[1] > 0.999f);
        normal(axis, n);
        CHECK(std::fabs(len(n) - 1.0f) < 1e-4f);
        normal(junk, n);
        CHECK(n[1] == 1.0f);
    }
    {
        Speed s;
        float p[3] = {};
        for (int i = 0; i < 60; ++i) {
            p[0] = static_cast<float>(i / 2 * 2) * 0.011f * 12.0f;
            s.see(p, i * 11.0);
        }
        CHECK(std::fabs(s.level() - 12.0f) < 3.1f);
        const float before = s.level();
        p[0] += 900.0f;
        s.see(p, 60 * 11.0 + 40.0);
        CHECK(s.level() == before);
        s.see(p, 5000.0);
        CHECK(s.level() == 0.0f);
    }
    {
        for (int with = 0; with < 2; ++with) {
            float john[3] = {0.8f, 0, 0}, worst = 0.0f;
            const float dt = 1.0f / 72.0f, carry[3] = {0, 0, with ? -12.0f : 0.0f};
            for (int i = 1; i < 200; ++i) {
                const float hz = -12.0f * dt * static_cast<float>(i), age = 0.011f;
                const float target[3] = {0.8f, 0, hz + 12.0f * age};
                float v[3];
                drive(john, target, carry, age, 0.10f, 3.0f, v);
                for (int k = 0; k < 3; ++k) john[k] += v[k] * dt;
                worst = std::fmax(worst, std::fabs(john[2] - hz));
            }
            if (with) CHECK(worst < 0.25f);
            else CHECK(worst > 2.0f);
        }
        const float at[3] = {1, 2, 3}, none[3] = {};
        float v[3];
        drive(at, at, none, 0.0f, 0.1f, 3.0f, v);
        CHECK(len(v) == 0.0f);
        const float away[3] = {100, 2, 3};
        drive(at, away, none, 0.0f, 0.1f, 3.0f, v);
        CHECK(std::fabs(len(v) - 3.0f) < 1e-3f);
    }
    {
        const float from[3] = {0.75f, 0.1f, 0.3f};
        float a[3], b[3];
        swing(from, 0.0f, a);
        CHECK(dist(a, from) < 1e-5f);
        for (int i = 1; i <= 50; ++i) {
            swing(from, i / 50.0f, b);
            CHECK(dist(a, b) < 0.07f && b[1] >= from[1] - 1e-5f);
            if (b[1] < 0.35f) CHECK(b[0] > 0.6f);
            for (int k = 0; k < 3; ++k) a[k] = b[k];
        }
        CHECK(dist(b, kSeat) < 1e-5f);
        swing(from, nan, b);
        CHECK(dist(b, from) < 1e-5f);
    }
    {
        const float in[][3] = {{0, 0, 0}, {0.7f, 0, 0}, {-0.7f, 0, 0.5f}, {0, 0, 1.6f}, {0, 0, -1.5f}, {0, 2, 0}, {0.5f, 0, 1.4f}};
        const float out[][3] = {{0.8f, 0, 0}, {-0.8f, 0, 0.9f}, {0, 0, 1.75f}, {0, 0, -1.65f}, {0.6f, 0, 1.5f}, {nan, 0, 0}, {0, 0, nan}};
        for (const auto& p : in) CHECK(!clear_of(p));
        for (const auto& p : out) CHECK(clear_of(p));
    }
    {
        Mount m;
        CHECK(!m.step(false, true, 0.0));
        CHECK(!m.step(true, true, 10.0));
        CHECK(!m.step(true, false, 100.0));
        CHECK(m.step(true, true, 110.0));
        CHECK(!m.step(true, true, 120.0));
        CHECK(!m.step(false, true, 130.0));
        CHECK(!m.step(true, true, 140.0));
        CHECK(m.step(true, true, 210.0));
    }
    std::printf(g_bad ? "horse_hold: %d FAILED\n" : "horse_hold: all ok\n", g_bad);
    return g_bad != 0;
}
