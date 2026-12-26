#pragma once

#include <string>

namespace rdrvr::body {
struct BodyPoints;
}

namespace rdrvr::map_board {

void init();
bool enabled();
void set_enabled(bool on, bool save = true);

bool button(int c, bool x, bool allowed, double now, bool* tap);
bool stick_mine(int c, float y);
bool trigger_mine(int c);
int hand_pose(int c);
bool grip_mine(int c);

void hand_free(int c, bool hold, bool point);
void frame(const body::BodyPoints* bp, const float (*grab)[3]);

std::string command(const std::string& line);

}
