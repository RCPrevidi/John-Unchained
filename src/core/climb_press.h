#pragma once

namespace rdrvr::climb {

struct Press {
    static constexpr float kOn = 0.6f, kOff = 0.35f, kGone = 0.15f;
    static constexpr double kTriggerMs = 200.0;
    static constexpr double kTouchMs = 300.0;
    struct In {
        double now = 0.0;
        float grip = 0.0f, trigger = 0.0f;
        bool need_trigger = true;
        bool empty = false;
        bool would = false;
        bool touch = false;
        bool ladder = false;
        bool holding = false;
        bool climbing = false;
        double touch_ms = kTouchMs;
    };
    enum Event { kNone, kGrab, kLetGo, kPassed, kMissed };

    bool grip = false, trig = false, both = false;
    bool claimed = false, used = false, used_trig = false;
    double claim_ms = 0.0;

    Event step(const In& in) {
        const bool g0 = grip, b0 = both;
        grip = in.grip > (grip ? kOff : kOn);
        trig = in.trigger > (trig ? kOff : kOn);
        both = grip && (trig || !in.need_trigger);
        if (!grip) used = false;
        if (!(in.trigger > kGone)) used_trig = false;
        const bool ready = in.ladder ? grip : both;
        if (in.holding) return ready ? kNone : kLetGo;
        if ((grip && !g0) || (both && !b0)) claimed = in.would, claim_ms = in.now;
        if (!claimed) return kNone;
        if (!grip) {
            claimed = false;
            return kMissed;
        }
        if (ready && in.touch) return kGrab;
        if (in.now - claim_ms > (in.touch ? kTriggerMs : in.touch_ms)) {
            claimed = false;
            return kPassed;
        }
        return kNone;
    }
    void took() { claimed = false, used = used_trig = true; }
    bool wants_grip(const In& in) const { return in.holding || claimed || used || (in.empty && ((!grip && in.would) || in.climbing)); }
    bool wants_trigger(const In& in) const { return in.need_trigger && (in.holding || claimed || used_trig || (in.empty && in.climbing)); }
};

}
