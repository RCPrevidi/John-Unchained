#include <cstdio>
#include <initializer_list>
#include <limits>

#include "core/satchel_hang.h"

using namespace rdrvr::satchel_hang;
static int g_bad = 0;
#define CHECK(x) do { if (!(x)) { ++g_bad; std::printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)

static bool true_turn(const float x[3], const float y[3], const float z[3]) {
    const float c[3] = {x[1] * y[2] - x[2] * y[1], x[2] * y[0] - x[0] * y[2], x[0] * y[1] - x[1] * y[0]};
    return std::fabs(len(x) - 1) < 1e-3f && std::fabs(len(y) - 1) < 1e-3f && std::fabs(len(z) - 1) < 1e-3f && std::fabs(dot(x, y)) < 1e-3f && dot(c, z) > 0.999f;
}

static bool upright(const float x[3], const float y[3], const float z[3]) { return true_turn(x, y, z) && y[1] > 0.99999f; }
static void hand(float R[9], float yaw, float up, float cw) {
    const float a = std::sin(yaw), b = std::cos(yaw), c = std::sin(up), d = std::cos(up), e = std::sin(-cw), f = std::cos(cw);
    const float m[9] = {b * f + a * c * e, -b * e + a * c * f, a * d, d * e, d * f, -c, -a * f + b * c * e, a * e + b * c * f, b * d};
    for (int k = 0; k < 9; ++k) R[k] = m[k];
}

