#pragma once

#include <cmath>

namespace rdrvr::horse_hold {

struct Frame {
    float o[3] = {}, r[3] = {1, 0, 0}, u[3] = {0, 1, 0}, f[3] = {0, 0, -1};
};

inline float dot(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline float len(const float a[3]) { return std::sqrt(dot(a, a)); }
inline float dist(const float a[3], const float b[3]) {
    const float d[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    return len(d);
}
inline float smooth(float t) {
    t = !(t > 0.0f) ? 0.0f : t > 1.0f ? 1.0f : t;
    return t * t * (3.0f - 2.0f * t);
}

inline bool make_frame(const float right[3], const float up[3], const float back[3], const float pos[3], Frame* out) {
    const float lr = len(right), lu = len(up), lb = len(back);
    if (!std::isfinite(lr + lu + lb + pos[0] + pos[1] + pos[2])) return false;
    if (std::fabs(lr - 1.0f) > 0.1f || std::fabs(lu - 1.0f) > 0.1f || std::fabs(lb - 1.0f) > 0.1f) return false;
    if (std::fabs(dot(right, up)) > 0.1f || std::fabs(dot(up, back)) > 0.1f || std::fabs(dot(right, back)) > 0.1f) return false;
    const float c[3] = {right[1] * up[2] - right[2] * up[1], right[2] * up[0] - right[0] * up[2], right[0] * up[1] - right[1] * up[0]};
    if (dot(c, back) < 0.8f || up[1] < 0.5f) return false;
    for (int k = 0; k < 3; ++k) out->o[k] = pos[k], out->r[k] = right[k] / lr, out->u[k] = up[k] / lu, out->f[k] = -back[k] / lb;
    return true;
}
inline void to_local(const Frame& h, const float w[3], float out[3]) {
    const float d[3] = {w[0] - h.o[0], w[1] - h.o[1], w[2] - h.o[2]};
    out[0] = dot(d, h.r), out[1] = dot(d, h.u), out[2] = dot(d, h.f);
}
inline void to_world(const Frame& h, const float l[3], float out[3]) {
    float t[3];
    for (int k = 0; k < 3; ++k) t[k] = h.o[k] + h.r[k] * l[0] + h.u[k] * l[1] + h.f[k] * l[2];
    for (int k = 0; k < 3; ++k) out[k] = t[k];
}

struct Capsule {
    float a[3], b[3], r;
};
constexpr Capsule kBody[3] = {
    {{0.0f, 1.18f, -0.70f}, {0.0f, 1.18f, 0.60f}, 0.30f},
    {{0.0f, 1.38f, 0.65f}, {0.0f, 1.95f, 1.15f}, 0.15f},
    {{0.0f, 1.45f, 0.36f}, {0.0f, 1.62f, 0.36f}, 0.06f},
};
constexpr float kHorn[3] = {0.0f, 1.62f, 0.38f};
constexpr float kHornReach = 0.35f;

inline float nearest(const float p[3], float point[3]) {
    float best = 1e9f;
    for (const Capsule& c : kBody) {
        float ab[3], ap[3], q[3], d[3];
        for (int k = 0; k < 3; ++k) ab[k] = c.b[k] - c.a[k], ap[k] = p[k] - c.a[k];
        float t = dot(ap, ab) / dot(ab, ab);
        t = !(t > 0.0f) ? 0.0f : t > 1.0f ? 1.0f : t;
        for (int k = 0; k < 3; ++k) q[k] = c.a[k] + ab[k] * t, d[k] = p[k] - q[k];
        const float l = len(d), s = l - c.r;
        if (!(s < best)) continue;
        best = s;
        for (int k = 0; k < 3; ++k) point[k] = l > 1e-4f ? q[k] + d[k] * (c.r / l) : q[k] + (k == 1 ? c.r : 0.0f);
    }
    return best > 0.0f ? best : 0.0f;
}
inline void normal(const float p[3], float n[3]) {
    float best = 1e9f;
    n[0] = n[2] = 0.0f, n[1] = 1.0f;
    for (const Capsule& c : kBody) {
        float ab[3], ap[3], d[3];
        for (int k = 0; k < 3; ++k) ab[k] = c.b[k] - c.a[k], ap[k] = p[k] - c.a[k];
        float t = dot(ap, ab) / dot(ab, ab);
        t = !(t > 0.0f) ? 0.0f : t > 1.0f ? 1.0f : t;
        for (int k = 0; k < 3; ++k) d[k] = ap[k] - ab[k] * t;
        const float l = len(d), off = std::fabs(l - c.r);
        if (!(off < best) || l < 1e-4f) continue;
        best = off;
        for (int k = 0; k < 3; ++k) n[k] = d[k] / l;
    }
}
inline void turn(const Frame& h, const float l[3], float out[3]) {
    for (int k = 0; k < 3; ++k) out[k] = h.r[k] * l[0] + h.u[k] * l[1] + h.f[k] * l[2];
}
inline bool at_horn(const float p[3]) { return dist(p, kHorn) <= kHornReach; }

inline bool clear_of(const float john[3]) {
    constexpr float kBack = -0.85f, kFore = 0.95f, kApart = 0.75f;
    const float z = john[2] < kBack ? kBack : john[2] > kFore ? kFore : john[2];
    const float dx = john[0], dz = john[2] - z;
    return !(dx * dx + dz * dz < kApart * kApart);
}

struct Speed {
    double ms = -1e12;
    float at[3] = {}, v[3] = {};
    void reset() { *this = Speed{}; }
    void see(const float p[3], double now) {
        const double dt = now - ms;
        if (dt < 40.0) return;
        if (dt < 400.0) {
            float n[3];
            for (int k = 0; k < 3; ++k) n[k] = static_cast<float>((p[k] - at[k]) / (dt / 1000.0));
            if (len(n) < 40.0f)
                for (int k = 0; k < 3; ++k) v[k] = n[k];
        } else {
            v[0] = v[1] = v[2] = 0.0f;
        }
        ms = now;
        for (int k = 0; k < 3; ++k) at[k] = p[k];
    }
    float level() const { return std::sqrt(v[0] * v[0] + v[2] * v[2]); }
};

inline void drive(const float pos[3], const float target[3], const float carry[3], float age_s, float tau, float vmax, float out[3]) {
    float g[3];
    for (int k = 0; k < 3; ++k) g[k] = (target[k] + carry[k] * age_s - pos[k]) / tau;
    const float l = len(g), s = l > vmax ? vmax / l : 1.0f;
    for (int k = 0; k < 3; ++k) out[k] = carry[k] + g[k] * s;
}

constexpr float kSeat[3] = {0.0f, 0.75f, 0.0f};
inline void swing(const float from[3], float t, float out[3]) {
    const float up = smooth(t / 0.6f), over = smooth((t - 0.3f) / 0.7f);
    out[0] = from[0] + (kSeat[0] - from[0]) * over;
    out[1] = from[1] + (kSeat[1] - from[1]) * up;
    out[2] = from[2] + (kSeat[2] - from[2]) * over;
}

struct Mount {
    static constexpr double kBothMs = 60.0;
    double since = -1.0;
    bool asked = false;
    bool step(bool both, bool horn, double now) {
        if (!both) {
            since = -1.0, asked = false;
            return false;
        }
        if (since < 0.0) since = now;
        if (asked || !horn || now - since < kBothMs) return false;
        return asked = true;
    }
};

}
