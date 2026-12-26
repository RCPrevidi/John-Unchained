#pragma once

#include <cstdint>
#include <string>

#include "core/horse_hold.h"

namespace rdrvr::horses {

struct Horse {
    uint32_t id = 0;
    horse_hold::Frame frame;
    float speed = 0.0f;
    float vel[3] = {};
};

void frame(const float john[3], uint32_t john_object, double now);
void forget();
float nearest(const float palm[3], Horse* out, float point[3]);
bool get(uint32_t id, Horse* out);
void ask(uint32_t id);
int may_ride(const char** why);
std::string text(const float john[3]);

}
