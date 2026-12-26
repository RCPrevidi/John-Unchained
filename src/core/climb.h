#pragma once

#include <string>
#include <vector>

namespace rdrvr::climb {

void init();
void frame(double now);
bool grip_wanted(int c);
bool trigger_wanted(int c);
bool grip_taken(int c);
bool holding();
struct HoldSurface {
    bool on = false;
    double since = 0.0;
    float point[3] = {};
    bool from_ok = false;
    float from[3] = {};
    bool rung = false;
    float axis[3] = {}, n[3] = {};
    bool n_ok = false;
    double n_ms = 0.0;
};
bool hold_surface(int c, HoldSurface* out);
bool jump_pressed(double now);
std::string status();
std::string command(const std::vector<std::string>& t);
bool mantle_state(int* phase, float* progress);

}
