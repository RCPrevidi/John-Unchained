#pragma once
#include <algorithm>
#include <cmath>

namespace JohnKickStomp {

struct V3 { float x, y, z; };
struct Pose { V3 ankle; float pitch; V3 pole; float fwd, drop, leanDeg, yawDeg, rollDeg; };

inline V3 ToGame(const V3& v) { return {v.x, v.z, -v.y}; }

constexpr float kKick[8][15] = {
    {0.0000f, 0, 0.0000f, 0.0000f, 0.0000f, 0.0000f, 0.2000f, 1.0000f, 0.4000f, 0.0000f, 0.0000f, 0.0000f, 0.0000f, 0.0000f, 0.0000f},
    {0.1200f, 2, -0.0163f, 0.1999f, 0.5202f, 0.9000f, 0.1500f, 0.7000f, 0.7000f, 0.0244f, 0.0163f, 8.0000f, 6.0000f, -3.0000f, 0.0000f},
    {0.1600f, 0, -0.0163f, 0.2032f, 0.5121f, 1.1000f, 0.1500f, 0.7000f, 0.7000f, 0.0163f, 0.0244f, 12.0000f, 4.0000f, -4.0000f, 0.0000f},
    {0.2400f, 1, 0.0000f, 0.9103f, 0.8941f, 1.3500f, 0.1000f, 0.2500f, 1.0000f, 0.1057f, 0.0406f, 22.0000f, 18.0000f, -6.0000f, 0.0000f},
    {0.2800f, 2, 0.0000f, 0.9347f, 0.8860f, 1.3500f, 0.1000f, 0.2500f, 1.0000f, 0.1219f, 0.0447f, 24.0000f, 20.0000f, -6.0000f, 0.0000f},
    {0.3400f, 3, 0.0000f, 0.8697f, 0.8697f, 1.3000f, 0.1000f, 0.2500f, 1.0000f, 0.0975f, 0.0406f, 20.0000f, 16.0000f, -5.0000f, 0.0000f},
    {0.4400f, 3, -0.0163f, 0.2113f, 0.5202f, 0.8000f, 0.1500f, 0.7000f, 0.7000f, 0.0325f, 0.0244f, 8.0000f, 5.0000f, -3.0000f, 0.0000f},
    {0.6200f, 3, 0.0000f, 0.0000f, 0.0000f, 0.0000f, 0.2000f, 1.0000f, 0.4000f, 0.0000f, 0.0000f, 0.0000f, 0.0000f, 0.0000f, 0.0000f},
};
constexpr float kStomp[8][15] = {
    {0.0000f, 0, 0.0000f, 0.0000f, 0.0000f, 0.0000f, 0.2000f, 1.0000f, 0.4000f, 0.0000f, 0.0000f, 0.0000f, 0.0000f, 0.0000f, 0.0000f},
    {0.1400f, 2, 0.0244f, 0.4275f, 0.4755f, 0.4500f, 0.2000f, 1.0000f, 0.6000f, 0.0163f, -0.0163f, 8.0000f, 6.0000f, -5.0000f, 0.0000f},
    {0.2000f, 3, 0.0244f, 0.4145f, 0.5039f, 0.5000f, 0.2000f, 1.0000f, 0.6000f, 0.0163f, -0.0203f, 10.0000f, 6.0000f, -5.0000f, 0.0000f},
    {0.2600f, 1, 0.0406f, 0.3576f, 0.0284f, 0.3000f, 0.2000f, 1.0000f, 0.4000f, -0.0569f, 0.0813f, -12.0000f, 10.0000f, 3.0000f, 0.0000f},
    {0.2900f, 2, 0.0406f, 0.3576f, 0.0000f, 0.0000f, 0.2000f, 1.0000f, 0.4000f, -0.0813f, 0.1382f, -18.0000f, 10.0000f, 4.0000f, 0.0000f},
    {0.4000f, 2, 0.0406f, 0.3576f, 0.0000f, 0.0000f, 0.2000f, 1.0000f, 0.4000f, -0.0406f, 0.0975f, -9.0000f, 6.0000f, 2.0000f, 0.0000f},
    {0.5200f, 3, 0.0406f, 0.3576f, 0.0000f, 0.0000f, 0.2000f, 1.0000f, 0.4000f, 0.0000f, 0.0732f, -4.0000f, 3.0000f, 1.0000f, 0.0000f},
    {0.7400f, 3, 0.0000f, 0.0000f, 0.0000f, 0.0000f, 0.2000f, 1.0000f, 0.4000f, 0.0000f, 0.0000f, 0.0000f, 0.0000f, 0.0000f, 0.0650f},
};
constexpr float kKickHitT = 0.24f;
constexpr float kKickTime = 0.62f;
constexpr float kStompImpactT = 0.26f;
constexpr float kStompAirHoldT = 0.20f;
constexpr float kStompTime = 0.74f;

inline float Ease(int kind, float u) {
  u = std::max(0.0f, std::min(1.0f, u));
  if (kind == 1) return u * u * u;
  if (kind == 2) return 1.0f - (1.0f - u) * (1.0f - u);
  if (kind == 3) return u * u * (3.0f - 2.0f * u);
  return u;
}

inline Pose Sample(const float (*k)[15], int n, float t) {
  t = std::max(k[0][0], std::min(k[n - 1][0], t));
  int i = 0;
  while (i < n - 2 && t > k[i + 1][0]) ++i;
  const float* a = k[i];
  const float* b = k[i + 1];
  const float u = (t - a[0]) / (b[0] - a[0]);
  const float w = Ease(static_cast<int>(b[1]), u);
  float v[12];
  for (int c = 0; c < 12; ++c) v[c] = a[c + 2] + (b[c + 2] - a[c + 2]) * w;
  v[2] += b[14] * std::sin(3.14159265f * u);
  return {{v[0], v[1], v[2]}, v[3], {v[4], v[5], v[6]}, v[7], v[8], v[9], v[10], v[11]};
}

inline Pose KickAt(float t) { return Sample(kKick, 8, t); }
inline Pose StompAt(float t) { return Sample(kStomp, 8, t); }

}
