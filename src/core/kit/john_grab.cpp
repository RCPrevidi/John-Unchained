#include "john_grab.h"

#include <cmath>
#include <cstring>

namespace JohnGrab {
namespace {

using JohnContact::Prism;
using JohnHand::HandDeg;
using JohnHand::Quat;
using JohnHand::Side;

#include "john_grab_data.inc"

int S(Side side) { return side == JohnHand::kRight ? 1 : 0; }

void Copy(const double a[4][4], double b[4][4]) {
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 4; ++c) b[r][c] = a[r][c];
}

void Dir(const float v[3], const double W[4][4], double o[3]) {
  for (int c = 0; c < 3; ++c) o[c] = v[0] * W[0][c] + v[1] * W[1][c] + v[2] * W[2][c];
}

bool PalmClear(int s, const double W[4][4], JohnContact::SdfFn sdf, void* user) {
  for (int i = 0; i < 9; ++i) {
    double p[3];
    Dir(kPalm[s][i], W, p);
    for (int c = 0; c < 3; ++c) p[c] += W[3][c];
    if (sdf(p, user) <= 0) return false;
  }
  return true;
}

bool FingersFree(Side side, const double W[4][4], JohnContact::SdfFn sdf, void* user) {
  for (int f = 0; f < 4; ++f)
    for (int b = 0; b < 3; ++b)
      if (!JohnContact::FingerClear(side, W, f, kBend[b], 0.0, sdf, user)) return false;
  return true;
}

bool ThumbFree(Side side, const double W[4][4], JohnContact::SdfFn sdf, void* user) {
  for (int i = 0; i < kThumbs; ++i)
    if (JohnContact::FingerClear(side, W, 4, kBend[0], kThumb[i], sdf, user)) return true;
  return false;
}

bool Seat(Side side, const double W[4][4], JohnContact::SdfFn sdf, void* user, double out[4][4], bool thumb = false,
          bool far = false) {
  const int s = S(side);
  double n[3], l[3], best = 1e30;
  Dir(kNormal[s], W, n);
  Dir(kLong[s], W, l);
  double M[4][4];
  Copy(W, M);
  const auto clear = [&](double near_, int k, int slide) {
    for (int c = 0; c < 3; ++c) M[3][c] = W[3][c] + n[c] * (near_ - k * kStepM) + l[c] * kSlide[slide];
    return PalmClear(s, M, sdf, user) && FingersFree(side, M, sdf, user) && (!thumb || ThumbFree(side, M, sdf, user));
  };
  const auto search = [&](double near_, int steps) {
    for (int i = 0; i < kSlides; ++i) {
      const double aside = 1.5 * std::fabs(double(kSlide[i]));
      if (aside >= best || clear(near_, 0, i) || !clear(near_, steps, i)) continue;
      int lo = 0, hi = steps;
      while (hi - lo > 1) {
        const int mid = (lo + hi) / 2;
        (clear(near_, mid, i) ? hi : lo) = mid;
      }
      const double cost = std::fabs(near_ - hi * kStepM) + aside;
      if (cost >= best) continue;
      best = cost;
      Copy(W, out);
      for (int c = 0; c < 3; ++c) out[3][c] += n[c] * (near_ - hi * kStepM) + l[c] * kSlide[i];
    }
  };
  search(kIn, kSteps);
  if (far && best >= 1e29) search(kInFar, kStepsFar);
  return best < 1e29;
}

void Close(Side side, const double W[4][4], JohnContact::SdfFn sdf, void* user, Quat out[JohnHand::kJointCount]) {
  HandDeg target, deg;
  for (int j = 0; j < JohnHand::kJointCount; ++j) target.j[j].curl = static_cast<float>(kReach * JohnContact::ClosedDeg(side, j));
  double oppose = 0;
  for (int i = 0; i < kThumbs; ++i) {
    oppose = kThumb[i];
    if (JohnContact::FingerClear(side, W, 4, kBend[0], oppose, sdf, user)) break;
  }
  target.j[12].side = static_cast<float>(oppose);
  JohnContact::CloseHandSoft(side, W, sdf, user, target, deg);
  JohnHand::JointQuats(side, deg, out);
}

struct Near {
  const Prism* p[64];
  float box[64][4];
  int n;
};

double NearSdf(const double q[3], void* user) {
  const Near* g = static_cast<const Near*>(user);
  double best = 0.04 * 0.04;
  for (int i = 0; i < g->n; ++i) {
    const Prism& pr = *g->p[i];
    const double x = q[0], y = q[1], z = q[2];
    const double oz = z < pr.z0 ? pr.z0 - z : (z > pr.z1 ? z - pr.z1 : 0.0);
    const float* b = g->box[i];
    const double ox = x < b[0] ? b[0] - x : (x > b[1] ? x - b[1] : 0.0);
    const double oy = y < b[2] ? b[2] - y : (y > b[3] ? y - b[3] : 0.0);
    if (ox * ox + oy * oy + oz * oz >= best) continue;
    bool inside = true;
    double d2 = 1e30;
    for (int k = 0, m = pr.n - 1; k < pr.n; m = k++) {
      const double ax = pr.xy[2 * m], ay = pr.xy[2 * m + 1], ex = pr.xy[2 * k] - ax, ey = pr.xy[2 * k + 1] - ay;
      const double px = x - ax, py = y - ay, ll = ex * ex + ey * ey;
      if (ll <= 1e-18) continue;
      if (px * ey - py * ex > 0) inside = false;
      const double t = px * ex + py * ey;
      const double u = t <= 0 ? 0.0 : (t >= ll ? 1.0 : t / ll);
      const double vx = px - u * ex, vy = py - u * ey;
      d2 = std::fmin(d2, vx * vx + vy * vy);
    }
    if (inside) d2 = 0;
    d2 += oz * oz;
    if (d2 <= 0) return -1.0;
    best = std::fmin(best, d2);
  }
  return std::sqrt(best);
}

struct Capsule {
  double a[3], b[3], r;
};

double CapsuleSdf(const double p[3], void* user) {
  const Capsule* c = static_cast<const Capsule*>(user);
  double e[3], ee = 0, u = 0, d2 = 0;
  for (int k = 0; k < 3; ++k) {
    e[k] = c->b[k] - c->a[k];
    ee += e[k] * e[k];
    u += (p[k] - c->a[k]) * e[k];
  }
  u = ee > 0 ? std::fmin(1.0, std::fmax(0.0, u / ee)) : 0.0;
  for (int k = 0; k < 3; ++k) {
    const double d = p[k] - c->a[k] - u * e[k];
    d2 += d * d;
  }
  return std::sqrt(d2) - c->r;
}

struct Box {
  double m[4][4], h[3];
};

double BoxSdf(const double p[3], void* user) {
  const Box* b = static_cast<const Box*>(user);
  double out2 = 0, in = -1e30;
  for (int k = 0; k < 3; ++k) {
    double d = 0;
    for (int c = 0; c < 3; ++c) d += (p[c] - b->m[3][c]) * b->m[k][c];
    d = std::fabs(d) - b->h[k];
    out2 += d > 0 ? d * d : 0;
    in = std::fmax(in, d);
  }
  return in > 0 ? std::sqrt(out2) : in;
}

void FillNear(const Gun* g, const double wrist_in_gun[4][4], Near* near_) {
  near_->n = 0;
  for (int i = 0; g != nullptr && i < g->count && near_->n < 64; ++i) {
    const Prism& p = g->prisms[i];
    if (p.z0 - 0.22 >= wrist_in_gun[3][2] || p.z1 + 0.22 <= wrist_in_gun[3][2]) continue;
    float* b = near_->box[near_->n];
    b[0] = b[2] = 1e9f;
    b[1] = b[3] = -1e9f;
    for (int k = 0; k < p.n; ++k) {
      b[0] = std::fmin(b[0], p.xy[2 * k]);
      b[1] = std::fmax(b[1], p.xy[2 * k]);
      b[2] = std::fmin(b[2], p.xy[2 * k + 1]);
      b[3] = std::fmax(b[3], p.xy[2 * k + 1]);
    }
    near_->p[near_->n++] = &p;
  }
}

struct HandSurface {
  double a[15][3], b[15][3], r[15];
  double c[3], ax[3][3], h[3];
};

void MakeHandSurface(Side side, const double W[4][4], const Quat q[JohnHand::kJointCount], HandSurface* hs) {
  const int s = S(side);
  JohnContact::HandCapsules(side, W, q, hs->a, hs->b, hs->r);
  Dir(kPalmBox[s][0], W, hs->c);
  for (int c = 0; c < 3; ++c) hs->c[c] += W[3][c];
  for (int k = 0; k < 3; ++k) Dir(kPalmBox[s][1 + k], W, hs->ax[k]);
  for (int k = 0; k < 3; ++k) hs->h[k] = kPalmBox[s][4][k];
}

double HandSdf(const double p[3], const HandSurface& hs) {
  double best = 1e30;
  for (int i = 0; i < 15; ++i) {
    double e[3], ee = 0, u = 0, d2 = 0;
    for (int k = 0; k < 3; ++k) {
      e[k] = hs.b[i][k] - hs.a[i][k];
      ee += e[k] * e[k];
      u += (p[k] - hs.a[i][k]) * e[k];
    }
    u = ee > 0 ? std::fmin(1.0, std::fmax(0.0, u / ee)) : 0.0;
    for (int k = 0; k < 3; ++k) {
      const double d = p[k] - hs.a[i][k] - u * e[k];
      d2 += d * d;
    }
    best = std::fmin(best, std::sqrt(d2) - hs.r[i]);
  }
  double out2 = 0, in = -1e30;
  for (int k = 0; k < 3; ++k) {
    double d = 0;
    for (int c = 0; c < 3; ++c) d += (p[c] - hs.c[c]) * hs.ax[k][c];
    d = std::fabs(d) - hs.h[k];
    out2 += d > 0 ? d * d : 0;
    in = std::fmax(in, d);
  }
  return std::fmin(best, std::sqrt(out2) + std::fmin(in, 0.0));
}

struct GunAndHand {
  Near near_;
  HandSurface hand;
};

double GunAndHandSdf(const double p[3], void* user) {
  GunAndHand* g = static_cast<GunAndHand*>(user);
  return std::fmin(NearSdf(p, &g->near_), HandSdf(p, g->hand));
}

struct Last {
  const Gun* gun;
  bool ok;
  double W[4][4], seated[4][4];
  Quat q[JohnHand::kJointCount];
};
Last g_last[2];

const Gun* Find(const char* token) {
  if (token != nullptr)
    for (const Gun& g : kGuns)
      if (std::strcmp(g.token, token) == 0) return &g;
  return nullptr;
}

}

