#include <cmath>
#include <cstdio>
#include <initializer_list>

#include "core/wall_hand.h"

using namespace rdrvr;
static int g_bad = 0;
static void check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    g_bad += !ok;
}
static float d3(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static bool rotation(const float* R) {
    float x[3], y[3], z[3];
    for (int k = 0; k < 3; ++k) x[k] = R[k * 3], y[k] = R[k * 3 + 1], z[k] = R[k * 3 + 2];
    const float c[3] = {x[1] * y[2] - x[2] * y[1], x[2] * y[0] - x[0] * y[2], x[0] * y[1] - x[1] * y[0]};
    return std::fabs(d3(x, x) - 1) < 1e-3 && std::fabs(d3(y, y) - 1) < 1e-3 && std::fabs(d3(z, z) - 1) < 1e-3 && std::fabs(d3(c, z) - 1) < 1e-3;
}
static bool turn_ok(bool right, const float n[3], const float R[9], float up_min) {
    float o[9];
    wall_hand::palm_turn(right, n, R, o);
    const float s = right ? -1.0f : 1.0f, palm[3] = {s * o[0], s * o[3], s * o[6]};
    return rotation(o) && std::fabs(d3(palm, n) + 1) < 1e-3 && -o[5] >= up_min;
}

int main() {
    {
        const float p[3][3] = {{0, 0, -1}, {0.06f, 0, -1}, {0, 0.06f, -1}}, out[3] = {0, 0.3f, 1};
        const float q[3][3] = {{0, 0, -1}, {0, 0.06f, -1}, {0.06f, 0, -1}};
        float n[3];
        check(wall_hand::facing(p, out, n) && n[2] > 0.999f, "three points on a wall: it faces the hand");
        check(wall_hand::facing(q, out, n) && n[2] > 0.999f, "the same, the other way round");
        const float line[3][3] = {{0, 0, 0}, {1, 0, 0}, {2, 0, 0}}, same[3][3] = {}, nan3[3][3] = {{NAN, 0, 0}, {1, 0, 0}, {0, 1, 0}};
        check(!wall_hand::facing(line, out, n) && !wall_hand::facing(same, out, n) && !wall_hand::facing(nan3, out, n), "in a line, all the same, no number: refused");
        const float edge[3][3] = {{0, 0, 0}, {0, 0, 1}, {0, 1, 0.3f}}, oz[3] = {0, 0, 1};
        check(!wall_hand::facing(edge, oz, n), "edge-on: refused");
    }
    const float I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    const float down[9] = {0, 1, 0, 1, 0, 0, 0, 0, -1};
    const float wall[3] = {0, 0, 1}, side[3] = {1, 0, 0}, top[3] = {0, 1, 0}, ceil[3] = {0, -1, 0}, slope[3] = {0, 0.5f, 0.866f};
    bool walls = true, flats = true;
    for (bool r : {false, true})
        for (const float* R : {I, down}) {
            for (const float* n : {wall, side, slope}) {
                const float m[3] = {-n[0], -n[1], -n[2]};
                walls = walls && turn_ok(r, n, R, 0.3f) && turn_ok(r, m, R, 0.3f);
            }
            flats = flats && turn_ok(r, top, R, -1.01f) && turn_ok(r, ceil, R, -1.01f);
        }
    check(walls, "walls all round, both hands, also palm away: palm on it, fingers up, a true rotation");
    check(flats, "tops and ceilings: palm on it, a true rotation");
    {
        float o[9];
        wall_hand::palm_turn(true, wall, I, o, 0.2f);
        const float palm[3] = {-o[0], -o[3], -o[6]}, f[3] = {-o[2], -o[5], -o[8]};
        check(rotation(o) && std::fabs(d3(palm, wall) + std::cos(0.2f)) < 1e-3 && std::fabs(d3(f, wall) - std::sin(0.2f)) < 1e-3,
              "tilted: the knuckles off the wall by the angle, a true rotation");
    }
    {
        float o[9];
        const float zero[3] = {0, 0, 0}, bad[3] = {NAN, 0, 0};
        wall_hand::palm_turn(true, zero, I, o);
        const bool a = rotation(o);
        wall_hand::palm_turn(true, bad, I, o);
        check(a && rotation(o), "no facing at all: the controller's turn kept");
    }
    for (int s = 0; s < 2; ++s) {
        for (double h : {0.010, double(wall_hand::kPalmOff), 0.018}) {
            const double W[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
            const double sx = s ? -1.0 : 1.0;
            const double ti = wall_hand::kTilt, n[3] = {-sx * std::cos(ti), -std::sin(ti), 0}, pt[3] = {-n[0] * h, -n[1] * h, 0};
            JohnHand::Quat q[JohnHand::kJointCount];
            double gap[4], a[15][3], b[15][3], r[15];
            wall_hand::claw(static_cast<JohnHand::Side>(s), W, pt, n, q, gap);
            JohnContact::HandCapsules(static_cast<JohnHand::Side>(s), W, q, a, b, r);
            bool tips = true, through = false, bent = true;
            for (int f = 0; f < 4; ++f) {
                tips = tips && std::fabs(gap[f]) < 0.004;
                double arch = 0;
                for (int k = 0; k < 3; ++k) arch += (a[f * 3 + 1][k] - pt[k]) * n[k];
                bent = bent && arch > 0.030;
                for (int j = f * 3; j < f * 3 + 3; ++j) {
                    double z = 0;
                    for (int k = 0; k < 3; ++k) z += (b[j][k] - pt[k]) * n[k];
                    through = through || z - r[j] < -0.004;
                }
#ifdef DUMP
                std::printf("   side %d h %.3f finger %d: gap %.1f mm, middle joint %.1f mm up, tip %.1f mm\n", s, h, f, gap[f] * 1000, arch * 1000,
                            ((b[f * 3 + 2][0] - pt[0]) * n[0] + (b[f * 3 + 2][1] - pt[1]) * n[1]) * 1000);
#endif
            }
            char t[128];
            std::snprintf(t, sizeof(t), "%s hand, the wrist %.0f mm off: tips on the wall, none through it, arched", s ? "right" : "left", h * 1000);
            check(tips && !through && bent, t);
        }
    }
    std::printf("%s\n", g_bad ? "FAILED" : "all ok");
    return g_bad;
}
