#pragma once

#include <cstdint>
#include <string>

#include "core/xinput.h"

namespace rdrvr::reins {

void init();
void frame(double now);
bool grip_wanted(int c);
bool holding(int c);
bool any_held();
void apply(xinput::PadState& pad, int seat, double now);

using RopePointsFn = void (*)(uintptr_t, uint64_t, uintptr_t, uintptr_t, uintptr_t, uint32_t, uint32_t);
bool rope_points(RopePointsFn orig, uintptr_t lod, uint64_t cam, uintptr_t model, uintptr_t pts, uintptr_t ld, uint32_t p6, uint32_t p7,
                 bool in_lasso);

bool enabled();
void set_enabled(bool on, bool save);
float full_turn_m();
void set_full_turn_m(float m, bool save);
float brake_m();
void set_brake_m(float m, bool save);
float hard_m();
void set_hard_m(float m, bool save);
bool stick_add();
void set_stick_add(bool on, bool save);
bool reins_road();
void set_reins_road(bool on, bool save);
bool road_follow();
void set_road_follow(bool on, bool save);
bool wagon();
void set_wagon(bool on, bool save);

std::string status();

}
