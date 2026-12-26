#pragma once

#include <cstdint>
#include <string>

#include "common/rdrvr_api.h"

namespace rdrvr::body {
struct BodyPoints;
}

namespace rdrvr::satchel {

void init();
bool enabled();
void set_enabled(bool on, bool save = true);
bool belt_zone_on();

void at_holster(int h, bool ok);
bool holding(int h);
bool trigger_mine(int h);
bool busy(int h);
bool out();
bool take(int h, int jh, int* weapon);
void frame(const body::BodyPoints* bp, const RdrvrActorState* st, const float (*grab)[3], bool armed);

std::string command(const std::string& line);

}
