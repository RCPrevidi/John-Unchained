#pragma once

#include <cstdint>
#include <string>

namespace rdrvr::ladder {

void install();
void tick(uintptr_t mover, double now);

struct Rung {
    float point[3] = {};
    float n[3] = {};
    float axis[3] = {};
    int index = 0, count = 0;
};
bool at(const float palm[3], const float eye[3], Rung* out);
bool beside(const float palm[3]);
std::string status();

}
