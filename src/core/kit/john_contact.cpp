#include "john_contact.h"

#include <cmath>

namespace JohnContact {
namespace {
#include "john_contact_data.inc"

using JohnHand::HandDeg;

struct Chain {
  int s, f;
  bool soft;
  int J(int k) const { return f * 3 + k; }
  double Radius(int k) const {
    const double r = kCapR[s][J(k)];
    return soft && f != 4 ? std::fmin(r, 0.0105) - (k == 0 ? 0.003 : 0.001) : r;
  }
};

void QAxis(const float a[3], double deg, double q[4]) {
  const double l = std::sqrt(double(a[0]) * a[0] + double(a[1]) * a[1] + double(a[2]) * a[2]);
  if (l == 0.0) {
    q[0] = q[1] = q[2] = 0.0;
    q[3] = 1.0;
    return;
  }
  const double h = deg * 3.14159265358979323846 / 360.0, s = std::sin(h);
  q[0] = a[0] / l * s;
  q[1] = a[1] / l * s;
  q[2] = a[2] / l * s;
  q[3] = std::cos(h);
}

void QMul(const double a[4], const double b[4], double o[4]) {
  const double x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
  const double y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
  const double z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
  const double w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
  o[0] = x;
  o[1] = y;
  o[2] = z;
  o[3] = w;
}

void QMatCol(const double qi[4], double R[3][3]) {
  const double n = std::sqrt(qi[0] * qi[0] + qi[1] * qi[1] + qi[2] * qi[2] + qi[3] * qi[3]);
  const double x = qi[0] / n, y = qi[1] / n, z = qi[2] / n, w = qi[3] / n;
  R[0][0] = 1 - 2 * (y * y + z * z);
  R[0][1] = 2 * (x * y - z * w);
  R[0][2] = 2 * (x * z + y * w);
  R[1][0] = 2 * (x * y + z * w);
  R[1][1] = 1 - 2 * (x * x + z * z);
  R[1][2] = 2 * (y * z - x * w);
  R[2][0] = 2 * (x * z - y * w);
  R[2][1] = 2 * (y * z + x * w);
  R[2][2] = 1 - 2 * (x * x + y * y);
}

void FramesQ(const Chain& c, const double W[4][4], const double qs[3][4], double F[3][4][4]) {
  const double(*P)[4] = W;
  for (int k = 0; k < 3; ++k) {
    const int j = c.J(k);
    const double* q = qs[k];
    double R[3][3];
    QMatCol(q, R);
    double L[4][4];
    for (int r = 0; r < 4; ++r)
      for (int cc = 0; cc < 4; ++cc) L[r][cc] = kBindLocal[c.s][j][r][cc];
    for (int r = 0; r < 3; ++r)
      for (int cc = 0; cc < 3; ++cc) {
        double acc = 0;
        for (int m = 0; m < 3; ++m) acc += R[m][r] * kBindLocal[c.s][j][m][cc];
        L[r][cc] = acc;
      }
    for (int r = 0; r < 4; ++r)
      for (int cc = 0; cc < 4; ++cc) {
        double acc = 0;
        for (int m = 0; m < 4; ++m) acc += L[r][m] * P[m][cc];
        F[k][r][cc] = acc;
      }
    P = F[k];
  }
}

void Frames(const Chain& c, const double W[4][4], const double t[3], double side, double F[3][4][4]) {
  double qs[3][4];
  for (int k = 0; k < 3; ++k) {
    const int j = c.J(k);
    QAxis(kCurlAxis[c.s][j], t[k] * kClosed[c.s][j], qs[k]);
    if (k == 0 && side != 0.0) {
      double q[4], o[4];
      QAxis(kSideAxis[c.s][j], side, q);
      QMul(q, qs[k], o);
      for (int m = 0; m < 4; ++m) qs[k][m] = o[m];
    }
  }
  FramesQ(c, W, qs, F);
}

int FirstHit(const Chain& c, const double W[4][4], const double t[3], double side, SdfFn sdf, void* user) {
  double F[3][4][4];
  Frames(c, W, t, side, F);
  for (int k = 0; k < 3; ++k) {
    if (k == 0 && c.f == 4) continue;
    const int j = c.J(k);
    double a[3], e[3];
    for (int m = 0; m < 3; ++m) {
      a[m] = F[k][3][m];
      e[m] = kCapEnd[c.s][j][0] * F[k][0][m] + kCapEnd[c.s][j][1] * F[k][1][m] + kCapEnd[c.s][j][2] * F[k][2][m] +
             F[k][3][m];
    }
    const double r = c.Radius(k), dx = e[0] - a[0], dy = e[1] - a[1], dz = e[2] - a[2];
    const double step = std::sqrt(dx * dx + dy * dy + dz * dz) / (kNpts - 1);
    for (int i = 0; i < kNpts;) {
      const double u = double(i) / (kNpts - 1);
      const double p[3] = {a[0] + dx * u, a[1] + dy * u, a[2] + dz * u};
      const double d = sdf(p, user);
      if (d - r <= 0) return k;
      i += c.soft && d - r > step ? (d - r < step * kNpts ? static_cast<int>((d - r) / step) : kNpts) : 1;
    }
  }
  return -1;
}

void CloseFinger(const Chain& c, const double W[4][4], SdfFn sdf, void* user, const double target[3], double side,
                 double t[3], int st[3]) {
  for (int k = 0; k < 3; ++k) {
    t[k] = target[k] < kOpen ? target[k] : double(kOpen);
    st[k] = kNone;
  }
  if (FirstHit(c, W, t, side, sdf, user) >= 0) {
    st[0] = st[1] = st[2] = kBlocked;
    return;
  }
  for (;;) {
    bool active[3];
    int nActive = 0;
    for (int k = 0; k < 3; ++k) {
      active[k] = st[k] == kNone && t[k] < target[k] - 1e-12;
      if (st[k] == kNone && !active[k]) st[k] = kTarget;
      nActive += active[k] ? 1 : 0;
    }
    if (nActive == 0) break;
    double nt[3];
    for (int k = 0; k < 3; ++k) nt[k] = active[k] ? std::fmin(target[k], t[k] + kStep) : t[k];
    if (FirstHit(c, W, nt, side, sdf, user) < 0) {
      for (int k = 0; k < 3; ++k) t[k] = nt[k];
      continue;
    }
    double lo = 0, hi = 1, span = 0;
    for (int k = 0; k < 3; ++k)
      if (active[k]) span = std::fmax(span, nt[k] - t[k]);
    while ((hi - lo) * span > kTol) {
      const double mid = (lo + hi) / 2;
      double tm[3];
      for (int k = 0; k < 3; ++k) tm[k] = t[k] + (nt[k] - t[k]) * mid;
      if (FirstHit(c, W, tm, side, sdf, user) < 0)
        lo = mid;
      else
        hi = mid;
    }
    double th[3];
    for (int k = 0; k < 3; ++k) th[k] = t[k] + (nt[k] - t[k]) * hi;
    int hk = FirstHit(c, W, th, side, sdf, user);
    for (int k = 0; k < 3; ++k) t[k] = t[k] + (nt[k] - t[k]) * lo;
    bool anyBefore = false;
    for (int k = 0; k <= hk && k < 3; ++k) anyBefore = anyBefore || active[k];
    if (hk < 0 || !anyBefore) hk = 2;
    for (int k = 0; k <= hk; ++k)
      if (st[k] == kNone) st[k] = kContact;
  }
}

double SegDist(double px, double py, double ax, double ay, double bx, double by) {
  const double ex = bx - ax, ey = by - ay, rx = px - ax, ry = py - ay;
  const double ee = ex * ex + ey * ey;
  double u = ee > 0 ? (rx * ex + ry * ey) / ee : 0;
  u = u < 0 ? 0 : (u > 1 ? 1 : u);
  const double dx = rx - u * ex, dy = ry - u * ey;
  return std::sqrt(dx * dx + dy * dy);
}

void CloseAll(JohnHand::Side side, const double wrist[4][4], SdfFn sdf, void* user, const HandDeg& target, HandDeg& out,
              int* state, bool soft) {
  const int s = side == JohnHand::kRight ? 1 : 0;
  for (int f = 0; f < 5; ++f) {
    const Chain c{s, f, soft};
    double tgt[3], t[3];
    int st[3];
    for (int k = 0; k < 3; ++k) tgt[k] = target.j[c.J(k)].curl / kClosed[s][c.J(k)];
    const double sideDeg = target.j[c.J(0)].side;
    CloseFinger(c, wrist, sdf, user, tgt, sideDeg, t, st);
    for (int k = 0; k < 3; ++k) {
      out.j[c.J(k)].curl = static_cast<float>(t[k] * kClosed[s][c.J(k)]);
      out.j[c.J(k)].side = k == 0 ? static_cast<float>(sideDeg) : 0.f;
      if (state) state[c.J(k)] = st[k];
    }
  }
}

}

void CloseHand(JohnHand::Side side, const double wrist[4][4], SdfFn sdf, void* user, const HandDeg& target, HandDeg& out,
               int* state) {
  CloseAll(side, wrist, sdf, user, target, out, state, false);
}

void CloseHandSoft(JohnHand::Side side, const double wrist[4][4], SdfFn sdf, void* user, const HandDeg& target, HandDeg& out,
                   int* state) {
  CloseAll(side, wrist, sdf, user, target, out, state, true);
}

bool FingerClear(JohnHand::Side side, const double wrist[4][4], int finger, double t, double sideDeg, SdfFn sdf, void* user) {
  const Chain c{side == JohnHand::kRight ? 1 : 0, finger, true};
  const double tt[3] = {t, t, t};
  return FirstHit(c, wrist, tt, sideDeg, sdf, user) < 0;
}

double ClosedDeg(JohnHand::Side side, int joint) { return kClosed[side == JohnHand::kRight ? 1 : 0][joint]; }

void HandCapsules(JohnHand::Side side, const double wrist[4][4], const JohnHand::Quat q[JohnHand::kJointCount],
                  double a[JohnHand::kJointCount][3], double b[JohnHand::kJointCount][3], double r[JohnHand::kJointCount]) {
  const int s = side == JohnHand::kRight ? 1 : 0;
  for (int f = 0; f < 5; ++f) {
    const Chain c{s, f, false};
    double qs[3][4], F[3][4][4];
    for (int k = 0; k < 3; ++k) {
      const JohnHand::Quat& v = q[c.J(k)];
      qs[k][0] = v.x;
      qs[k][1] = v.y;
      qs[k][2] = v.z;
      qs[k][3] = v.w;
    }
    FramesQ(c, wrist, qs, F);
    for (int k = 0; k < 3; ++k) {
      const int j = c.J(k);
      for (int m = 0; m < 3; ++m) {
        a[j][m] = F[k][3][m];
        b[j][m] = kCapEnd[s][j][0] * F[k][0][m] + kCapEnd[s][j][1] * F[k][1][m] + kCapEnd[s][j][2] * F[k][2][m] + F[k][3][m];
      }
      r[j] = kCapR[s][j];
    }
  }
}

double PrismSdf(const Prism* prisms, int count, const double p[3]) {
  double best = 1e30;
  for (int i = 0; i < count; ++i) {
    const Prism& pr = prisms[i];
    double bx0 = 1e30, bx1 = -1e30, by0 = 1e30, by1 = -1e30;
    for (int k = 0; k < pr.n; ++k) {
      bx0 = std::fmin(bx0, pr.xy[2 * k]);
      bx1 = std::fmax(bx1, pr.xy[2 * k]);
      by0 = std::fmin(by0, pr.xy[2 * k + 1]);
      by1 = std::fmax(by1, pr.xy[2 * k + 1]);
    }
    const double ox = std::fmax(0.0, std::fmax(bx0 - p[0], p[0] - bx1));
    const double oy = std::fmax(0.0, std::fmax(by0 - p[1], p[1] - by1));
    const double oz = std::fmax(0.0, std::fmax(pr.z0 - p[2], p[2] - pr.z1));
    if (std::sqrt(ox * ox + oy * oy + oz * oz) > std::fmax(best, 0.0)) continue;
    double inside = -1e30, dseg = 1e30;
    for (int k = 0; k < pr.n; ++k) {
      const int k2 = (k + 1) % pr.n;
      const double ax = pr.xy[2 * k], ay = pr.xy[2 * k + 1], bx = pr.xy[2 * k2], by = pr.xy[2 * k2 + 1];
      const double ex = bx - ax, ey = by - ay, l = std::sqrt(ex * ex + ey * ey);
      if (l <= 1e-9) continue;
      const double nx = ey / l, ny = -ex / l;
      inside = std::fmax(inside, (p[0] - ax) * nx + (p[1] - ay) * ny);
      dseg = std::fmin(dseg, SegDist(p[0], p[1], ax, ay, bx, by));
    }
    const double dxy = inside <= 0 ? inside : dseg;
    const double dz = std::fmax(pr.z0 - p[2], p[2] - pr.z1);
    double d;
    if (dxy <= 0 && dz <= 0)
      d = std::fmax(dxy, dz);
    else {
      const double a = std::fmax(dxy, 0.0), b = std::fmax(dz, 0.0);
      d = std::sqrt(a * a + b * b);
    }
    best = std::fmin(best, d);
  }
  return best;
}

double PrismSetSdf(const double p[3], void* user) {
  const PrismSet* set = static_cast<const PrismSet*>(user);
  return PrismSdf(set->prisms, set->count, p);
}

}
