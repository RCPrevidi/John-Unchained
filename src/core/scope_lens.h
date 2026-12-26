#pragma once
#include <cmath>

namespace rdrvr::scope {

constexpr float kLensNear = 0.03f, kLensView = 60.0f, kLensKeepM = 0.10f, kLensKeepDeg = 8.0f;
inline bool lens_seen(float along, float across, float view_deg, float reach, float cone, bool shown) {
    if (shown) reach += kLensKeepM, cone += kLensKeepDeg;
    if (!(along > -0.01f) || !(across >= 0.0f) || !(along * along + across * across < reach * reach)) return false;
    if (!(view_deg < kLensView + (shown ? kLensKeepDeg : 0.0f)) && !(along < 0.05f && across < kLensNear)) return false;
    return across < kLensNear || std::atan2(across, along) * 57.29578f < cone;
}
inline int lens_eye(const bool seen[2], const float across[2], int was) {
    if (!seen[0] || !seen[1]) return seen[0] ? 0 : seen[1] ? 1 : -1;
    if (was == 0 || was == 1) return across[1 - was] < across[was] - 0.015f ? 1 - was : was;
    return across[1] < across[0] ? 1 : 0;
}
inline float lens_other(float distance) {
    const float t = (distance - 0.22f) / 0.13f;
    return t >= 1.0f ? 1.0f : t > 0.0f ? t : 0.0f;
}

inline float lens_tan(float size, float distance, float magnification, float closest) {
    if (!(closest > 0.01f)) closest = 0.01f;
    if (!(distance > closest)) distance = closest;
    if (!(magnification >= 1.0f)) magnification = 1.0f;
    if (!(size > 0.0f)) size = 0.0f;
    return std::fmin(1.0f, std::fmax(0.004f, 0.5f * size / distance / magnification));
}

inline bool in_zone(float along, float across, float degrees, float depth, float radius, float angle) {
    return along > -0.01f && along < depth && across < radius && degrees < angle;
}

struct Space {
    float o[3] = {}, ax[3][3] = {};
    bool ok = false;
};
inline bool carry(const Space& then, const Space& now, const float p[3], bool dir, float out[3]) {
    if (!then.ok || !now.ok) return false;
    float r[3] = {0.0f, 0.0f, 0.0f};
    for (int i = 0; i < 3; ++i) {
        const float* a = then.ax[i];
        const float l2 = a[0] * a[0] + a[1] * a[1] + a[2] * a[2];
        if (!(l2 > 1e-6f)) return false;
        float d = 0.0f;
        for (int k = 0; k < 3; ++k) d += (dir ? p[k] : p[k] - then.o[k]) * a[k];
        for (int k = 0; k < 3; ++k) r[k] += d / l2 * now.ax[i][k];
    }
    for (int k = 0; k < 3; ++k) {
        if (!dir) r[k] += now.o[k];
        if (!std::isfinite(r[k])) return false;
    }
    for (int k = 0; k < 3; ++k) out[k] = r[k];
    return true;
}

struct Lens {
    int eye = -1;
    float a[2] = {0.0f, 0.0f};
    float q() const { return a[0] > a[1] ? a[0] : a[1]; }
    int go(int want, float other, bool ready, float step) {
        if (want < 0 || want > 1) want = -1;
        if (!(step >= 0.0f)) step = 0.0f;
        if (!(other >= 0.0f)) other = 0.0f;
        if (other > 1.0f) other = 1.0f;
        if (eye < 0) {
            a[0] = a[1] = 0.0f;
            if (want < 0) return 0;
            eye = want;
            return 1;
        }
        if (want >= 0) eye = want;
        for (int e = 0; e < 2; ++e) {
            const float to = want < 0 ? 0.0f : e == want ? 1.0f : other;
            if (a[e] > to) a[e] = std::fmax(to, a[e] - step);
            else if (ready) a[e] = std::fmin(to, a[e] + step);
        }
        if (want >= 0 || q() > 0.0f) return 0;
        eye = -1;
        return -1;
    }
};

}
