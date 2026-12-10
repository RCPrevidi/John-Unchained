#pragma once

#include "john_hand.h"

namespace JohnContact {

typedef double (*SdfFn)(const double p[3], void* user);

enum JointState { kNone = 0, kContact = 1, kTarget = 2, kBlocked = 3 };

void CloseHand(JohnHand::Side side, const double wrist[4][4], SdfFn sdf, void* user, const JohnHand::HandDeg& target,
               JohnHand::HandDeg& out, int* state = nullptr);

void CloseHandSoft(JohnHand::Side side, const double wrist[4][4], SdfFn sdf, void* user, const JohnHand::HandDeg& target,
                   JohnHand::HandDeg& out, int* state = nullptr);
bool FingerClear(JohnHand::Side side, const double wrist[4][4], int finger, double t, double sideDeg, SdfFn sdf, void* user);
double ClosedDeg(JohnHand::Side side, int joint);
void HandCapsules(JohnHand::Side side, const double wrist[4][4], const JohnHand::Quat q[JohnHand::kJointCount],
                  double a[JohnHand::kJointCount][3], double b[JohnHand::kJointCount][3], double r[JohnHand::kJointCount]);

struct Prism {
  float z0, z1;
  int n;
  const float* xy;
};
double PrismSdf(const Prism* prisms, int count, const double p[3]);

struct PrismSet {
  const Prism* prisms;
  int count;
};
double PrismSetSdf(const double p[3], void* user);

}
