#include "john_hand.h"

#include <cmath>

namespace JohnHand {
namespace {
#include "john_hand_data.inc"

enum { kIndex = 0, kMiddle = 1, kRing = 2, kPinky = 3, kThumb = 4 };

constexpr double kPi = 3.14159265358979323846;

struct J2 {
  double curl, side;
};
struct Finger {
  J2 j[3];
};

J2 OfJ(const float a[2]) { return J2{a[0], a[1]}; }
Finger Of(const float t[3][2]) { return Finger{{OfJ(t[0]), OfJ(t[1]), OfJ(t[2])}}; }

J2 Lerp(const J2& a, const J2& b, double t) { return J2{a.curl + (b.curl - a.curl) * t, a.side + (b.side - a.side) * t}; }

Finger LerpFinger(const Finger& a, const Finger& b, double t) {
  const double t1 = 1 - (1 - t) * (1 - t);
  const double t2 = t * t;
  return Finger{{Lerp(a.j[0], b.j[0], t1), Lerp(a.j[1], b.j[1], t2), Lerp(a.j[2], b.j[2], t2)}};
}

double Clamp01(double x) { return x < 0 ? 0 : (x > 1 ? 1 : x); }

struct Q {
  double x, y, z, w;
};
Q QAxis(const float a[3], double deg) {
  const double l = std::sqrt(double(a[0]) * a[0] + double(a[1]) * a[1] + double(a[2]) * a[2]);
  if (l == 0.0) return Q{0, 0, 0, 1};
  const double h = deg * kPi / 360.0;
  const double s = std::sin(h);
  return Q{a[0] / l * s, a[1] / l * s, a[2] / l * s, std::cos(h)};
}
Q QMul(const Q& a, const Q& b) {
  return Q{a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
           a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

void Put(HandDeg& out, int finger, const Finger& f) {
  for (int k = 0; k < 3; ++k) {
    out.j[finger * 3 + k].curl = static_cast<float>(f.j[k].curl);
    out.j[finger * 3 + k].side = static_cast<float>(f.j[k].side);
  }
}

HandDeg FromTable(const float t[5][3][2]) {
  HandDeg out;
  for (int f = 0; f < 5; ++f) Put(out, f, Of(t[f]));
  return out;
}

int S(Side side) { return side == kRight ? 1 : 0; }

}

const char* JointName(Side side, int joint) {
  return (joint >= 0 && joint < kJointCount) ? kNames[S(side)][joint] : "";
}

Inputs FromTriggerGrip(float trigger, float squeeze) {
  Inputs in;
  in.squeeze = squeeze;
  in.trigger = trigger;
  in.trigNear = 1.f;
  in.trigTouch = 1.f;
  in.thumbNear = 1.f;
  in.thumbTouch = squeeze;
  return in;
}

HandDeg HandFromInputs(Side side, const Inputs& in) {
  const int s = S(side);
  const double squeeze = Clamp01(in.squeeze), trigger = Clamp01(in.trigger);
  const double trigNear = Clamp01(in.trigNear), trigTouch = Clamp01(in.trigTouch);
  const double thumbNear = Clamp01(in.thumbNear), thumbTouch = Clamp01(in.thumbTouch);
  HandDeg out;
  const double light = Clamp01((squeeze - kIdleEnd) / (kHoldFull - kIdleEnd));
  const double hard = Clamp01((squeeze - kHoldFull) / (1.0 - kHoldFull));
  for (int f = kMiddle; f <= kPinky; ++f)
    Put(out, f, LerpFinger(LerpFinger(Of(kIdle[f]), Of(kHold[s][f]), light), Of(kFist[f]), hard));
  Finger base;
  for (int k = 0; k < 3; ++k)
    base.j[k] = Lerp(Lerp(OfJ(kIndexOff[k]), OfJ(kIndexNear[k]), trigNear), OfJ(kIndexOnTrigger[k]), trigTouch);
  const Finger fistIndex = Of(kFist[kIndex]);
  const Finger byTrigger = LerpFinger(base, fistIndex, trigger * trigTouch);
  const Finger bySqueeze = LerpFinger(base, fistIndex, squeeze * trigTouch);
  Put(out, kIndex, byTrigger.j[0].curl >= bySqueeze.j[0].curl ? byTrigger : bySqueeze);
  const double t = std::fmax(thumbTouch, static_cast<double>(kThumbNearT) * thumbNear);
  Finger th = LerpFinger(Of(kThumbOff), Of(kThumbFist), t);
  th.j[0].side += kThumbArcDeg * std::sin(kPi * t);
  Put(out, kThumb, th);
  return out;
}

void JointQuats(Side side, const HandDeg& deg, Quat out[kJointCount]) {
  const int s = S(side);
  for (int j = 0; j < kJointCount; ++j) {
    Q q = QAxis(kAxes[s][j][0], deg.j[j].curl);
    if (deg.j[j].side != 0.f) q = QMul(QAxis(kAxes[s][j][1], deg.j[j].side), q);
    const double n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    const double sg = q.w < 0 ? -1.0 : 1.0;
    out[j].x = static_cast<float>(sg * q.x / n);
    out[j].y = static_cast<float>(sg * q.y / n);
    out[j].z = static_cast<float>(sg * q.z / n);
    out[j].w = static_cast<float>(sg * q.w / n);
  }
}

void HandQuatsFromInputs(Side side, const Inputs& in, Quat out[kJointCount]) {
  JointQuats(side, HandFromInputs(side, in), out);
}

HandDeg HandFromTriggerGrip(Side side, float trigger, float squeeze) {
  (void)side;
  const double tr = Clamp01(trigger), sq = Clamp01(squeeze);
  HandDeg out;
  for (int f = kIndex; f <= kThumb; ++f) {
    const Finger g = LerpFinger(Of(kRest[f]), Of(kGrab[f]), sq);
    Put(out, f, LerpFinger(g, Of(kFist[f]), f == kIndex ? tr : sq * tr));
  }
  return out;
}

void HandQuatsFromTriggerGrip(Side side, float trigger, float squeeze, Quat out[kJointCount]) {
  JointQuats(side, HandFromTriggerGrip(side, trigger, squeeze), out);
}

HandDeg ControllerHold(Side side) { return FromTable(kHold[S(side)]); }
HandDeg Fist() { return FromTable(kFist); }
HandDeg Relaxed() { return FromTable(kRest); }
HandDeg Grab() { return FromTable(kGrab); }
HandDeg Chop() { return FromTable(kChop); }
HandDeg ChopMid() { return ChopFist(0.5f); }

HandDeg ChopFist(float t) {
  static const float(*const path[4])[3][2] = {kChop, kChopOpen, kChopCurl, kFist};
  const double u = Clamp01(t) * 3;
  const int leg = u >= 2 ? 2 : static_cast<int>(u);
  const float(*a)[3][2] = path[leg];
  const float(*b)[3][2] = path[leg + 1];
  const double v = u - leg;
  HandDeg out;
  for (int f = 0; f < 5; ++f)
    for (int k = 0; k < 3; ++k) {
      out.j[f * 3 + k].curl = static_cast<float>(a[f][k][0] + (b[f][k][0] - a[f][k][0]) * v);
      out.j[f * 3 + k].side = static_cast<float>(a[f][k][1] + (b[f][k][1] - a[f][k][1]) * v);
    }
  return out;
}

float SmoothLevel(float level, bool target, float dt, float seconds) {
  const float step = seconds > 0.f ? dt / seconds : 1.f;
  if (target) return level + step >= 1.f ? 1.f : level + step;
  return level - step <= 0.f ? 0.f : level - step;
}

void WristFromGrip(Side side, const float gripRot[3][3], const float gripPos[3], float wristRot[3][3],
                   float wristPos[3]) {
  const int s = S(side);
  const double x = kGripWristQ[s][0], y = kGripWristQ[s][1], z = kGripWristQ[s][2], w = kGripWristQ[s][3];
  const double R[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)},
                          {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)},
                          {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)}};
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 3; ++c) {
      double acc = 0;
      for (int k = 0; k < 3; ++k) acc += double(gripRot[r][k]) * R[k][c];
      wristRot[r][c] = static_cast<float>(acc);
    }
    double p = gripPos[r];
    for (int k = 0; k < 3; ++k) p += double(gripRot[r][k]) * kGripWristPos[s][k];
    wristPos[r] = static_cast<float>(p);
  }
}

}
