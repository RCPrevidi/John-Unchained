#pragma once

#include "john_contact.h"
#include "john_hand.h"

namespace JohnGrab {

bool GunPrisms(const char* weapon_token, JohnContact::PrismSet* out);

bool WrapGun(JohnHand::Side side, const double wrist_in_gun[4][4], const char* weapon_token,
             JohnHand::Quat out[JohnHand::kJointCount], double seated[4][4] = nullptr);

#define JOHN_GRAB_HAS_HAND_SURFACE 1
#define JOHN_GRAB_HAS_FLYWHEEL 1
bool WrapGunAndHand(JohnHand::Side side, const double wrist_in_gun[4][4], const char* weapon_token, JohnHand::Side other,
                    const double other_wrist_in_gun[4][4], const JohnHand::Quat other_q[JohnHand::kJointCount],
                    JohnHand::Quat out[JohnHand::kJointCount], double seated[4][4] = nullptr);

bool WrapCapsule(JohnHand::Side side, const double wrist[4][4], const double a[3], const double b[3], double r,
                 JohnHand::Quat out[JohnHand::kJointCount], double seated[4][4] = nullptr);

bool WrapBox(JohnHand::Side side, const double wrist[4][4], const double box[4][4], const double half[3],
             JohnHand::Quat out[JohnHand::kJointCount], double seated[4][4] = nullptr);

bool WrapSdf(JohnHand::Side side, const double wrist[4][4], JohnContact::SdfFn sdf, void* user,
             JohnHand::Quat out[JohnHand::kJointCount], double seated[4][4] = nullptr);

int AmmoHold(JohnHand::Side side, const char* weapon_token, int rounds_left, float phase,
             JohnHand::Quat out[JohnHand::kJointCount], float round_xf[8][12]);

void WatchHold(JohnHand::Side side, JohnHand::Quat out[JohnHand::kJointCount], float watch_xf[12]);

void FlywheelHold(JohnHand::Side side, JohnHand::Quat out[JohnHand::kJointCount], float axle_xf[12]);

bool FlywheelPivot(const char* weapon_token, float pivot[3], float com[3]);

}
