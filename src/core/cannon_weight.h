#pragma once
#include <cmath>

namespace rdrvr::cannon {

constexpr float kLever = 1.0f;
constexpr float kRampS = 0.8f;
constexpr float kDead = 0.6f;
constexpr float kFullDeg = 10.0f;

struct Axis {
    float at = 0.0f, v = 0.0f;
    void reset(float barrel) { at = barrel, v = 0.0f; }
    static float leash(float speed) { return kDead + 0.25f * speed; }
    void move(float want_v, float barrel, float speed, float dt) {
        if (!std::isfinite(want_v) || !std::isfinite(barrel) || !(speed > 0.0f) || !(dt > 0.0f)) return;
        want_v = std::fmax(-speed, std::fmin(speed, want_v));
        const float dv = speed / kRampS * dt;
        v += std::fmax(-dv, std::fmin(dv, want_v - v));
        const float ahead = std::remainder(at + v * dt - barrel, 360.0f), l = leash(speed);
        at = barrel + std::fmax(-l, std::fmin(l, ahead));
    }
    void toward(float wanted, float barrel, float speed, float dt) {
        if (!std::isfinite(wanted)) return;
        const float e = std::remainder(wanted - at, 360.0f), a = std::fabs(e);
        const float s = std::fmin(3.0f * a, std::sqrt(1.4f * (speed / kRampS) * a));
        move(e < 0.0f ? -s : s, barrel, speed, dt);
    }
};

inline float push(float e, float dead, float full) {
    const float m = std::fabs(e);
    if (!(m >= dead)) return 0.0f;
    const float p = 0.30f + 0.70f * std::fmin(1.0f, (m - dead) / (full - dead));
    return e < 0.0f ? -p : p;
}

}
