#include "john_lean.h"

#include <cmath>

namespace JohnLean {
namespace {
#include "john_lean_data.inc"

constexpr double kPi = 3.14159265358979323846;
constexpr int kRes = 15;

struct V3 {
  double x, y, z;
};
V3 Add(V3 a, V3 b) { return V3{a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 Sub(V3 a, V3 b) { return V3{a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 Mul(V3 a, double s) { return V3{a.x * s, a.y * s, a.z * s}; }
double Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
double Len(V3 a) { return std::sqrt(Dot(a, a)); }

struct Q {
  double x, y, z, w;
};
Q QAxis(double ax, double ay, double az, double rad) {
  const double l = std::sqrt(ax * ax + ay * ay + az * az);
  const double h = rad / 2, s = std::sin(h);
  return Q{ax / l * s, ay / l * s, az / l * s, std::cos(h)};
}
Q QMul(const Q& p, const Q& q) {
  return Q{p.w * q.x + p.x * q.w + p.y * q.z - p.z * q.y, p.w * q.y - p.x * q.z + p.y * q.w + p.z * q.x,
           p.w * q.z + p.x * q.y - p.y * q.x + p.z * q.w, p.w * q.w - p.x * q.x - p.y * q.y - p.z * q.z};
}
void QMatCol(const Q& qi, double R[3][3]) {
  const double n = std::sqrt(qi.x * qi.x + qi.y * qi.y + qi.z * qi.z + qi.w * qi.w);
  const double x = qi.x / n, y = qi.y / n, z = qi.z / n, w = qi.w / n;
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

struct State {
  Q rot[5];
  V3 root;
  double W[kNumBones][4][4];
  V3 head, com;
  double knee[2];
};

const int kSpineIdx[4] = {kB_spine00, kB_spine01, kB_spine02, kB_spine03};

void PoseOf(const double u[5], double tw, State& s) {
  const double bf = u[0], bs = u[1];
  for (int j = 0; j < 4; ++j) {
    const double lf = kLim[j][0], lb = kLim[j][1], ls = kLim[j][2], lt = kLim[j][3];
    const double ax = bf >= 0 ? -bf * lf / kLimSum[0] : -bf * lb / kLimSum[1];
    const double az = -bs * ls / kLimSum[2];
    const double ay = tw * lt / kLimSum[3];
    s.rot[1 + j] = QMul(QMul(QAxis(1, 0, 0, ax), QAxis(0, 0, 1, az)), QAxis(0, 1, 0, ay));
    if (j == 0) s.rot[0] = QMul(QAxis(1, 0, 0, ax * kPelvisShare), QAxis(0, 0, 1, az * kPelvisShare));
  }
  s.root = V3{kRootBind[0] + u[2], kRootBind[1] - u[4], kRootBind[2] - u[3]};
}

void Fk(State& s) {
  for (int i = 0; i < kNumBones; ++i) {
    double L[4][4];
    for (int r = 0; r < 4; ++r)
      for (int c = 0; c < 4; ++c) L[r][c] = kBind[i][r][c];
    int ri = -1;
    if (i == kB_pelvis) ri = 0;
    for (int j = 0; j < 4; ++j)
      if (i == kSpineIdx[j]) ri = 1 + j;
    if (ri >= 0) {
      double R[3][3], M[3][3];
      QMatCol(s.rot[ri], R);
      for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) {
          double a = 0;
          for (int m = 0; m < 3; ++m) a += R[m][r] * kBind[i][m][c];
          M[r][c] = a;
        }
      for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) L[r][c] = M[r][c];
    }
    if (i == kB_character_root) {
      L[3][0] = s.root.x;
      L[3][1] = s.root.y;
      L[3][2] = s.root.z;
    }
    const int p = kBoneParent[i];
    for (int r = 0; r < 4; ++r)
      for (int c = 0; c < 4; ++c) {
        if (p < 0) {
          s.W[i][r][c] = L[r][c];
        } else {
          double a = 0;
          for (int m = 0; m < 4; ++m) a += L[r][m] * s.W[p][m][c];
          s.W[i][r][c] = a;
        }
      }
  }
}

V3 Pos(const State& s, int i) { return V3{s.W[i][3][0], s.W[i][3][1], s.W[i][3][2]}; }
V3 Ankle(int side) { return V3{kAnkle[side][0], kAnkle[side][1], kAnkle[side][2]}; }

double KneeAngle(V3 hip, int side) {
  const double d = Len(Sub(Ankle(side), hip));
  const double a = kThigh[side], b = kShin[side];
  if (d >= a + b) return -(d - (a + b));
  double c = (a * a + b * b - d * d) / (2 * a * b);
  c = c < -1 ? -1 : (c > 1 ? 1 : c);
  return kPi - std::acos(c);
}

V3 KneePoint(V3 hip, int side) {
  const V3 dv = Sub(Ankle(side), hip);
  const double d = Len(dv);
  const double a = kThigh[side], b = kShin[side];
  const V3 u = Mul(dv, 1.0 / d);
  const double x = (a * a - b * b + d * d) / (2 * d);
  const double hh = a * a - x * x;
  const double h = std::sqrt(hh > 0 ? hh : 0.0);
  const V3 pole{0, 0, -1};
  V3 w = Sub(pole, Mul(u, Dot(pole, u)));
  w = Mul(w, 1.0 / Len(w));
  return Add(Add(hip, Mul(u, x)), Mul(w, h));
}

void StateOf(const double u[5], double tw, State& s) {
  PoseOf(u, tw, s);
  Fk(s);
  const V3 hips[2] = {Pos(s, kB_hip_l), Pos(s, kB_hip_r)};
  V3 pts[12];
  pts[0] = Add(Pos(s, kB_head), V3{0, 0.07, 0});
  pts[1] = Pos(s, kB_spine03);
  pts[2] = Pos(s, kB_spine01);
  pts[3] = Pos(s, kB_pelvis);
  pts[4] = Pos(s, kB_arm_l);
  pts[5] = Pos(s, kB_arm_r);
  for (int sd = 0; sd < 2; ++sd) {
    const V3 k = KneePoint(hips[sd], sd);
    pts[6 + sd] = Mul(Add(hips[sd], k), 0.5);
    pts[8 + sd] = Mul(Add(k, Ankle(sd)), 0.5);
    pts[10 + sd] = Ankle(sd);
    s.knee[sd] = KneeAngle(hips[sd], sd);
  }
  V3 c{0, 0, 0};
  double m = 0;
  for (int i = 0; i < 12; ++i) {
    c = Add(c, Mul(pts[i], kMass[i]));
    m += kMass[i];
  }
  s.com = Mul(c, 1.0 / m);
  s.head = Pos(s, kB_head);
}

double Balance(V3 com) {
  const double vx = com.x - kCom0[0], vz = com.z - kCom0[1];
  const double r = std::sqrt(vx * vx + vz * vz);
  if (r < 1e-9) return 0.0;
  const double dx = vx / r, dz = vz / r;
  const int n = static_cast<int>(sizeof(kSupport) / sizeof(kSupport[0]));
  double best = 1e9;
  for (int i = 0; i < n; ++i) {
    const double ax = kSupport[i][0], az = kSupport[i][1];
    const double bx = kSupport[(i + 1) % n][0], bz = kSupport[(i + 1) % n][1];
    const double ex = bx - ax, ez = bz - az;
    double nx = ez, nz = -ex;
    double nl = std::sqrt(nx * nx + nz * nz);
    if (nl == 0) nl = 1.0;
    nx /= nl;
    nz /= nl;
    const double den = dx * nx + dz * nz;
    if (den > 1e-9) {
      const double t = ((ax - kCom0[0]) * nx + (az - kCom0[1]) * nz) / den;
      if (t < best) best = t;
    }
  }
  return r / best;
}

void Residual(const double u[5], const V3& target, double tw, double wv, double wbal, double r[kRes], State& s) {
  StateOf(u, tw, s);
  const V3 e = Sub(s.head, target);
  r[0] = std::sqrt(kW_T) * e.x;
  r[1] = std::sqrt(wv) * e.y;
  r[2] = std::sqrt(kW_T) * e.z;
  r[3] = std::sqrt(kW_Mid) * (s.com.x - kCom0[0]);
  r[4] = std::sqrt(kW_Mid) * (s.com.z - kCom0[1]);
  const double over = Balance(s.com) - kBalFree;
  r[5] = std::sqrt(wbal) * (over > 0 ? over : 0.0);
  r[6] = std::sqrt(kW_B) * u[0];
  r[7] = std::sqrt(kW_B) * u[1];
  r[8] = std::sqrt(kW_D) * u[4];
  r[9] = std::sqrt(kW_S) * u[2];
  r[10] = std::sqrt(kW_S) * u[3];
  for (int sd = 0; sd < 2; ++sd) {
    const double k = s.knee[sd];
    r[11 + 2 * sd] = std::sqrt(kW_Leg) * (k < 0 ? -k : 0.0);
    const double ov = k - kKneeMax;
    r[12 + 2 * sd] = std::sqrt(kW_Leg) * (ov > 0 ? ov : 0.0);
  }
}

double Cost(const double r[kRes]) {
  double c = 0;
  for (int i = 0; i < kRes; ++i) c += r[i] * r[i];
  return c;
}

void Clip(double u[5]) {
  for (int k = 0; k < 5; ++k) u[k] = u[k] < kLo[k] ? kLo[k] : (u[k] > kHi[k] ? kHi[k] : u[k]);
}

bool Solve5(double M[5][5], double b[5], double x[5]) {
  for (int c = 0; c < 5; ++c) {
    int p = c;
    for (int r = c + 1; r < 5; ++r)
      if (std::fabs(M[r][c]) > std::fabs(M[p][c])) p = r;
    if (std::fabs(M[p][c]) < 1e-300) return false;
    if (p != c) {
      for (int k = 0; k < 5; ++k) {
        const double t = M[c][k];
        M[c][k] = M[p][k];
        M[p][k] = t;
      }
      const double t = b[c];
      b[c] = b[p];
      b[p] = t;
    }
    for (int r = c + 1; r < 5; ++r) {
      const double f = M[r][c] / M[c][c];
      for (int k = c; k < 5; ++k) M[r][k] -= f * M[c][k];
      b[r] -= f * b[c];
    }
  }
  for (int r = 4; r >= 0; --r) {
    double a = b[r];
    for (int k = r + 1; k < 5; ++k) a -= M[r][k] * x[k];
    x[r] = a / M[r][r];
  }
  return true;
}

}

const char* OutBoneName(int i) {
  static const char* const k[5] = {"pelvis", "spine00", "spine01", "spine02", "spine03"};
  return (i >= 0 && i < 5) ? k[i] : "";
}

const double* CrouchedNeutral() { return kCrouchU; }

void Solve(const double offset[3], double twist, const double* warm, const Options& opt, Pose& out) {
  const V3 target{kHead0[0] + offset[0], kHead0[1] - offset[2], kHead0[2] - offset[1]};
  const double wv = opt.heightWeight < 0 ? kW_T : opt.heightWeight;
  const double wbal = opt.balanceBarrier ? kW_Bal : 0.0;
  double u[5] = {0, 0, 0, 0, 0};
  if (warm)
    for (int k = 0; k < 5; ++k) u[k] = warm[k];
  Clip(u);
  State s, sn, sj;
  double r[kRes], rn[kRes], rj[kRes];
  double lam = 1e-3;
  Residual(u, target, twist, wv, wbal, r, s);
  double cost = Cost(r);
  for (int it = 0; it < opt.iterations; ++it) {
    double J[kRes][5];
    for (int k = 0; k < 5; ++k) {
      double uj[5];
      for (int m = 0; m < 5; ++m) uj[m] = u[m];
      uj[k] += 1e-5;
      Clip(uj);
      Residual(uj, target, twist, wv, wbal, rj, sj);
      for (int i = 0; i < kRes; ++i) J[i][k] = (rj[i] - r[i]) / 1e-5;
    }
    double A[5][5], g[5];
    for (int a = 0; a < 5; ++a) {
      g[a] = 0;
      for (int i = 0; i < kRes; ++i) g[a] += J[i][a] * r[i];
      for (int c = 0; c < 5; ++c) {
        A[a][c] = 0;
        for (int i = 0; i < kRes; ++i) A[a][c] += J[i][a] * J[i][c];
      }
    }
    bool improved = false;
    double step[5] = {0, 0, 0, 0, 0};
    for (int tries = 0; tries < 8; ++tries) {
      double M[5][5], b[5];
      for (int a = 0; a < 5; ++a) {
        for (int c = 0; c < 5; ++c) M[a][c] = A[a][c];
        M[a][a] += lam * (A[a][a] + 1e-9);
        b[a] = -g[a];
      }
      if (!Solve5(M, b, step)) break;
      double un[5];
      for (int k = 0; k < 5; ++k) un[k] = u[k] + step[k];
      Clip(un);
      Residual(un, target, twist, wv, wbal, rn, sn);
      const double cn = Cost(rn);
      if (cn < cost) {
        for (int k = 0; k < 5; ++k) u[k] = un[k];
        for (int i = 0; i < kRes; ++i) r[i] = rn[i];
        s = sn;
        cost = cn;
        lam = lam / 3 > 1e-7 ? lam / 3 : 1e-7;
        improved = true;
        break;
      }
      lam *= 4;
    }
    double smax = 0;
    for (int k = 0; k < 5; ++k) smax = std::fmax(smax, std::fabs(step[k]));
    if (!improved || smax < 1e-7) break;
  }
  for (int k = 0; k < 5; ++k) out.u[k] = u[k];
  out.twist = twist;
  for (int i = 0; i < 5; ++i) {
    Q q = s.rot[i];
    const double n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    const double sg = q.w < 0 ? -1.0 : 1.0;
    out.rot[i].x = static_cast<float>(sg * q.x / n);
    out.rot[i].y = static_cast<float>(sg * q.y / n);
    out.rot[i].z = static_cast<float>(sg * q.z / n);
    out.rot[i].w = static_cast<float>(sg * q.w / n);
  }
  out.rootTranslation[0] = static_cast<float>(s.root.x);
  out.rootTranslation[1] = static_cast<float>(s.root.y);
  out.rootTranslation[2] = static_cast<float>(s.root.z);
  out.head[0] = s.head.x;
  out.head[1] = s.head.y;
  out.head[2] = s.head.z;
  out.com[0] = s.com.x;
  out.com[1] = s.com.y;
  out.com[2] = s.com.z;
  out.knee[0] = s.knee[0];
  out.knee[1] = s.knee[1];
  out.balance = Balance(s.com);
  out.headError = Len(Sub(s.head, target));
}

void DeadZone(double dirDeg, double crouch01, double& natural, double& hard) {
  const double step = 360.0 / kDirs;
  double a = std::fmod(dirDeg, 360.0);
  if (a < 0) a += 360.0;
  const double x = a / step;
  const int i = static_cast<int>(std::floor(x)) % kDirs;
  const int j = (i + 1) % kDirs;
  const double f = x - std::floor(x);
  const double c = crouch01 < 0 ? 0 : (crouch01 > 1 ? 1 : crouch01);
  double v[2];
  for (int k = 0; k < 2; ++k) {
    const double st = kDeadZone[0][k][i] + (kDeadZone[0][k][j] - kDeadZone[0][k][i]) * f;
    const double cr = kDeadZone[1][k][i] + (kDeadZone[1][k][j] - kDeadZone[1][k][i]) * f;
    v[k] = st + (cr - st) * c;
  }
  natural = v[0];
  hard = v[1];
}

Split SplitHeadPose(double side, double fwd, double down) {
  Split o;
  double c = down / kCrouchDrop;
  o.crouch01 = c < 0 ? 0 : (c > 1 ? 1 : c);
  const double h = std::sqrt(side * side + fwd * fwd);
  double phi = std::atan2(side, fwd) * 180.0 / kPi;
  phi = std::fmod(phi, 360.0);
  if (phi < 0) phi += 360.0;
  double nat, hard;
  DeadZone(phi, o.crouch01, nat, hard);
  o.zone = nat;
  const double k = (h <= nat || h < 1e-9) ? 1.0 : nat / h;
  o.lean[0] = side * k;
  o.lean[1] = fwd * k;
  o.lean[2] = down;
  o.step[0] = side * (1 - k);
  o.step[1] = fwd * (1 - k);
  return o;
}

}
