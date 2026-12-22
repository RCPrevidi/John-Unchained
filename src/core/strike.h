#pragma once

#include <cstdint>
#include <string>

#include "common/rdrvr_api.h"

namespace rdrvr::strike {

enum Kind : int { kNone = 0, kPunch = 1, kChop = 2, kKick = 3, kAirKick = 4, kStomp = 5, kAirStomp = 6, kKnife = 7, kGrab = 8, kClub = 9 };
constexpr int kKinds = 10;
constexpr int kCodeBase = -100;
constexpr int code_of(Kind k) { return kCodeBase - static_cast<int>(k); }
inline Kind kind_of_code(int w) { return w <= kCodeBase - 1 && w >= kCodeBase - (kKinds - 1) ? static_cast<Kind>(kCodeBase - w) : kNone; }
const char* name(Kind k);

void init();
bool enabled();
std::string status();

float multiplier(Kind k);
float damage(Kind k, float gun_melee_damage);
bool fists_by_mod();
bool fists_by_game();
bool kick_needs_grips();

bool kick_begin(Kind kind, double now);
bool kick_aim(const float fw[3], const float rt[3], float* yaw, float* pitch);
uint64_t kick_hit(Kind kind, const RdrvrActorState& st);
void kick_answer(Kind kind, bool landed, uint32_t victim);
void kick_tick(Kind kind, double t_ms);
void kick_end();

struct HandIn {
    bool ok = false;
    float wrist[3] = {};
    float wrist_rot[9] = {};
    bool tip_ok = false;
    float tip[3] = {};
    float grip = 0.0f;
};
void hand_frame(int h, int jh, const HandIn& in, double now);
bool hand_swing(int h, float speed, double now, bool fist_only = false);
float chop_level(int h, double now);

bool person_ahead(const float look[3], const float from[3], float range, float ahead_cos, float near_m, uint32_t* obj, float* dist, float way[3]);
bool person_distance(uint32_t obj, const float from[3], float* dist);

struct ClubIn {
    bool ok = false;
    float M[16] = {};
    double pose_ms = 0.0;
    int weapon = -1;
    int john = -1;
    float root[3] = {};
    float hand[3] = {};
    bool two = false;
};
void club_frame(const ClubIn& in, double now);
int club_mode();

void on_actor_hit(uintptr_t victim, uint8_t* info, bool after);
void set_current(Kind k);

bool grab_knock_down(uint32_t actor_h, uint32_t attacker, const float at[3]);

}
