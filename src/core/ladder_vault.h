#pragma once

namespace rdrvr::ladder {

struct Vault {
    static constexpr float kWaist = 1.0f;
    static constexpr float kBelow = 0.10f;
    static constexpr float kTopUnder = 0.10f;
    static constexpr float kTopOver = 0.60f;
    bool from_below = false;

    void reset() { from_below = false; }
    bool held(float soles_y, float rung_y, bool last_rung) {
        const float waist = soles_y + kWaist;
        if (waist < rung_y - kBelow) from_below = true;
        return from_below && last_rung && waist >= rung_y;
    }
    static bool its_top(float ledge_y, float rung_y) { return ledge_y >= rung_y - kTopUnder && ledge_y <= rung_y + kTopOver; }
};

}
