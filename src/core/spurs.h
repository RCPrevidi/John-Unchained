#pragma once

#include <string>

namespace rdrvr::spurs {

void init();

void kick(bool stomp);
void spur_tap();
void reins_snap(int hand);

std::string command(const std::string& line);

}
