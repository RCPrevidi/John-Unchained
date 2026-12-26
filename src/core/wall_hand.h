#pragma once
#include "core/kit/john_contact.h"

namespace rdrvr::wall_hand {

bool facing(const float p[3][3], const float out[3], float n[3]);

void palm_turn(bool right, const float n[3], const float R[9], float out[9], float tilt = 0.0f);

void claw(JohnHand::Side side, const double wrist[4][4], const double point[3], const double n[3], JohnHand::Quat out[JohnHand::kJointCount],
          double gap[4] = nullptr);

constexpr float kTilt = 0.20f;
constexpr float kPalmOff = 0.012f;

}
