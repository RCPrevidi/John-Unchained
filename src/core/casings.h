#pragma once

#include <string>

namespace rdrvr::casings {

void init();

std::string command(const std::string& line);

struct Eject {
    int weapon;
    int count;
    bool opened;
    double ms;
};
int take_ejects(Eject* out, int max);
void set_drawn(bool on);
bool drawn();
void landed(float pan, float scale = 1.0f);

}
