#pragma once

#include <cstddef>

namespace JohnHand {

enum Side { kLeft = 0, kRight = 1 };

constexpr int kJointCount = 15;
const char* JointName(Side side, int joint);

struct Inputs {
  float squeeze = 0.f;
  float trigger = 0.f;
  float trigNear = 0.f;
  float trigTouch = 0.f;
  float thumbNear = 0.f;
  float thumbTouch = 0.f;
};

Inputs FromTriggerGrip(float trigger, float squeeze);

struct JointDeg {
  float curl = 0.f;
  float side = 0.f;
};
struct HandDeg {
  JointDeg j[kJointCount];
};
struct Quat {
  float x = 0.f, y = 0.f, z = 0.f, w = 1.f;
};

HandDeg HandFromInputs(Side side, const Inputs& in);
void JointQuats(Side side, const HandDeg& deg, Quat out[kJointCount]);
void HandQuatsFromInputs(Side side, const Inputs& in, Quat out[kJointCount]);

HandDeg HandFromTriggerGrip(Side side, float trigger, float squeeze);
void HandQuatsFromTriggerGrip(Side side, float trigger, float squeeze, Quat out[kJointCount]);

HandDeg ControllerHold(Side side);
HandDeg Fist();
HandDeg Relaxed();
HandDeg Grab();
HandDeg Chop();
HandDeg ChopMid();
HandDeg ChopFist(float t);

float SmoothLevel(float level, bool target, float dt, float seconds = 0.08f);

void WristFromGrip(Side side, const float gripRot[3][3], const float gripPos[3], float wristRot[3][3],
                   float wristPos[3]);

}
