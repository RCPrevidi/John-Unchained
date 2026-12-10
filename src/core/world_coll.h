#pragma once

#include <string>

namespace rdrvr::world_coll {

void init();
void clamp_hand(int hand, int ctrl, float target[3], const float rot[9], const float* cam);
std::string status();

}
