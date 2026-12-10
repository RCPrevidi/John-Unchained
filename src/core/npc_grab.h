#pragma once

#include <string>
#include <vector>

namespace rdrvr::npc_grab {

void init();
void frame(double now);
bool grip_wanted(int c);
bool holding(int c);
std::string status();
std::string command(const std::vector<std::string>& t);

}
