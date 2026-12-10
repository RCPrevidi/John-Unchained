#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace rdrvr::npc_grab {

void init();
void frame(double now);
bool grip_wanted(int c);
bool holding(int c);
void pierce(uint32_t victim, uint32_t attacker, const float at[3], int ctrl, bool bay, double now);
void pierce_blade(const float hilt[3], const float tip[3], float across, float along, int ctrl, double now);
std::string status();
std::string command(const std::vector<std::string>& t);

}
