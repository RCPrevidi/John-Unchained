#include <cstdio>
#include <cstring>
#include <limits>

#include "core/scope_lens.h"

using namespace rdrvr::scope;
static int g_bad = 0;
static void ok(bool v, const char* what) {
    if (what || !v) std::printf("%s  %s\n", v ? "ok  " : "FAIL", what ? what : "carry refused");
    if (!v) ++g_bad;
}

int main() {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    ok(in_zone(0.05f, 0.01f, 3, 0.15f, 0.04f, 15), "behind the eyepiece, looking along it");
    ok(!in_zone(-0.05f, 0.01f, 3, 0.15f, 0.04f, 15), "in front of the eyepiece: no");
    ok(!in_zone(0.05f, 0.05f, 3, 0.15f, 0.04f, 15), "beside it: no");
    ok(!in_zone(0.05f, 0.01f, 40, 0.15f, 0.04f, 15), "looking elsewhere: no");
    ok(!in_zone(nan, 0, 0, 1, 1, 90) && !in_zone(0, nan, 0, 1, 1, 90) && !in_zone(0, 0, nan, 1, 1, 90), "not a number: no");

    const float t5 = lens_tan(0.04f, 0.05f, 4, 0.05f), t10 = lens_tan(0.04f, 0.10f, 4, 0.05f);
    ok(std::fabs(t5 - 0.1f) < 1e-5f, "4 cm lens at 5 cm, 4x: half tangent 0.1");
    ok(std::fabs(t10 * 2 - t5) < 1e-5f, "twice as far: half the field, the same magnification");
    ok(std::fabs(lens_tan(0.04f, 0.10f, 8, 0.05f) * 2 - t10) < 1e-5f, "twice the magnification: half the field");
    ok(lens_tan(0.04f, 0.0f, 4, 0.05f) == t5 && lens_tan(0.04f, nan, 4, 0.05f) == t5, "an eye in the lens, or not a number: as at the closest");
    const float odd[] = {lens_tan(nan, 1, 4, 0.05f), lens_tan(1e9f, 0.1f, nan, nan), lens_tan(0.04f, 1e9f, 30, 0.05f), lens_tan(-1, -1, 0, -1)};
    bool in = true;
    for (float o : odd) in = in && o >= 0.004f && o <= 1.0f;
    ok(in, "nonsense: still a field that can be drawn");

    auto space = [](float x, float turn, float scale) {
        Space s;
        const float c = std::cos(turn) * scale, n = std::sin(turn) * scale;
        const float o[3] = {-800.0f + x, 17.0f, 3700.0f}, ax[3][3] = {{c, 0, -n}, {0, scale, 0}, {n, 0, c}};
        std::memcpy(s.o, o, sizeof(o));
        std::memcpy(s.ax, ax, sizeof(ax));
        s.ok = true;
        return s;
    };
    auto at = [](const Space& s, const float* l, float* w) {
        for (int k = 0; k < 3; ++k) w[k] = s.o[k] + l[0] * s.ax[0][k] + l[1] * s.ax[1][k] + l[2] * s.ax[2][k];
    };
    const float held[3] = {0.05f, 1.5f, -0.4f}, eye_l[3] = {0.03f, 1.55f, -0.3f};
    float x = 0.0f, worst = 0.0f, raw = 0.0f;
    Space was = space(0, 0, 1);
    for (int i = 1; i < 200; ++i) {
        x += 13.6f * (i % 3 ? 0.0125f : 0.0180f);
        const Space now = space(x, 0.002f * i, 1);
        float g[3], e[3], c[3] = {};
        at(was, held, g);
        at(now, eye_l, e);
        ok(carry(was, now, g, false, c), nullptr);
        const float want = std::sqrt(0.0004f + 0.0025f + 0.01f);
        const float dc = std::sqrt((c[0] - e[0]) * (c[0] - e[0]) + (c[1] - e[1]) * (c[1] - e[1]) + (c[2] - e[2]) * (c[2] - e[2]));
        const float dr = std::sqrt((g[0] - e[0]) * (g[0] - e[0]) + (g[1] - e[1]) * (g[1] - e[1]) + (g[2] - e[2]) * (g[2] - e[2]));
        worst = std::fmax(worst, std::fabs(dc - want)), raw = std::fmax(raw, std::fabs(dr - want));
        was = now;
    }
    ok(raw > 0.05f && worst < 0.002f, "on a train: the gun carried on keeps its place at the eye (left where it was: many cm off)");
    float v[3] = {};
    const float fwd[3] = {0, 0, -1};
    ok(carry(space(0, 0, 1), space(5, 1.5707963f, 1), fwd, true, v) && std::fabs(v[0] + 1) < 1e-4f && std::fabs(v[2]) < 1e-4f, "a direction turns, and is not moved");
    float p1[3] = {}, p0[3];
    at(space(0, 0.3f, 2), held, p0);
    ok(carry(space(0, 0.3f, 2), space(0, 0.3f, 2), p0, false, p1) && std::fabs(p1[0] - p0[0]) < 1e-3f && std::fabs(p1[1] - p0[1]) < 1e-3f, "the world scale, standing still: the same place");
    float keep[3] = {7, 7, 7};
    Space none, flat = space(0, 0, 1), bad = space(nan, 0, 1);
    flat.ax[1][1] = 0.0f;
    ok(!carry(none, was, held, false, keep) && !carry(was, none, held, false, keep) && !carry(flat, was, held, false, keep) &&
           !carry(was, bad, held, false, keep) && !carry(bad, was, held, false, keep) && keep[0] == 7, "no space, a flat one, not a number: refused, nothing written");

    ok(lens_seen(0.10f, 0.007f, 12, 0.9f, 50, false) && lens_seen(0.02f, 0.02f, 70, 0.9f, 50, false), "an eye at the eyepiece");
    ok(lens_seen(0.55f, 0.15f, 25, 0.9f, 50, false) && lens_seen(0.30f, 0.30f, 40, 0.9f, 50, false), "the rifle at arm's length, held off to a side");
    ok(!lens_seen(0.95f, 0.0f, 0, 0.9f, 50, false) && lens_seen(0.95f, 0.0f, 0, 0.9f, 50, true) && !lens_seen(1.01f, 0.0f, 0, 0.9f, 50, true), "farther than the reach: no; it stays 10 cm longer");
    ok(!lens_seen(0.30f, 0.40f, 10, 0.9f, 50, false) && lens_seen(0.30f, 0.40f, 10, 0.9f, 50, true), "seen too much from the side: no; it stays 8 degrees longer");
    ok(!lens_seen(-0.05f, 0.0f, 0, 0.9f, 50, true) && !lens_seen(0.4f, 0.0f, 90, 0.9f, 50, true), "in front of the eyepiece, or the head turned away: no");
    ok(!lens_seen(nan, 0, 0, 1, 50, true) && !lens_seen(0.3f, nan, 0, 1, 50, true) && !lens_seen(0.3f, 0, nan, 1, 50, true) && !lens_seen(0.3f, 0.1f, 0, nan, 50, true) &&
           !lens_seen(0.3f, 0.1f, 0, 1, nan, true), "not a number: no");
    {
        bool shown = false;
        int changes = 0, zone_changes = 0;
        bool zone = false;
        for (int i = 0; i < 900; ++i) {
            const float s1 = std::sin(i * 0.05f), s2 = std::sin(i * 0.031f + 1);
            const float along = 0.40f + 0.25f * s1, across = 0.10f + 0.10f * s2, view = 20 + 18 * s2;
            const bool n = lens_seen(along, across, view, 0.9f, 50, shown), z = in_zone(along, across, view, 0.30f, 0.08f, 25);
            changes += n != shown, shown = n;
            zone_changes += z != zone, zone = z;
        }
        ok(changes == 1 && zone_changes > 5, "a rifle moved about at 15 to 65 cm: in once and it stays (the old zone: in and out)");
    }
    const bool both[2] = {true, true}, left[2] = {true, false}, right[2] = {false, true}, none2[2] = {false, false};
    const float mid[2] = {0.032f, 0.031f}, to_r[2] = {0.055f, 0.010f};
    ok(lens_eye(none2, mid, 1) == -1 && lens_eye(left, to_r, 1) == 0 && lens_eye(right, mid, 0) == 1, "the one eye that sees it, or none");
    ok(lens_eye(both, mid, -1) == 1 && lens_eye(both, mid, 0) == 0 && lens_eye(both, mid, 1) == 1, "both: the nearer the axis, no trade over a millimetre");
    ok(lens_eye(both, to_r, 0) == 1, "the rifle brought to the other eye: that one");
    ok(lens_other(0.5f) == 1 && lens_other(0.10f) == 0 && lens_other(0.30f) > 0.4f && lens_other(0.30f) < 0.8f && lens_other(nan) == 0, "the other eye: with it at arm's length, not at the eyepiece");

    Lens l;
    ok(l.go(-1, 1, true, 0.5f) == 0 && l.eye == -1 && l.q() == 0, "nobody at the lens");
    ok(l.go(1, 1, false, 0.5f) == 1 && l.eye == 1 && l.q() == 0, "an eye comes: the pass starts, nothing shown yet");
    for (int i = 0; i < 10; ++i) l.go(1, 1, false, 0.5f);
    ok(l.q() == 0, "no picture arrived: still nothing shown");
    l.go(1, 0.2f, true, 0.4f);
    ok(l.a[1] > 0.39f && l.a[1] < 0.41f && l.a[0] == 0.2f, "a picture: it fades in, the other eye's to its share");
    for (int i = 0; i < 10; ++i) l.go(1, 1, true, 0.4f);
    ok(l.a[1] == 1.0f && l.a[0] == 1.0f, "all the way, no further");
    ok(l.go(0, 1, true, 0.6f) == 0 && l.eye == 0 && l.a[0] == 1.0f && l.a[1] == 1.0f, "the eyes trade places at arm's length: nothing to be seen of it");
    l.go(0, 0, true, 0.6f);
    ok(l.a[0] == 1.0f && l.a[1] > 0.39f && l.a[1] < 0.41f, "closer: the other eye's fades out");
    l.go(0, 0, true, 0.6f);
    ok(l.go(1, 0, true, 0.25f) == 0 && l.eye == 1 && l.a[1] == 0.25f && l.a[0] == 0.75f, "at the eyepiece, the other eye: one out as the other comes in");
    int out = 0;
    for (int i = 0; i < 20 && !out; ++i) out = l.go(-1, 0, true, 0.2f);
    ok(out == -1 && l.eye == -1 && l.q() == 0, "away: out, then nobody has it");
    l.go(0, 0, true, 0.5f), l.go(0, 0, true, 0.5f), l.go(-1, 0, true, 0.2f);
    const float half = l.q();
    l.go(0, 0, true, 0.2f);
    ok(half > 0.0f && half < 0.5f && l.eye == 0 && l.q() > half, "back before it was gone: it comes back from where it was");
    l.go(0, nan, true, nan);
    l.go(0, -3, true, -3.0f);
    ok(l.q() > half && l.q() <= 1.0f && l.a[1] == 0.0f, "a bad step or share changes nothing");
    Lens m;
    ok(m.go(2, 1, true, 1.0f) == 0 && m.go(7, 1, true, 1.0f) == 0 && m.eye == -1, "both eyes (binoculars) or nonsense: not the lens's");
    std::printf(g_bad ? "%d FAILED\n" : "all ok\n", g_bad);
    return g_bad != 0;
}
