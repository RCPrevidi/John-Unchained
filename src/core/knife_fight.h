#pragma once
#include <string>

#include "common/rdrvr_api.h"
#include "core/knife_motion.h"

namespace rdrvr::knife_fight {

void init();
bool enabled();
void taken(int ctrl);
void turn(float* x, float* y);
bool owns_trigger();

struct Frame {
    int ctrl;
    float tip[3], hilt[3];
    bool measured;
    float hand_v[3], tip_v[3];
    float head[3];
    bool blocked;
};
void frame(const Frame* f, const RdrvrActorState* st, double now);
knife_motion::Move meant(double now, float vel[3], unsigned* serial);
bool in_hand();
bool turning(double now);
void hit(bool thrust, double now);
std::string status();

}
