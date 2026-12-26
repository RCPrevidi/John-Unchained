#pragma once

namespace rdrvr::satchel {

inline bool zone_reached(float d, float r, bool was, float other, float keep, float stick) {
    if (!(d >= 0.0f) || !(r > 0.0f)) return false;
    return d < r + (was ? keep : 0.0f) && d - (was ? stick : 0.0f) < other;
}

}
