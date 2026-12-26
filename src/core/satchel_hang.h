#pragma once

#include <cmath>

namespace rdrvr::satchel_hang {

inline float dot(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline float len(const float a[3]) { return std::sqrt(dot(a, a)); }
inline float dist(const float a[3], const float b[3]) {
    const float d[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    return len(d);
}
inline bool finite3(const float a[3]) { return std::isfinite(a[0] + a[1] + a[2]); }

constexpr float kPi = 3.14159265f;
inline float wrap(float a) { return std::remainder(a, 2.0f * kPi); }

inline bool hand_turn(const float R[9], bool right_hand, float* out) {
    const float u[3] = {R[1], R[4], R[7]}, b[3] = {R[2], R[5], R[8]};
    if (!finite3(u) || !finite3(b)) return false;
    const float ul = len(u), bl = len(b);
    if (!(ul > 0.5f) || !(bl > 0.5f)) return false;
    const float ux = u[0] / ul, uy = u[1] / ul, uz = u[2] / ul;
    if (uy < -0.95f) return false;
    const float bu = b[1] / (1.0f + uy);
    const float hx = b[0] - ux * bu, hz = b[2] - uz * bu, hl = std::sqrt(hx * hx + hz * hz);
    if (!(hl > 1e-3f * bl)) return false;
    const float sn = hx / hl, cs = hz / hl;
    const float side = ux * cs - uz * sn, back = ux * sn + uz * cs;
    const float lean = std::sqrt(side * side + back * back);
    const float k = lean > 1e-4f ? std::atan2(lean, uy) / lean : 1.0f;
    *out = wrap(std::atan2(sn, cs) - k * side - k * back * (right_hand ? 1.0f : -1.0f));
    return true;
}

struct Hang {
    static constexpr float kSlack = 0.10f;
    static constexpr float kPull = 18.0f;
    static constexpr float kDamp = 2.6f;
    static constexpr float kLeash = 1.4f;
    static constexpr float kTight = 90.0f;
    static constexpr float kMaxRate = 12.0f;
    bool on = false;
    float yaw = 0.0f, rate = 0.0f, goal = 0.0f;

    void reset() { on = false; }
    void step(const float R[9], bool right_hand, float trim, float dt, float x[3], float y[3], float z[3]) {
        float t, from = goal;
        if (!std::isfinite(trim)) trim = 0.0f;
        if (hand_turn(R, right_hand, &t)) {
            t = wrap(t + kPi + trim);
            if (!on || !std::isfinite(yaw + rate + goal)) yaw = goal = from = t, rate = 0.0f, on = true;
            goal += wrap(t - goal);
        } else if (!on) {
            yaw = goal = from = rate = 0.0f;
        }
        dt = !(dt > 0.0f) ? 0.0f : dt > 0.1f ? 0.1f : dt;
        const int n = static_cast<int>(std::ceil(dt * 200.0f));
        const float s = n ? dt / static_cast<float>(n) : 0.0f, keep = std::exp(-kDamp * s);
        for (int i = 1; i <= n; ++i) {
            const float d = from + (goal - from) * static_cast<float>(i) / static_cast<float>(n) - yaw, a = std::fabs(d);
            const float pull = (a > kSlack ? (a - kSlack) * kPull : 0.0f) + (a > kLeash ? (a - kLeash) * kTight : 0.0f);
            rate = (rate + std::copysign(pull, d) * s) * keep;
            rate = rate > kMaxRate ? kMaxRate : rate < -kMaxRate ? -kMaxRate : rate;
            yaw += rate * s;
        }
        if (std::fabs(goal - yaw) > 1.5f * kPi) goal = yaw + wrap(goal - yaw);
        const float whole = yaw - wrap(yaw);
        yaw -= whole, goal -= whole;
        const float sn = std::sin(yaw), cs = std::cos(yaw);
        x[0] = cs, x[1] = 0.0f, x[2] = -sn;
        y[0] = 0.0f, y[1] = 1.0f, y[2] = 0.0f;
        z[0] = sn, z[1] = 0.0f, z[2] = cs;
    }
};

struct Face {
    float c[3] = {0, -0.58f, -0.075f}, right[3] = {-1, 0, 0}, up[3] = {0, 1, 0}, out[3] = {0, 0, -1};
    float w = 0.30f, h = 0.26f;
};
constexpr float kKnee = -0.47f;
struct Shape {
    float size = 1.0f, strap = 1.0f;
};
inline void reshape(float p[3], const Shape& s) {
    p[0] *= s.size, p[2] *= s.size;
    p[1] = p[1] < kKnee ? kKnee * s.strap + (p[1] - kKnee) * s.size : p[1] * s.strap;
}
constexpr int kThrownPlaces = 4, kUsePlaces = 6;
struct Spot {
    float at[3];
    int side;
    float off;
};
constexpr Spot kThrownSpot[kThrownPlaces] = {
    {{-0.160f, -0.61f, -0.010f}, 1, 0.035f},
    {{-0.105f, -0.62f, -0.074f}, 0, 0.022f},
    {{0.070f, -0.52f, 0.044f}, 2, 0.020f},
    {{-0.070f, -0.52f, 0.044f}, 2, 0.020f},
};
constexpr Spot kUseSpot[kUsePlaces] = {
    {{0.105f, -0.69f, -0.074f}, 0, 0.018f},
    {{0.000f, -0.67f, -0.074f}, 0, 0.040f},
    {{0.105f, -0.70f, 0.048f}, 2, 0.035f},
    {{0.000f, -0.70f, 0.048f}, 2, 0.035f},
    {{-0.105f, -0.70f, 0.048f}, 2, 0.035f},
    {{0.160f, -0.69f, -0.010f}, 3, 0.035f},
};
inline void place(const Shape& shape, bool thrown, int i, float out[12]) {
    static constexpr float kOut[4][3] = {{0, 0, -1}, {-1, 0, 0}, {0, 0, 1}, {1, 0, 0}};
    const Spot& s = thrown ? kThrownSpot[i & 3] : kUseSpot[i >= 0 && i < kUsePlaces ? i : 0];
    const float* o = kOut[s.side];
    float p[3] = {s.at[0], s.at[1], s.at[2]};
    reshape(p, shape);
    out[0] = -o[2], out[1] = 0.0f, out[2] = o[0];
    out[3] = 0.0f, out[4] = 1.0f, out[5] = 0.0f;
    out[6] = -o[0], out[7] = 0.0f, out[8] = -o[2];
    for (int k = 0; k < 3; ++k) out[9 + k] = p[k] + o[k] * s.off;
}
inline void to_world(const float o[3], const float x[3], const float y[3], const float z[3], const float l[3], float out[3]) {
    float t[3];
    for (int k = 0; k < 3; ++k) t[k] = o[k] + x[k] * l[0] + y[k] * l[1] + z[k] * l[2];
    for (int k = 0; k < 3; ++k) out[k] = t[k];
}
inline int nearest(const float (*at)[3], const bool* shown, int n, const float hand[3], float reach) {
    int best = -1;
    for (int i = 0; i < n; ++i) {
        const float d = dist(at[i], hand);
        if (shown[i] && d <= reach) best = i, reach = d;
    }
    return best;
}

struct Use {
    static constexpr float kMouth = 0.15f;
    static constexpr double kOpenMs = 180.0;
    static constexpr float kPour = -0.5f;
    static constexpr double kPourMs = 350.0;
    bool opened = false, used = false, trig = false;
    double open_ms = 0.0, pour_ms = -1.0;
    void reset(bool trigger_down) { *this = Use{}, trig = trigger_down; }
    bool step(float trigger, float mouth_d, double now) {
        if (!open(trigger, now) || !(mouth_d <= kMouth)) return false;
        return used = true;
    }
    bool pour(float trigger, float up_y, double now) {
        if (!open(trigger, now) || !(up_y <= kPour)) {
            pour_ms = -1.0;
            return false;
        }
        if (pour_ms < 0.0) pour_ms = now;
        return used = now - pour_ms >= kPourMs;
    }
    bool open(float trigger, double now) {
        const bool was = trig;
        trig = trigger > (trig ? 0.3f : 0.6f);
        if (trig && !was && !opened) opened = true, open_ms = now;
        return !used && opened && now - open_ms >= kOpenMs;
    }
    float lid(double now) const {
        const double t = opened ? (now - open_ms) / kOpenMs : 0.0;
        return t <= 0.0 ? 0.0f : t >= 1.0 ? 1.0f : static_cast<float>(t);
    }
};

}
