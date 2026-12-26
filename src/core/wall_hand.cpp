#include "core/wall_hand.h"

#include <cmath>
#include <cstring>

namespace rdrvr::wall_hand {
namespace {
float dot(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
void cross(const float* a, const float* b, float* o) {
    o[0] = a[1] * b[2] - a[2] * b[1], o[1] = a[2] * b[0] - a[0] * b[2], o[2] = a[0] * b[1] - a[1] * b[0];
}
bool unit(float* v) {
    const float l = std::sqrt(dot(v, v));
    if (!(l > 1e-5f) || !std::isfinite(l)) return false;
    for (int k = 0; k < 3; ++k) v[k] /= l;
    return true;
}
bool in_plane(float* v, const float* n) {
    const float d = dot(v, n);
    for (int k = 0; k < 3; ++k) v[k] -= d * n[k];
    return dot(v, v) > 1e-3f && unit(v);
}
}

bool facing(const float p[3][3], const float out[3], float n[3]) {
    float a[3], b[3], c[3], o[3] = {out[0], out[1], out[2]};
    for (int k = 0; k < 3; ++k) a[k] = p[1][k] - p[0][k], b[k] = p[2][k] - p[0][k];
    if (!unit(a) || !unit(b) || !unit(o)) return false;
    cross(a, b, c);
    if (!(dot(c, c) > 0.01f) || !unit(c)) return false;
    const float s = dot(c, o);
    if (!(std::fabs(s) > 0.2f)) return false;
    for (int k = 0; k < 3; ++k) n[k] = s > 0.0f ? c[k] : -c[k];
    return true;
}

void palm_turn(bool right, const float n_in[3], const float R[9], float out[9], float tilt) {
    float n[3] = {n_in[0], n_in[1], n_in[2]};
    if (!unit(n)) {
        std::memcpy(out, R, sizeof(float) * 9);
        return;
    }
    const float in[3] = {-n[0], -n[1], -n[2]};
    float palm[3], f[3];
    for (int k = 0; k < 3; ++k) palm[k] = right ? -R[k * 3] : R[k * 3], f[k] = -R[k * 3 + 2];
    float ax[3];
    cross(palm, in, ax);
    const float sn = std::sqrt(dot(ax, ax)), cs = dot(palm, in);
    if (sn > 1e-4f) {
        for (float& v : ax) v /= sn;
        float kv[3];
        cross(ax, f, kv);
        const float d = dot(ax, f);
        for (int k = 0; k < 3; ++k) f[k] = f[k] * cs + kv[k] * sn + ax[k] * d * (1.0f - cs);
    }
    const float up[3] = {0.0f, 1.0f, 0.0f};
    if (std::fabs(n[1]) < 0.6f)
        for (int k = 0; k < 3; ++k) f[k] = f[k] * 0.6f + up[k];
    if (!in_plane(f, n)) {
        std::memcpy(f, up, sizeof(f));
        if (!in_plane(f, n)) {
            f[0] = 1.0f, f[1] = f[2] = 0.0f;
            in_plane(f, n);
        }
    }
    const float ct = std::cos(tilt), st = std::sin(tilt);
    for (int k = 0; k < 3; ++k) {
        const float fk = f[k], nk = n[k];
        f[k] = fk * ct + nk * st, n[k] = nk * ct - fk * st;
    }
    float x[3], z[3], y[3];
    for (int k = 0; k < 3; ++k) x[k] = right ? n[k] : -n[k], z[k] = -f[k];
    cross(z, x, y);
    for (int k = 0; k < 3; ++k) out[k * 3] = x[k], out[k * 3 + 1] = y[k], out[k * 3 + 2] = z[k];
}

void claw(JohnHand::Side side, const double wrist[4][4], const double point[3], const double n[3], JohnHand::Quat out[JohnHand::kJointCount],
          double gap[4]) {
    using namespace JohnHand;
    constexpr double kPip = 58.0, kDip = 34.0, kLow = -38.0, kHigh = 60.0, kPress = 0.0015;
    struct Plane {
        double p[3], n[3];
    } pl{{point[0], point[1], point[2]}, {n[0], n[1], n[2]}};
    const auto sdf = [](const double p[3], void* u) {
        const Plane& s = *static_cast<const Plane*>(u);
        return (p[0] - s.p[0]) * s.n[0] + (p[1] - s.p[1]) * s.n[1] + (p[2] - s.p[2]) * s.n[2];
    };
    HandDeg deg{};
    JohnContact::CloseHandSoft(side, wrist, sdf, &pl, Grab(), deg);
    const auto low = [&](const HandDeg& d, double g[4]) {
        Quat q[kJointCount];
        JointQuats(side, d, q);
        double a[kJointCount][3], b[kJointCount][3], r[kJointCount];
        JohnContact::HandCapsules(side, wrist, q, a, b, r);
        for (int f = 0; f < 4; ++f) {
            g[f] = 1e9;
            for (int k = 0; k < 3; ++k) {
                const int j = f * 3 + k;
                g[f] = std::fmin(g[f], sdf(b[j], &pl) - r[j]);
                if (k) g[f] = std::fmin(g[f], sdf(a[j], &pl) - r[j]);
            }
        }
    };
    bool done[4] = {};
    for (int step = 0; step <= 6; ++step) {
        const double share = 1.0 - step / 6.0;
        HandDeg t = deg;
        double lo[4], hi[4], g[4];
        for (int f = 0; f < 4; ++f) {
            lo[f] = kLow, hi[f] = kHigh;
            t.j[f * 3] = {static_cast<float>(kLow), 0.0f};
            t.j[f * 3 + 1] = {static_cast<float>(kPip * share), 0.0f};
            t.j[f * 3 + 2] = {static_cast<float>(kDip * share), 0.0f};
        }
        low(t, g);
        bool open[4], any = false;
        for (int f = 0; f < 4; ++f) {
            open[f] = !done[f] && (g[f] > -kPress || step == 6);
            any = any || open[f];
        }
        if (!any) continue;
        for (int i = 0; i < 12; ++i) {
            for (int f = 0; f < 4; ++f) t.j[f * 3].curl = static_cast<float>(0.5 * (lo[f] + hi[f]));
            low(t, g);
            for (int f = 0; f < 4; ++f) (g[f] > -kPress ? lo[f] : hi[f]) = t.j[f * 3].curl;
        }
        for (int f = 0; f < 4; ++f) {
            if (!open[f]) continue;
            t.j[f * 3].curl = static_cast<float>(lo[f]);
            for (int k = 0; k < 3; ++k) deg.j[f * 3 + k] = t.j[f * 3 + k];
            done[f] = true;
        }
    }
    if (gap) low(deg, gap);
    JointQuats(side, deg, out);
}

}