bool GunPrisms(const char* weapon_token, JohnContact::PrismSet* out) {
  const Gun* g = Find(weapon_token);
  if (g == nullptr) return false;
  out->prisms = g->prisms;
  out->count = g->count;
  return true;
}

static bool WrapWith(Side side, const double wrist[4][4], JohnContact::SdfFn sdf, void* user, Quat out[JohnHand::kJointCount],
                     double seated[4][4], bool thumb, bool far) {
  double M[4][4];
  const bool ok = Seat(side, wrist, sdf, user, M, thumb, far);
  if (!ok) Copy(wrist, M);
  if (ok)
    Close(side, M, sdf, user, out);
  else
    JohnHand::JointQuats(side, JohnHand::Grab(), out);
  if (seated != nullptr) Copy(M, seated);
  return ok;
}

bool WrapSdf(Side side, const double wrist[4][4], JohnContact::SdfFn sdf, void* user, Quat out[JohnHand::kJointCount],
             double seated[4][4]) {
  return WrapWith(side, wrist, sdf, user, out, seated, false, false);
}

bool WrapGun(Side side, const double wrist_in_gun[4][4], const char* weapon_token, Quat out[JohnHand::kJointCount],
             double seated[4][4]) {
  Last& last = g_last[S(side)];
  const Gun* g = Find(weapon_token);
  bool same = g != nullptr && last.gun == g;
  for (int r = 0; r < 4 && same; ++r)
    for (int c = 0; c < 3; ++c)
      if (std::fabs(last.W[r][c] - wrist_in_gun[r][c]) > (r == 3 ? 0.0015 : 0.01)) same = false;
  if (!same) {
    Near near_;
    FillNear(g, wrist_in_gun, &near_);
    last.gun = g;
    Copy(wrist_in_gun, last.W);
    last.ok = WrapWith(side, wrist_in_gun, NearSdf, &near_, last.q, last.seated, false, true);
  }
  for (int j = 0; j < JohnHand::kJointCount; ++j) out[j] = last.q[j];
  if (seated != nullptr) Copy(last.seated, seated);
  return last.ok;
}

