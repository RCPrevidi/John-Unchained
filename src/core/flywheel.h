#pragma once

#include <cstdint>
#include <string>

#include "core/kit/john_hand.h"

namespace rdrvr::flywheel {

void init();
bool enabled();
void set_enabled(bool on, bool save = true);
float max_turns();
void set_max_turns(float v, bool save = true);
float spin_time();
void set_spin_time(float v, bool save = true);
float flick_speed();
void set_flick_speed(float v, bool save = true);
bool ring_reload();
void set_ring_reload(bool on, bool save = true);
void ring_reloaded(int h, int rounds);
bool hit_boost();
void set_hit_boost(bool on, bool save = true);
float hit_radius();
bool hit(int h, const float r[3], const float v[3], float speed, int rounds_held, double now_ms);
void hit_loaded(int rounds);
float gravity();
void set_gravity(float v, bool save = true);

enum class Hold { None = 0, Spinning = 1, TriggerCaught = 2, Holster = 3 };

Hold hand_frame(int h, int kind, int weapon, int john, bool grip_down, double up_since, bool gun_ok, bool in_zone, double now_ms);
void frame(double now_ms);

int john_of(int kind);
bool place(int kind, const float D[16], float m[16]);

bool hand_pose(int j, JohnHand::Quat out[JohnHand::kJointCount], uint32_t* skip_kit);

std::string status();

}
