#pragma once

#include <cstdint>
#include <string>

#include "common/rdrvr_api.h"

namespace rdrvr::road {

void init();
void frame(double now, const RdrvrActorState& st, bool want);
bool steer(const RdrvrActorState& st, double now, float* x, bool* on_road);
float speed();
void ask_freshness(double now, int32_t mount);
bool freshness(double now, float* f);
std::string status();

}