bool WrapGunAndHand(Side side, const double wrist_in_gun[4][4], const char* weapon_token, Side other,
                    const double other_wrist_in_gun[4][4], const Quat other_q[JohnHand::kJointCount], Quat out[JohnHand::kJointCount],
                    double seated[4][4]) {
  GunAndHand gh;
  FillNear(Find(weapon_token), wrist_in_gun, &gh.near_);
  MakeHandSurface(other, other_wrist_in_gun, other_q, &gh.hand);
  return WrapWith(side, wrist_in_gun, GunAndHandSdf, &gh, out, seated, true, true);
}

bool WrapCapsule(Side side, const double wrist[4][4], const double a[3], const double b[3], double r,
                 Quat out[JohnHand::kJointCount], double seated[4][4]) {
  Capsule c;
  for (int k = 0; k < 3; ++k) {
    c.a[k] = a[k];
    c.b[k] = b[k];
  }
  c.r = r;
  return WrapSdf(side, wrist, CapsuleSdf, &c, out, seated);
}

bool WrapBox(Side side, const double wrist[4][4], const double box[4][4], const double half[3], Quat out[JohnHand::kJointCount],
             double seated[4][4]) {
  Box b;
  Copy(box, b.m);
  for (int k = 0; k < 3; ++k) b.h[k] = half[k];
  return WrapSdf(side, wrist, BoxSdf, &b, out, seated);
}

