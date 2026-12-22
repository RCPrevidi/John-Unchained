#pragma once
#include <cmath>

namespace rdrvr::knife_motion {

enum class Move { None, Swing, Thrust };

constexpr float kPoint = 0.35f;
constexpr float kSpanMs = 60.0f;
constexpr float kHand = 1.0f;

struct In {
    float hand[3], point[3];
    float blade[3];
    float look[3];
    float from_head[3];
    bool right;
    float swing_at, thrust_at;
};
struct Out {
    Move kind = Move::None;
    float hand = 0.0f, point = 0.0f, along = 0.0f;
    bool wind_up = false;
};
inline float dot(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

inline Out classify(const In& in) {
    Out o;
    o.hand = std::sqrt(dot(in.hand, in.hand));
    o.point = std::sqrt(dot(in.point, in.point));
    if (!std::isfinite(o.hand) || !std::isfinite(o.point) || o.hand < 1e-3f) return o;
    const float way[3] = {in.hand[0] / o.hand, in.hand[1] / o.hand, in.hand[2] / o.hand};
    o.along = dot(way, in.blade);
    const float s = in.right ? 1.0f : -1.0f;
    const float out[3] = {-in.look[2] * s, 0.0f, in.look[0] * s};
    o.wind_up = dot(way, in.look) < -0.45f || way[1] > 0.75f || (dot(way, out) > 0.55f && dot(in.from_head, out) > 0.08f);
    if (o.wind_up || o.point > 25.0f) return o;
    if (o.hand >= in.thrust_at && o.along > 0.75f && dot(way, in.look) > 0.35f && o.point < o.hand * 1.6f) o.kind = Move::Thrust;
    else if (o.point >= in.swing_at && o.hand >= kHand) o.kind = Move::Swing;
    return o;
}

inline bool comes_point_down(float grip_up, float face_up) { return std::fabs(grip_up) > 0.3f ? grip_up > 0.0f : face_up >= 0.0f; }

struct Trigger {
    bool down = true, counts = false;
    double since = 0.0;
    void taken() { down = true, counts = false; }
    void used() { counts = false; }
    bool step(float v, double now, double tap_ms) {
        const bool t = down ? v > 0.35f : v > 0.6f;
        const bool flip = !t && down && counts && now - since < tap_ms;
        if (t && !down) since = now, counts = true;
        if (!t) counts = false;
        down = t;
        return flip;
    }
};

}
