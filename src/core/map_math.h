#pragma once

#include <cmath>
#include <cstring>

namespace rdrvr::map_math {

constexpr float kPi = 3.14159265f;
constexpr float kMapHalf = 3000.0f;
constexpr float kPicW = 7152.0f, kPicH = 5208.0f;
constexpr float kMapTop = kMapHalf, kMapBottom = kMapHalf - 2.0f * kMapHalf * kPicH / kPicW;

inline bool fin(float a) { return std::isfinite(a); }
inline float clampf(float v, float lo, float hi) { return !(v > lo) ? lo : v > hi ? hi : v; }

struct Calib {
    float scale = 0.0f, ox = 0.0f, oz = 0.0f;
    void to_map(float wx, float wz, float* mx, float* my) const { *mx = (wx + ox) * scale, *my = -(wz + oz) * scale; }
    bool to_world(float mx, float my, float* wx, float* wz) const {
        if (!(std::fabs(scale) > 1e-6f)) return false;
        *wx = mx / scale - ox, *wz = -my / scale - oz;
        return true;
    }
    bool sane() const {
        if (!fin(scale) || !fin(ox) || !fin(oz) || scale < 0.3f || scale > 3.0f) return false;
        float x, y;
        to_map(-2204.0f, 2605.0f, &x, &y);
        return std::hypot(x + 517.0f, y - 836.0f) < 150.0f;
    }
};

inline void to_picture(float mx, float my, float* u, float* v) {
    *u = (mx + kMapHalf) / (2.0f * kMapHalf);
    *v = (kMapTop - my) / (kMapTop - kMapBottom);
}

struct View {
    float cx = 0, cy = 0, hw = 1, hh = 1;
    void to_page(float mx, float my, float* px, float* py) const { *px = (mx - cx) / hw, *py = (my - cy) / hh; }
    void to_map(float px, float py, float* mx, float* my) const { *mx = cx + px * hw, *my = cy + py * hh; }
};
constexpr int kZooms = 5;
constexpr float kZoomStep = 1.8f;

inline View view_at(float zoom, float jx, float jy, float aspect) {
    if (!fin(aspect) || aspect < 0.1f || aspect > 10.0f) aspect = 1.0f;
    const float mw = kMapHalf, mh = (kMapTop - kMapBottom) * 0.5f, my = (kMapTop + kMapBottom) * 0.5f;
    const float whole = mw < mh * aspect ? mw : mh * aspect;
    View w;
    w.hw = whole / std::pow(kZoomStep, clampf(zoom, 0.0f, static_cast<float>(kZooms - 1)));
    w.hh = w.hw / aspect;
    w.cx = !fin(jx) || w.hw >= mw ? 0.0f : clampf(jx, -mw + w.hw, mw - w.hw);
    w.cy = !fin(jy) || w.hh >= mh ? my : clampf(jy, my - mh + w.hh, my + mh - w.hh);
    return w;
}

struct Flick {
    bool away = false;
    int step(float y) {
        if (!fin(y)) return 0;
        if (away) {
            if (std::fabs(y) < 0.3f) away = false;
            return 0;
        }
        if (std::fabs(y) < 0.6f) return 0;
        away = true;
        return y > 0 ? 1 : -1;
    }
};

struct Hold {
    static constexpr double kHoldMs = 260.0;
    enum What { kNone, kOpen, kClose, kTap };
    bool down = false, open = false, dead = false, used = false;
    double since = 0;
    What step(bool x, bool allowed, double now) {
        const bool pressed = x && !down, let_go = !x && down;
        down = x;
        if (pressed) since = now, dead = !allowed, used = false;
        if (open && (let_go || !allowed)) {
            open = false, dead = true;
            return kClose;
        }
        if (dead) return kNone;
        if (x && !allowed) dead = true;
        else if (x && !open && now - since >= kHoldMs) {
            open = used = true;
            return kOpen;
        } else if (let_go) return kTap;
        return kNone;
    }
    bool mine() const { return down && (!dead || used); }
};

struct Page {
    float r[3] = {1, 0, 0}, u[3] = {0, 1, 0}, o[3] = {0, 0, 1}, c[3] = {}, w = 1, h = 1;
};
inline bool point_at(const Page& p, const float tip[3], const float dir[3], float reach, float* px, float* py) {
    float d = 0, n = 0;
    for (int k = 0; k < 3; ++k) d += (tip[k] - p.c[k]) * p.o[k], n += dir[k] * p.o[k];
    if (!fin(d) || !fin(n) || !(p.w > 0) || !(p.h > 0) || n > -0.17f || d < -0.03f) return false;
    const float t = d > 0 ? d / -n : 0.0f;
    if (t > reach) return false;
    float x = 0, y = 0;
    for (int k = 0; k < 3; ++k) {
        const float q = tip[k] + dir[k] * t - p.c[k];
        x += q * p.r[k], y += q * p.u[k];
    }
    *px = 2.0f * x / p.w, *py = 2.0f * y / p.h;
    return std::fabs(*px) <= 1.0f && std::fabs(*py) <= 1.0f;
}

inline int snap(const float (*at)[2], int n, float px, float py, float aspect, float reach) {
    int best = -1;
    float bd = reach * 2.0f;
    for (int i = 0; i < n; ++i) {
        const float d = std::hypot((at[i][0] - px) * aspect, at[i][1] - py);
        if (d < bd) bd = d, best = i;
    }
    return best;
}

inline float heading(float fx, float fz) { return std::fabs(fx) + std::fabs(fz) > 1e-6f && fin(fx) && fin(fz) ? std::atan2(fx, -fz) : 0.0f; }

inline float face_turn(const Page& f, float last) {
    const float x = -f.r[2], y = -f.u[2];
    if (!fin(x) || !fin(y) || std::hypot(x, y) < 0.2f) return last;
    return std::atan2(x, y);
}

inline void turn_cw(float x, float y, float a, float* ox, float* oy) {
    const float c = std::cos(a), s = std::sin(a);
    *ox = x * c + y * s, *oy = y * c - x * s;
}

inline void key_pose(const float* k, int n, float t, float out[12]) {
    static const float kStill[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    for (int i = 0; i < 12; ++i) out[i] = kStill[i];
    if (!k || n < 1) return;
    const float at = clampf(t * 30.0f, 0.0f, static_cast<float>(n - 1));
    const int a = static_cast<int>(at), b = a + 1 < n ? a + 1 : a;
    const float f = at - static_cast<float>(a), *A = k + a * 7, *B = k + b * 7;
    float q[4], d = 0, l = 0;
    for (int i = 0; i < 4; ++i) d += A[3 + i] * B[3 + i];
    for (int i = 0; i < 4; ++i) q[i] = A[3 + i] * (1 - f) + B[3 + i] * (d < 0 ? -f : f), l += q[i] * q[i];
    for (int i = 0; i < 3; ++i) out[9 + i] = A[i] * (1 - f) + B[i] * f;
    if (!(l > 1e-8f) || !fin(l)) return;
    l = 1.0f / std::sqrt(l);
    const float x = q[0] * l, y = q[1] * l, z = q[2] * l, w = q[3] * l;
    out[0] = 1 - 2 * (y * y + z * z), out[1] = 2 * (x * y + z * w), out[2] = 2 * (x * z - y * w);
    out[3] = 2 * (x * y - z * w), out[4] = 1 - 2 * (x * x + z * z), out[5] = 2 * (y * z + x * w);
    out[6] = 2 * (x * z + y * w), out[7] = 2 * (y * z - x * w), out[8] = 1 - 2 * (x * x + y * y);
}
inline void compose(const float outer[12], const float in[12], float out[12]) {
    for (int a = 0; a < 4; ++a)
        for (int k = 0; k < 3; ++k)
            out[a * 3 + k] = outer[k] * in[a * 3] + outer[3 + k] * in[a * 3 + 1] + outer[6 + k] * in[a * 3 + 2] + (a == 3 ? outer[9 + k] : 0.0f);
}

constexpr float kBoardTurn[12] = {0, -1, 0, 1, 0, 0, 0, 0, 1, -0.194f, -0.12f, 0};
inline Page turn_page(const Page& p) {
    float in[12], q[12];
    for (int k = 0; k < 3; ++k) in[k] = p.r[k], in[3 + k] = p.u[k], in[6 + k] = p.o[k], in[9 + k] = p.c[k];
    compose(kBoardTurn, in, q);
    Page t;
    for (int k = 0; k < 3; ++k) t.r[k] = -q[3 + k], t.u[k] = q[k], t.o[k] = q[6 + k], t.c[k] = q[9 + k];
    t.w = p.h, t.h = p.w;
    return t;
}
inline void compass_fit(const float c0[3], const float at[3], float k, float out[12]) {
    for (int a = 0; a < 9; ++a) out[a] = kBoardTurn[a] * k;
    for (int i = 0; i < 3; ++i) out[9 + i] = at[i] - (out[i] * c0[0] + out[3 + i] * c0[1] + out[6 + i] * c0[2]);
}

struct Glass {
    static constexpr float kR = 0.040f, kHandle = 0.075f;
    static constexpr float kDirX = 0.7071f, kDirY = -0.7071f;
    static constexpr float kReach = 0.055f, kOver = 0.09f;
    float x = 0.60f, y = -0.40f;
    float dx = 0.0f, dy = 0.0f;
    bool held = false, down = false;
    bool near_it(const float q[3], float w, float h) const {
        if (!fin(q[0] + q[1] + q[2]) || std::fabs(q[2]) > kOver) return false;
        const float ex = q[0] - x * w * 0.5f, ey = q[1] - y * h * 0.5f;
        const float t = clampf(ex * kDirX + ey * kDirY, 0.0f, kR + kHandle);
        return std::hypot(ex - kDirX * t, ey - kDirY * t) <= kReach;
    }
    bool step(bool grip, bool ok, const float q[3], float w, float h) {
        const bool pressed = grip && !down;
        down = grip;
        if (!grip || !ok || !fin(q[0] + q[1] + q[2]) || !(w > 0.0f) || !(h > 0.0f)) return held = false;
        if (!held && pressed && near_it(q, w, h)) held = true, dx = x * w * 0.5f - q[0], dy = y * h * 0.5f - q[1];
        if (held) x = clampf(2.0f * (q[0] + dx) / w, -1.0f, 1.0f), y = clampf(2.0f * (q[1] + dy) / h, -1.0f, 1.0f);
        return held;
    }
};
constexpr int kLensZooms = 4;
inline View lens_view(const View& page, float x, float y, float zoom, float w) {
    View v;
    page.to_map(x, y, &v.cx, &v.cy);
    v.hw = v.hh = page.hw * Glass::kR / (w * 0.5f) / (2.5f * std::pow(1.6f, clampf(zoom, 0.0f, static_cast<float>(kLensZooms - 1))));
    return v;
}

inline bool prompt_may_be_x(const char* s, size_t n) { return !(n == 11 && s && std::memcmp(s, "GENERIC.USE", 11) == 0); }

inline bool icon_shown(bool used, int group, int display, float scale, uint16_t flags) {
    return used && !(flags & 0x4) && (group != 0 || display == 3 || scale > 0.0f);
}

inline int icon_cell(int type) {
    if (type >= 2 && type <= 59) return type - 2;
    if (type >= 75 && type <= 272) return type - 17;
    return -1;
}

}