int AmmoHold(Side side, const char* weapon_token, int rounds_left, float phase, Quat out[JohnHand::kJointCount],
             float round_xf[8][12]) {
  const int s = S(side);
  const AmmoGun* g = nullptr;
  for (const AmmoGun& a : kAmmoGuns)
    if (weapon_token != nullptr && std::strcmp(a.token, weapon_token) == 0) g = &a;
  if (g == nullptr || rounds_left <= 0) {
    JohnHand::JointQuats(side, JohnHand::Grab(), out);
    return 0;
  }
  const int n = rounds_left < g->count ? rounds_left : g->count;
  const float* p = kAmmoPose[s][g->first + n - 1];
  const float t = std::fmin(1.0f, std::fmax(0.0f, phase));
  const int i = t * 4 < 3 ? static_cast<int>(t * 4) : 3;
  const float u = t * 4 - i;
  const float* a = p + 12 + 4 * i;
  HandDeg deg;
  for (int j = 0; j < 12; ++j) deg.j[j].curl = p[j];
  deg.j[12].side = a[0] + (a[4] - a[0]) * u;
  for (int k = 0; k < 3; ++k) deg.j[12 + k].curl = a[1 + k] + (a[5 + k] - a[1 + k]) * u;
  JohnHand::JointQuats(side, deg, out);
  for (int r = 0; r < n; ++r) {
    for (int k = 0; k < 9; ++k) round_xf[r][k] = kAmmoAxes[s][k / 3][k % 3];
    for (int k = 0; k < 3; ++k)
      round_xf[r][9 + k] = p[32 + 3 * r + k] - kAmmoAxes[s][2][k] * (g->tail + (r == n - 1 ? kAmmoPush * t : 0.0f));
  }
  return n;
}

void WatchHold(Side side, Quat out[JohnHand::kJointCount], float watch_xf[12]) {
  const int s = S(side);
  HandDeg deg;
  for (int j = 0; j < JohnHand::kJointCount; ++j) {
    deg.j[j].curl = kWatchDeg[s][j][0];
    deg.j[j].side = kWatchDeg[s][j][1];
  }
  JohnHand::JointQuats(side, deg, out);
  for (int k = 0; k < 12; ++k) watch_xf[k] = kWatchXf[s][k];
}

void FlywheelHold(Side side, Quat out[JohnHand::kJointCount], float axle_xf[12]) {
  const int s = S(side);
  HandDeg deg;
  for (int j = 0; j < JohnHand::kJointCount; ++j) {
    deg.j[j].curl = kFlywheelDeg[s][j][0];
    deg.j[j].side = kFlywheelDeg[s][j][1];
  }
  JohnHand::JointQuats(side, deg, out);
  for (int k = 0; k < 12; ++k) axle_xf[k] = kFlywheelAxle[s][k];
}

bool FlywheelPivot(const char* weapon_token, float pivot[3], float com[3]) {
  if (weapon_token == nullptr) return false;
  for (const FlywheelGun& g : kFlywheelGuns)
    if (std::strcmp(g.token, weapon_token) == 0) {
      for (int k = 0; k < 3; ++k) {
        pivot[k] = g.pivot[k];
        com[k] = g.com[k];
      }
      return true;
    }
  return false;
}

}
