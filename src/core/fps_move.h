#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace rdrvr::fps_move {

void install();
bool hooked();
void set_frame(bool active, float fwd, float right, float heading_deg, double now);
std::string status();
void set_glue(bool active, float vx, float vz, double now);
bool jump_press(double now);
void set_climb(bool active, const float target[3], double now, const float* carry = nullptr, float vmax = 3.0f);
bool climbing(double now);
bool player_place(float out[3]);
void launch(float vx, float vy, float vz, float height = 0.0f);
void ledge_assist(double now, double apex_ms);
bool platform_carry(double* ax, double* az);
bool ledge_x(double now);
bool hop_busy();
void set_sprinting(bool on);
bool sprinting();
bool player_stamina(float* out);
bool move_velocity(float* vx, float* vz, double now);
bool player_in_air();
bool stick_moving(double now);
void set_npc_damage(float scale, bool save);
float npc_damage();
void damage_ticks(double now);
bool horse_set(int32_t mount, float min_speed, float jump_scale);
int horse_gait();
bool horse_grounded();
std::string horse_status();
std::string command(const std::vector<std::string>& t);

bool shove(uintptr_t actor, float vx, float vz, float vy, float ms);
bool shoving(uintptr_t actor);
void dash(float vx, float vz, float ms, double now);
void dash_end();
void shield(double until_ms);
void air_push(float vx, float vz, double now, float ms = 350.0f);
std::string shove_status();

}
