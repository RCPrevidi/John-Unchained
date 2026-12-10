#pragma once

#include <cstdint>
#include <string>

namespace rdrvr::body {
struct BodyPoints;
}

namespace rdrvr::watch {

constexpr int kSlot = 31;
constexpr int kMaxLinks = 420;

void init();
bool enabled();
void set_enabled(bool on, bool save = true);

void frame(const body::BodyPoints* bp, const float right[3], const float fwd[3], const float gb[2][3]);

bool in_reach(int h);
bool take(int h, int jh, bool hand_free, float zone_d);
bool summon_enabled();
bool summon(int h, int jh);
bool buttons_enabled();
bool held(int h);
int holder();
int holder_joint();
void release(int h);
void set_drawn_pose(int joint, const float pose[12]);

bool place_press(int h, const float grab[3]);
bool placing(int h);
void place_move(int h, const float grab[3]);
void place_release(int h);

struct Draw {
    float pose[12];
    bool anchored;
    float anchor[3];
    float dial_c[3];
    float dial_n[3];
    float dial_up[3];
    float dial_r;
    float glass_h;
    float hour_turns;
    float min_turns;
    bool clock_ok;
    float money;
    float tbar[12];
    int links;
    float link[kMaxLinks][12];
    float link_pitch;
    double ms;
    uint64_t frame;
};
bool draw_data(Draw* out, uint64_t frame);
bool drawing();

std::string status();

}
