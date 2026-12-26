#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>

namespace rdrvr::hand_filter {

struct State {
    bool ok = false;
    int64_t t = 0;
    float p[3] = {};
    float q[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float v = 0.0f, w = 0.0f;
};
inline float alpha(float fc, float dt) {
    const float tau = 1.0f / (6.2831853f * fc);
    return 1.0f / (1.0f + tau / dt);
}
inline State step(const State& s, const float p[3], const float q[4], int64_t t, float k = 1.0f) {
    State o;
    o.ok = true;
    o.t = t;
    const float dt = s.ok && t > s.t ? static_cast<float>(static_cast<double>(t - s.t) * 1e-9) : 0.0f;
    if (dt <= 0.0f || dt > 0.25f) {
        std::memcpy(o.p, p, sizeof(o.p));
        std::memcpy(o.q, q, sizeof(o.q));
        return o;
    }
    const float dx = p[0] - s.p[0], dy = p[1] - s.p[1], dz = p[2] - s.p[2];
    float dot = s.q[0] * q[0] + s.q[1] * q[1] + s.q[2] * q[2] + s.q[3] * q[3];
    const float sg = dot < 0.0f ? -1.0f : 1.0f;
    dot = std::fmin(1.0f, std::fabs(dot));
    const float ad = alpha(1.0f, dt);
    o.v = s.v + ad * (std::sqrt(dx * dx + dy * dy + dz * dz) / dt - s.v);
    o.w = s.w + ad * (2.0f * std::acos(dot) / dt - s.w);
    const float ap = alpha(k * (1.0f + 10.0f * o.v), dt), aq = alpha(k * (1.0f + 4.0f * o.w), dt);
    for (int i = 0; i < 3; ++i) o.p[i] = s.p[i] + ap * (p[i] - s.p[i]);
    float n = 0.0f;
    for (int i = 0; i < 4; ++i) {
        o.q[i] = s.q[i] + aq * (sg * q[i] - s.q[i]);
        n += o.q[i] * o.q[i];
    }
    n = std::sqrt(n);
    if (n > 1e-6f)
        for (float& x : o.q) x /= n;
    else
        std::memcpy(o.q, q, sizeof(o.q));
    return o;
}

}
