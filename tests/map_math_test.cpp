#include <cstdio>
#include <initializer_list>
#include <limits>

#include "core/map_math.h"

using namespace rdrvr::map_math;
static int g_bad = 0;
#define CHECK(x) do { if (!(x)) { ++g_bad; std::printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)
static bool eq(float a, float b, float e = 1e-3f) { return std::fabs(a - b) <= e; }

int main() {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    {
        const Calib c{0.8f, 1558.0f, -3650.0f};
        float x, y, wx, wz, x2, y2;
        CHECK(c.sane());
        c.to_map(100, 200, &x, &y);
        CHECK(c.to_world(x, y, &wx, &wz) && eq(wx, 100, 0.01f) && eq(wz, 200, 0.01f));
        c.to_map(100, 190, &x2, &y2);
        CHECK(eq(x2, x) && y2 > y);
        CHECK(!Calib{}.sane() && !Calib{}.to_world(1, 1, &wx, &wz));
        CHECK(!(Calib{nan, 1558, -3650}.sane()) && !(Calib{0.8f, nan, -3650}.sane()) && !(Calib{0.8f, 1558, 3650}.sane()));
    }
    {
        float u, v;
        to_picture(-3000, 3000, &u, &v);
        CHECK(eq(u, 0) && eq(v, 0));
        to_picture(3000, kMapBottom, &u, &v);
        CHECK(eq(u, 1) && eq(v, 1));
    }
    for (float a : {0.7f, 1.0f, 1.37f, 2.0f}) {
        const float mid = (kMapTop + kMapBottom) * 0.5f;
        const View w = view_at(0, 2500, -900, a);
        CHECK(std::fabs(w.cx) + w.hw <= 3000.1f && std::fabs(w.cy - mid) + w.hh <= (kMapTop - kMapBottom) * 0.5f + 0.1f && w.hw <= 3000.1f && w.hh <= (kMapTop - kMapBottom) * 0.5f + 0.1f && eq(w.hw / w.hh, a));
        CHECK(eq(w.hw, 3000, 0.5f) || eq(w.hh, (kMapTop - kMapBottom) * 0.5f, 0.5f));
        const View z = view_at(4, 100, 900, a);
        CHECK(eq(z.cx, 100, 0.01f) && eq(z.cy, 900, 0.01f) && z.hw < w.hw / 10);
        const View e = view_at(4, 2999, 2999, a);
        CHECK(eq(e.cx + e.hw, 3000, 0.1f) && eq(e.cy + e.hh, 3000, 0.1f));
        CHECK(eq(view_at(-3, 0, 0, a).hw, w.hw) && eq(view_at(99, 0, 0, a).hw, z.hw) && eq(view_at(nan, 0, 0, a).hw, w.hw));
        const View n = view_at(4, nan, nan, a);
        CHECK(fin(n.cx) && fin(n.cy));
        float px, py, mx, my;
        z.to_page(150, 880, &px, &py);
        z.to_map(px, py, &mx, &my);
        CHECK(eq(mx, 150, 0.01f) && eq(my, 880, 0.01f) && px > 0 && py < 0);
    }
    CHECK(fin(view_at(2, 0, 0, 0).hh) && fin(view_at(2, 0, 0, nan).hh));
    {
        Flick f;
        CHECK(f.step(0.9f) == 1 && f.step(1.0f) == 0 && f.step(0.4f) == 0 && f.step(-0.9f) == 0 && f.step(0.1f) == 0 && f.step(-0.9f) == -1);
        CHECK(f.step(nan) == 0);
    }
    {
        Hold h;
        CHECK(h.step(true, true, 0) == Hold::kNone && h.mine() && h.step(false, true, 100) == Hold::kTap && !h.mine());
        CHECK(h.step(true, true, 1000) == Hold::kNone && h.step(true, true, 1200) == Hold::kNone && h.step(true, true, 1270) == Hold::kOpen);
        CHECK(h.step(true, true, 1500) == Hold::kNone && h.mine() && h.step(false, true, 1600) == Hold::kClose);
        CHECK(h.step(false, true, 1700) == Hold::kNone);
        CHECK(h.step(true, false, 2000) == Hold::kNone && !h.mine() && h.step(true, true, 3000) == Hold::kNone && h.step(false, true, 3100) == Hold::kNone);
        CHECK(h.step(true, true, 4000) == Hold::kNone && h.step(true, true, 4300) == Hold::kOpen && h.step(true, false, 4400) == Hold::kClose);
        CHECK(h.step(true, true, 5000) == Hold::kNone && h.mine() && h.step(false, true, 5100) == Hold::kNone && !h.mine());
        CHECK(h.step(true, true, 6000) == Hold::kNone && h.step(true, false, 6100) == Hold::kNone && h.step(false, true, 6150) == Hold::kNone);
    }
    {
        Page p;
        p.w = 0.2f, p.h = 0.3f, p.c[2] = 1.0f;
        float x = 9, y = 9;
        const float tip[3] = {0.05f, -0.075f, 1.1f}, in[3] = {0, 0, -1}, out[3] = {0, 0, 1}, along[3] = {1, 0, 0}, bad[3] = {nan, 0, -1};
        CHECK(point_at(p, tip, in, 0.3f, &x, &y) && eq(x, 0.5f) && eq(y, -0.5f));
        CHECK(!point_at(p, tip, in, 0.05f, &x, &y) && !point_at(p, tip, out, 0.3f, &x, &y) && !point_at(p, tip, along, 0.3f, &x, &y));
        CHECK(!point_at(p, tip, bad, 0.3f, &x, &y));
        const float off[3] = {0.2f, 0, 1.1f}, through[3] = {0, 0, 0.99f}, behind[3] = {0, 0, 0.9f};
        CHECK(!point_at(p, off, in, 0.3f, &x, &y) && point_at(p, through, in, 0.3f, &x, &y) && eq(x, 0) && !point_at(p, behind, in, 0.3f, &x, &y));
        const float s = std::sqrt(0.5f), slant[3] = {s, 0, -s}, mid[3] = {-0.05f, 0, 1.05f};
        CHECK(point_at(p, mid, slant, 0.3f, &x, &y) && eq(x, 0));
        p.w = 0;
        CHECK(!point_at(p, tip, in, 0.3f, &x, &y));
    }
    {
        const float at[4][2] = {{0, 0}, {0.1f, 0}, {0, 0.15f}, {nan, 0}};
        CHECK(snap(at, 4, 0.09f, 0.01f, 1, 0.1f) == 1 && snap(at, 4, 0.9f, 0.9f, 1, 0.1f) == -1 && snap(at, 0, 0, 0, 1, 0.1f) == -1);
        CHECK(snap(at + 1, 2, 0, 0, 1, 0.1f) == 0 && snap(at + 1, 2, 0, 0, 2, 0.1f) == 1);
        CHECK(snap(at, 4, nan, 0, 1, 0.1f) == -1);
    }
    CHECK(eq(heading(0, -1), 0) && eq(heading(1, 0), kPi / 2) && eq(std::fabs(heading(0, 1)), kPi) && heading(0, 0) == 0 && heading(nan, 1) == 0);
    {
        Page f;
        const float r[3] = {1, 0, 0}, u[3] = {0, 0, -1};
        for (int k = 0; k < 3; ++k) f.r[k] = r[k], f.u[k] = u[k];
        CHECK(eq(face_turn(f, 9), 0));
        const float re[3] = {0, 0, 1}, ue[3] = {1, 0, 0};
        for (int k = 0; k < 3; ++k) f.r[k] = re[k], f.u[k] = ue[k];
        CHECK(eq(face_turn(f, 9), -kPi / 2));
        const float rn[3] = {1, 0, 0}, un[3] = {0, 1, 0};
        for (int k = 0; k < 3; ++k) f.r[k] = rn[k], f.u[k] = un[k];
        CHECK(face_turn(f, 1.25f) == 1.25f);
    }
    {
        Page p;
        p.r[0] = -1, p.o[2] = -1, p.c[0] = -0.12f, p.c[1] = -0.003f, p.c[2] = -0.007f, p.w = 0.225f, p.h = 0.306f;
        const Page t = turn_page(p);
        CHECK(eq(t.r[0], -1) && eq(t.u[1], 1) && eq(t.o[2], -1) && eq(t.w, 0.306f) && eq(t.h, 0.225f) && eq(t.c[0], -0.197f) && eq(t.c[1], 0) && eq(t.c[2], -0.007f));
        const float clip[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, -0.12f, 0.194f, -0.01f}, corner[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, -0.24f, 0.194f, 0};
        float q[12];
        compose(kBoardTurn, clip, q);
        CHECK(eq(q[9], 0) && eq(q[10], 0) && eq(q[11], -0.01f));
        compose(kBoardTurn, corner, q);
        CHECK(eq(q[9], 0) && eq(q[10], 0.12f));
        const float *a = kBoardTurn, z[3] = {a[1] * a[5] - a[2] * a[4], a[2] * a[3] - a[0] * a[5], a[0] * a[4] - a[1] * a[3]};
        CHECK(eq(z[0], a[6]) && eq(z[1], a[7]) && eq(z[2], a[8]));
        const float c0[3] = {-0.208f, 0.175f, -0.014f}, to[3] = {-0.07f, 0.185f, -0.014f}, mid[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, -0.208f, 0.175f, -0.014f},
                    hinge[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, -0.242f, 0.175f, -0.014f};
        float k[12];
        compass_fit(c0, to, 2.0f, k);
        compose(k, mid, q);
        CHECK(eq(q[9], to[0]) && eq(q[10], to[1]) && eq(q[11], to[2]) && eq(std::hypot(q[0], q[1], q[2]), 2));
        compose(k, hinge, q);
        CHECK(eq(q[9], to[0]) && eq(q[10], to[1] + 0.068f));
    }
    {
        const float w = 0.306f, h = 0.225f;
        Glass g;
        const float lens[3] = {g.x * w / 2, g.y * h / 2, 0.02f}, grip[3] = {lens[0] + 0.07f, lens[1] - 0.07f, 0.0f}, off[3] = {-0.1f, 0.08f, 0},
                    high[3] = {lens[0], lens[1], 0.2f}, bad[3] = {nan, 0, 0};
        CHECK(g.near_it(lens, w, h) && g.near_it(grip, w, h) && !g.near_it(off, w, h) && !g.near_it(high, w, h) && !g.near_it(bad, w, h));
        CHECK(!g.step(true, true, off, w, h) && !g.step(true, true, lens, w, h));
        CHECK(!g.step(false, true, lens, w, h) && g.step(true, true, grip, w, h));
        const float x0 = g.x, y0 = g.y, moved[3] = {grip[0] - 0.05f, grip[1] + 0.03f, 0.05f}, wild[3] = {5, -5, 0};
        CHECK(eq(x0, 0.6f) && eq(y0, -0.4f) && g.step(true, true, moved, w, h) && eq(g.x, x0 - 0.1f / w) && eq(g.y, y0 + 0.06f / h));
        const float x1 = g.x;
        CHECK(!g.step(true, true, bad, w, h) && g.x == x1 && !g.step(true, true, moved, w, h));
        g.step(false, true, moved, w, h);
        CHECK(g.step(true, true, moved, w, h) && g.step(true, true, wild, w, h) && g.x == 1 && g.y == -1 && !g.step(false, true, wild, w, h) && g.x == 1);
        const View v = view_at(0, 0, 0, w / h), l = lens_view(v, 0.3f, -0.2f, 0, w);
        float mx, my;
        v.to_map(0.3f, -0.2f, &mx, &my);
        CHECK(eq(l.cx, mx) && eq(l.cy, my) && l.hw == l.hh && eq(l.hw / Glass::kR, v.hw / (w / 2) / 2.5f, 1.0f));
        CHECK(lens_view(v, 0, 0, 3, w).hw < l.hw / 4 && lens_view(v, 0, 0, 99, w).hw == lens_view(v, 0, 0, 3, w).hw && fin(lens_view(v, 0, 0, nan, w).hw));
    }
    CHECK(!prompt_may_be_x("GENERIC.USE", 11) && prompt_may_be_x("GENERIC.USE2", 12) && prompt_may_be_x("GENERIC.USE", 10) && prompt_may_be_x(nullptr, 11));
    {
        float x, y;
        turn_cw(0, 1, kPi / 2, &x, &y);
        CHECK(eq(x, 1) && eq(y, 0));
        const float h2 = std::sqrt(0.5f);
        const float k[14] = {0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, -h2, -h2};
        float p[12], w[12];
        key_pose(k, 2, 99, p);
        CHECK(eq(p[0], 0) && eq(p[1], 1) && eq(p[3], -1) && eq(p[8], 1) && eq(p[9], 1));
        key_pose(k, 2, 0.5f / 30, p);
        CHECK(eq(p[0], h2) && eq(p[1], h2) && eq(p[9], 0.5f));
        key_pose(k, 2, nan, p);
        CHECK(eq(p[0], 1) && eq(p[9], 0));
        const float zero[7] = {};
        key_pose(zero, 1, 0, p);
        CHECK(eq(p[0], 1) && eq(p[4], 1) && eq(p[8], 1));
        key_pose(nullptr, 0, 0, p);
        CHECK(eq(p[0], 1));
        key_pose(k, 2, 99, p);
        const float in[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 2, 0, 0};
        compose(p, in, w);
        CHECK(eq(w[0], 0) && eq(w[1], 1) && eq(w[9], 1) && eq(w[10], 2));
    }
    CHECK(icon_cell(2) == 0 && icon_cell(59) == 57 && icon_cell(75) == 58 && icon_cell(136) == 119 && icon_cell(228) == 211 && icon_cell(272) == 255);
    CHECK(icon_shown(true, 3, 1, 0.0f, 0x3400) && icon_shown(true, 0, 3, 0.0f, 0x3480) && icon_shown(true, 0, 2, 1.0f, 0x3400));
    CHECK(!icon_shown(true, 0, 2, 0.0f, 0x3400) && !icon_shown(false, 3, 3, 1.0f, 0) && !icon_shown(true, 3, 1, 1.0f, 0x4) && !icon_shown(true, 0, 2, NAN, 0));
    CHECK(icon_cell(1) == -1 && icon_cell(60) == -1 && icon_cell(74) == -1 && icon_cell(273) == -1 && icon_cell(-5) == -1);
    std::printf(g_bad ? "%d FAILED\n" : "all ok\n", g_bad);
    return g_bad ? 1 : 0;
}
