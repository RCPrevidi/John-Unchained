#pragma once
#include <algorithm>
#include <cmath>

#include "core/kit/john_kick_stomp.h"

namespace LegSolve {

struct Bind {
    float hip[3], knee[3], ankle[3];
    float G[6][9];
};
struct Keys {
    float ankle[3];
    float pole[3];
    float pitch;
    float shift[3];
};

inline float Dot(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline void Cross(const float* a, const float* b, float* o) {
    const float x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
    o[0] = x, o[1] = y, o[2] = z;
}
inline float Norm(float* v) {
    const float l = std::sqrt(Dot(v, v));
    if (l > 1e-6f) v[0] /= l, v[1] /= l, v[2] /= l;
    return l;
}
inline void Mul(const float* A, const float* B, float* o) {
    float t[9];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) t[i * 3 + j] = A[i * 3] * B[j] + A[i * 3 + 1] * B[3 + j] + A[i * 3 + 2] * B[6 + j];
    for (int k = 0; k < 9; ++k) o[k] = t[k];
}
inline void MulT(const float* A, const float* B, float* o) {
    const float At[9] = {A[0], A[3], A[6], A[1], A[4], A[7], A[2], A[5], A[8]};
    Mul(At, B, o);
}
inline void Frame(const float* dir, const float* pole, float* F) {
    float a[3] = {dir[0], dir[1], dir[2]}, p[3], c[3];
    Norm(a);
    const float d = Dot(pole, a);
    for (int k = 0; k < 3; ++k) p[k] = pole[k] - d * a[k];
    if (Norm(p) < 1e-4f) {
        const float r[3] = {1.0f, 0.0f, 0.0f};
        for (int k = 0; k < 3; ++k) p[k] = r[k] - a[0] * a[k];
        Norm(p);
    }
    Cross(a, p, c);
    for (int k = 0; k < 3; ++k) F[k * 3] = a[k], F[k * 3 + 1] = p[k], F[k * 3 + 2] = c[k];
}
inline void ToQuat(const float* R, float* q) {
    const float t = R[0] + R[4] + R[8];
    if (t > 0.0f) {
        const float s = std::sqrt(t + 1.0f) * 2.0f;
        q[3] = 0.25f * s, q[0] = (R[7] - R[5]) / s, q[1] = (R[2] - R[6]) / s, q[2] = (R[3] - R[1]) / s;
    } else if (R[0] > R[4] && R[0] > R[8]) {
        const float s = std::sqrt(1.0f + R[0] - R[4] - R[8]) * 2.0f;
        q[3] = (R[7] - R[5]) / s, q[0] = 0.25f * s, q[1] = (R[1] + R[3]) / s, q[2] = (R[2] + R[6]) / s;
    } else if (R[4] > R[8]) {
        const float s = std::sqrt(1.0f + R[4] - R[0] - R[8]) * 2.0f;
        q[3] = (R[2] - R[6]) / s, q[0] = (R[1] + R[3]) / s, q[1] = 0.25f * s, q[2] = (R[5] + R[7]) / s;
    } else {
        const float s = std::sqrt(1.0f + R[8] - R[0] - R[4]) * 2.0f;
        q[3] = (R[3] - R[1]) / s, q[0] = (R[2] + R[6]) / s, q[1] = (R[5] + R[7]) / s, q[2] = 0.25f * s;
    }
    float l = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (q[3] < 0.0f) l = -l;
    for (int k = 0; k < 4; ++k) q[k] /= l;
}

inline void Solve(const Bind& b, const float shift[3], const float target[3], const float pole[3], float pitch, float q[6][4], float got[3]) {
    float H[3], t0[3], s0[3], d[3];
    for (int k = 0; k < 3; ++k) {
        H[k] = b.hip[k] + shift[k];
        t0[k] = b.knee[k] - b.hip[k];
        s0[k] = b.ankle[k] - b.knee[k];
        d[k] = target[k] - H[k];
    }
    const float l1 = std::sqrt(Dot(t0, t0)), l2 = std::sqrt(Dot(s0, s0));
    float L = Norm(d);
    L = std::clamp(L, std::fabs(l1 - l2) + 0.02f, (l1 + l2) * 0.995f);
    const float a = (l1 * l1 - l2 * l2 + L * L) / (2.0f * L), h = std::sqrt(std::fmax(0.0f, l1 * l1 - a * a));
    float F[9], K[3], t1[3], s1[3];
    Frame(d, pole, F);
    for (int k = 0; k < 3; ++k) {
        K[k] = H[k] + d[k] * a + F[k * 3 + 1] * h;
        got[k] = H[k] + d[k] * L;
        t1[k] = K[k] - H[k];
        s1[k] = got[k] - K[k];
    }
    const float fwd[3] = {0.0f, 0.0f, -1.0f};
    float A0[9], A1[9], Dt[9], Ds[9], Df[9];
    Frame(t0, fwd, A0), Frame(t1, pole, A1);
    const float A0t[9] = {A0[0], A0[3], A0[6], A0[1], A0[4], A0[7], A0[2], A0[5], A0[8]};
    Mul(A1, A0t, Dt);
    Frame(s0, fwd, A0), Frame(s1, pole, A1);
    const float B0t[9] = {A0[0], A0[3], A0[6], A0[1], A0[4], A0[7], A0[2], A0[5], A0[8]};
    Mul(A1, B0t, Ds);
    const float c = std::cos(pitch), s = std::sin(pitch);
    const float P[9] = {1, 0, 0, 0, c, -s, 0, s, c};
    for (int k = 0; k < 9; ++k) Df[k] = P[k];
    const float* D[6] = {Dt, Dt, Ds, Df, Df, Df};
    const float I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    for (int j = 0; j < 6; ++j) {
        float X[9], Y[9];
        MulT(j ? D[j - 1] : I, D[j], X);
        Mul(X, b.G[j], Y);
        MulT(b.G[j], Y, X);
        ToQuat(X, q[j]);
    }
}

inline Keys KeysAt(bool stomp, bool air, float t) {
    const JohnKickStomp::Pose p = stomp ? JohnKickStomp::StompAt(t) : JohnKickStomp::KickAt(t);
    const JohnKickStomp::V3 a = JohnKickStomp::ToGame(p.ankle), o = JohnKickStomp::ToGame(p.pole);
    Keys k{{a.x, a.y, a.z}, {o.x, o.y, o.z}, p.pitch, {0.0f, 0.0f, 0.0f}};
    if (air) {
        k.ankle[1] += p.drop;
        k.ankle[2] += p.fwd;
        return k;
    }
    if (stomp) k.ankle[2] *= 0.85f;
    k.shift[1] = -std::clamp(p.drop, 0.0f, 0.10f);
    k.shift[2] = -std::clamp(p.fwd, -0.03f, 0.09f);
    return k;
}

}