int main() {
    const float nan = std::numeric_limits<float>::quiet_NaN(), dt = 1.0f / 72.0f;
    float x[3], y[3], z[3];
    const float D = kPi / 180.0f;
    float R[9], t = 0, t2 = 0;
    {
        for (int a = -170; a <= 180; a += 10) {
            Hang g;
            hand(R, a * D, 0, 0);
            g.step(R, true, 0, dt, x, y, z);
            CHECK(upright(x, y, z) && -z[0] * R[2] - z[2] * R[8] > 0.9999f);
        }
    }
    {
        for (int a = -80; a <= 80; a += 20) {
            hand(R, a * D, 0, 0);
            CHECK(hand_turn(R, true, &t) && std::fabs(wrap(t - a * D)) < 1e-3f);
            hand(R, 0, 0, a * D);
            CHECK(hand_turn(R, true, &t) && std::fabs(wrap(t + a * D)) < 1e-3f && hand_turn(R, false, &t2) && std::fabs(wrap(t - t2)) < 1e-3f);
            hand(R, 0, a * D, 0);
            CHECK(hand_turn(R, true, &t) && std::fabs(wrap(t + a * D)) < 1e-3f && hand_turn(R, false, &t2) && std::fabs(wrap(t + t2)) < 1e-3f);
            float A[9];
            hand(R, 0.3f, a * D, 0.4f), hand(A, 0.3f + 2.0f, a * D, 0.4f);
            CHECK(hand_turn(R, true, &t) && hand_turn(A, true, &t2) && std::fabs(wrap(t2 - t - 2.0f)) < 1e-3f);
        }
    }
    {
        for (int roll = -40; roll <= 40; roll += 20)
            for (int dir = -1; dir <= 1; dir += 2)
                for (int i = 0; i <= 110; ++i) {
                    hand(R, 0.5f, static_cast<float>(dir * i) * D, roll * D);
                    if (!hand_turn(R, true, &t)) CHECK(false);
                    if (i) CHECK(std::fabs(wrap(t - t2)) < 0.06f);
                    t2 = t;
                }
    }
    {
        Hang g;
        hand(R, 0, 0, 0);
        g.step(R, true, 0, dt, x, y, z);
        const float start = g.yaw;
        float most = 0, late = 0;
        for (int i = 1; i <= 72 * 6; ++i) {
            const float r = i < 15 ? 90.0f * static_cast<float>(i) / 15.0f : 90.0f;
            hand(R, 0, 0, r * D);
            g.step(R, true, 0, dt, x, y, z);
            CHECK(upright(x, y, z));
            const float gone = -wrap(g.yaw - start) / D;
            if (i == 15) CHECK(gone > 0.0f && gone < 45.0f);
            if (i < 72 * 2) most = std::fmax(most, gone);
            if (i > 72 * 5) late = std::fmax(late, std::fabs(gone - 90.0f));
        }
        CHECK(most > 95.0f && most < 140.0f);
        CHECK(late < Hang::kSlack / D + 0.5f);
    }
    {
        Hang g;
        for (int i = 0; i < 300; ++i) hand(R, 0, 0, 3 * D * std::sin(i * 0.8f)), g.step(R, true, 0, dt, x, y, z);
        CHECK(std::fabs(wrap(g.yaw - kPi)) < 1e-4f);
    }
    {
        Hang g;
        for (int i = 0; i < 72 * 30; ++i) {
            hand(R, wrap(i * dt * 2.0f), 0, 0);
            g.step(R, true, 0, dt, x, y, z);
            CHECK(upright(x, y, z) && std::fabs(g.goal - g.yaw) < 1.0f && std::fabs(g.yaw) < 4.0f);
            if (g_bad > 5) break;
        }
        CHECK(g.rate > 1.5f && g.rate < 2.5f);
    }
    {
        Hang g;
        for (int i = 0; i < 3000; ++i) {
            hand(R, i % 97 == 0 ? 3.1f : std::sin(i * 0.31f) * 3, std::sin(i * 0.23f) * 3, std::cos(i * 0.17f) * 3);
            const float was = g.yaw, d = i % 50 == 0 ? 3.0f : dt;
            const bool fresh = !g.on;
            g.step(R, i % 2 == 0, 0, d, x, y, z);
            CHECK(upright(x, y, z) && (fresh || std::fabs(wrap(g.yaw - was)) <= Hang::kMaxRate * std::fmin(d, 0.1f) + 1e-3f));
            if (g_bad > 5) break;
        }
        hand(R, 0, 0, kPi);
        CHECK(!hand_turn(R, true, &t));
        const float was = g.yaw;
        const float junk[9] = {nan, nan, nan, nan, nan, nan, nan, nan, nan}, none[9] = {};
        g.step(junk, true, nan, dt, x, y, z);
        CHECK(upright(x, y, z));
        g.step(none, true, 0, nan, x, y, z);
        CHECK(upright(x, y, z) && std::isfinite(was + g.yaw));
        Hang first;
        first.step(junk, true, 0, dt, x, y, z);
        CHECK(upright(x, y, z) && !first.on);
    }
    {
        Hang g, h;
        hand(R, 0.2f, 0, 0);
        g.step(R, true, 0, dt, x, y, z), h.step(R, true, 30 * D, dt, x, y, z);
        CHECK(std::fabs(wrap(h.yaw - g.yaw) - 30 * D) < 1e-4f);
    }
    {
        float at[kThrownPlaces + kUsePlaces][3];
        for (float size : {1.0f, 1.2f, 1.6f})
          for (float length : {0.2f, 0.3f, 1.0f})
            for (int i = 0; i < kThrownPlaces + kUsePlaces; ++i) {
                float p[12];
                place(Shape{size, length}, i < kThrownPlaces, i < kThrownPlaces ? i : i - kThrownPlaces, p);
                for (int k = 0; k < 3; ++k) at[i][k] = p[9 + k];
                CHECK(std::fabs(len(p) - 1) < 1e-5f && p[4] == 1 && std::fabs(len(p + 6) - 1) < 1e-5f && std::fabs(dot(p, p + 6)) < 1e-6f);
                const float cr[3] = {p[1] * p[5] - p[2] * p[4], p[2] * p[3] - p[0] * p[5], p[0] * p[4] - p[1] * p[3]};
                CHECK(dist(cr, p + 6) < 1e-5f);
                CHECK(at[i][0] * -p[6] + at[i][2] * -p[8] > (p[6] != 0 ? 0.160f : 0.044f) * size + 0.01f);
                CHECK(at[i][1] < kKnee * length);
                for (int j = 0; j < i; ++j) CHECK(dist(at[i], at[j]) > 0.08f);
            }
        CHECK(at[1][2] < 0 && at[4][2] < 0 && at[5][2] < 0);
        CHECK(at[9][0] > 0.15f && at[0][0] < -0.15f);
        CHECK(at[1][0] < 0 && dist(at[0], at[1]) < 0.6f * dist(at[9], at[1]));
        CHECK(at[6][2] > 0 && at[7][2] > 0 && at[8][2] > 0);
        float strap[3] = {0.02f, -0.30f, 0}, foot[3] = {0.1f, -0.75f, 0.05f};
        const float rest[3] = {0, kKnee, 0};
        float knee[3] = {0, kKnee, 0}, s2[3] = {0, -0.30f, 0}, f2[3] = {0, -0.75f, 0};
        reshape(strap, {1.2f, 1}), reshape(foot, {1.2f, 1}), reshape(knee, {1, 1}), reshape(s2, {1.2f, 0.3f}), reshape(f2, {1.2f, 0.3f});
        CHECK(dist(knee, rest) < 1e-6f && std::fabs(s2[1] + 0.09f) < 1e-6f && std::fabs(f2[1] + 0.477f) < 1e-5f);
        CHECK(strap[1] == -0.30f && std::fabs(foot[0] - 0.12f) < 1e-6f && std::fabs(foot[1] + 0.806f) < 1e-5f);
        bool shown[10];
        for (bool& s : shown) s = true;
        CHECK(nearest(at, shown, 10, at[6], 0.08f) == 6);
        shown[6] = false;
        CHECK(nearest(at, shown, 10, at[6], 0.07f) == -1);
        const float junk[3] = {nan, 0, 0};
        CHECK(nearest(at, shown, 10, junk, 0.08f) == -1);
    }
    {
        Use u;
        u.reset(true);
        CHECK(!u.step(1.0f, 0.05f, 0) && !u.opened);
        CHECK(!u.step(0.0f, 0.05f, 10));
        CHECK(!u.step(1.0f, 0.05f, 20) && u.opened);
        CHECK(!u.step(1.0f, 0.05f, 100));
        CHECK(u.lid(110) > 0.4f && u.lid(110) < 0.6f);
        CHECK(!u.step(0.0f, 0.60f, 300) && u.lid(300) == 1.0f);
        CHECK(!u.step(0.0f, nan, 310));
        CHECK(u.step(0.0f, 0.10f, 320));
        CHECK(!u.step(0.0f, 0.10f, 330));
    }
    {
        Use u;
        u.reset(false);
        CHECK(!u.pour(0, -1, 0) && !u.pour(0, -1, 1000));
        CHECK(!u.pour(1, 1, 1010) && u.opened);
        CHECK(!u.pour(0, 1, 2000) && !u.pour(0, 0, 3000) && !u.pour(0, 0, 4000));
        CHECK(!u.pour(0, -0.9f, 4010) && !u.pour(0, -0.9f, 4200) && !u.pour(0, 0.5f, 4300));
        CHECK(!u.pour(0, -0.9f, 4400) && !u.pour(0, -0.9f, 4600) && !u.pour(0, nan, 4700));
        CHECK(!u.pour(0, -0.9f, 4800) && !u.pour(0, -0.9f, 5000));
        CHECK(u.pour(0, -0.9f, 5160) && !u.pour(0, -0.9f, 5170));
    }
    std::printf(g_bad ? "satchel_hang: %d FAILED\n" : "satchel_hang: all ok\n", g_bad);
    return g_bad != 0;
}
