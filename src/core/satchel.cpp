#include "core/satchel.h"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "core/api.h"
#include "core/audio.h"
#include "core/body.h"
#include "core/config.h"
#include "core/controllers.h"
#include "core/hands.h"
#include "core/held_prop.h"
#include "core/log.h"
#include "core/map_board.h"
#include "core/offhand.h"
#include "core/props.h"
#include "core/satchel_hang.h"

namespace rdrvr::satchel {
namespace {

using namespace satchel_hang;

constexpr uint32_t kItemCount = 0xD91ED898u;
constexpr uint32_t kUseItem = 0xFD46B231u;

constexpr float kReach = 0.10f;
constexpr float kLidTurn = 1.92f;
constexpr double kCountMs = 400.0;

struct Remedy {
    const char* item;
    const char* label;
    const char* body;
    const char* lid;
    const char* mouth;
    bool tin;
    int o_body = -1, o_lid = -1;
    float at[3] = {};
    int count = -1;
    uint64_t req = 0;
    double req_ms = -1e12;
};
Remedy g_rem[] = {
    {"MEDS_LVL1", "medicine", "flask", "flask_cap", "flask_mouth", false},
    {"CHEWING_TOBACCO", "chewing tobacco", "tin", "tin_lid", "tin_hinge", true},
    {"SNAKE_OIL", "snake oil", "bottle_1", "cork_1", "bottle_1_mouth", false},
    {"MOONSHINE", "moonshine", "bottle_2", "cork_2", "bottle_2_mouth", false},
    {"TONIC", "tonic", "bottle_3", "cork_3", "bottle_3_mouth", false},
    {"BAIT", "bait", "bottle_4", "cork_4", "bottle_4_mouth", false},
};
constexpr int kBait = 5;
constexpr int kRem = static_cast<int>(sizeof(g_rem) / sizeof(g_rem[0]));
static_assert(kRem == kUsePlaces && kThrownPlaces == held_prop::kSatchelSlots);
constexpr int kThrown[] = {23, 24, 25, 29, 35, 36, 37};

std::atomic<bool> g_on{true}, g_models{false}, g_belt{false};
std::atomic<float> g_turn{0.0f};
std::atomic<int> g_hold{-1}, g_item_hand{-1};
std::atomic<bool> g_ready[2] = {false, false}, g_near[2] = {false, false};
int g_bag = -1;
Face g_face;

Hang g_hang;
Use g_use;
int g_item = -1;
bool g_trig[2] = {false, false};
double g_last_ms = 0.0;
int g_thrown_at[kThrownPlaces] = {-1, -1, -1, -1};
float g_at[kThrownPlaces + kRem][3] = {};
bool g_shown[kThrownPlaces + kRem] = {};
float g_grab[2][3] = {};
int g_used = -1, g_used_from = 0;
double g_used_ms = 0.0;

const char* side(int h) { return h ? "right" : "left"; }

void ask_counts(uint32_t actor, double now) {
    for (Remedy& r : g_rem) {
        RdrvrNativeResult a{};
        if (r.req) {
            if (api::wait_native(r.req, &a, 0)) {
                r.req = 0;
                const int32_t n = static_cast<int32_t>(static_cast<uint32_t>(a.value));
                r.count = n >= 0 && n < 1000 ? n : 0;
            } else if (now - r.req_ms > 2000.0) {
                api::cancel_op(r.req);
                r.req = 0;
            }
        } else if (now - r.req_ms > kCountMs) {
            const uint64_t args[2] = {reinterpret_cast<uint64_t>(r.item), actor};
            r.req = api::queue_native(kItemCount, args, 2);
            r.req_ms = now;
        }
    }
}
void forget_counts() {
    for (Remedy& r : g_rem) {
        if (r.req) api::cancel_op(r.req);
        r.req = 0, r.count = -1, r.req_ms = -1e12;
    }
}
void no_thrown() {
    for (int p = 0; p < kThrownPlaces; ++p) held_prop::want(held_prop::kSatchelSlot + p, nullptr, nullptr);
}
void drop_item(const char* why) {
    const int h = g_item_hand.exchange(-1);
    if (h < 0) return;
    log::info("[satchel] %s hand let go of the %s (%s)%s", side(h), g_rem[g_item].label, why, g_use.used ? ": it was used" : ": back in the satchel");
    if (!g_use.used) audio::fx(audio::Fx::SatchelTake, 0.4f, h ? 0.5f : -0.5f);
    g_item = -1;
}
void put_away(const char* why) {
    const int h = g_hold.exchange(-1);
    if (h >= 0) {
        log::info("[satchel] put away (%s)", why);
        audio::fx(audio::Fx::SatchelAway, 0.6f, h ? 0.5f : -0.5f);
    }
    g_hang.reset();
    g_near[0] = g_near[1] = false;
    for (bool& s : g_shown) s = false;
    no_thrown();
}

void lay_thrown(const RdrvrActorState& st) {
    bool have[kThrownPlaces] = {};
    int next[kThrownPlaces] = {-1, -1, -1, -1};
    for (size_t k = 0; k < sizeof(kThrown) / sizeof(kThrown[0]); ++k) {
        const int w = kThrown[k];
        const bool owned = !st.owned_tick || (st.owned >> w & 1);
        if (!owned || !offhand::item_fragment(w) || offhand::thrown_left(w, static_cast<uint32_t>(st.actor)) != 1) continue;
        int p = static_cast<int>(k) < kThrownPlaces ? static_cast<int>(k) : -1;
        for (int q = 0; p < 0 && q < kThrownPlaces; ++q)
            if (g_thrown_at[q] == w && !have[q]) p = q;
        for (int q = kThrownPlaces - 1; p < 0 && q >= 0; --q)
            if (!have[q]) p = q;
        if (p < 0 || have[p]) continue;
        have[p] = true, next[p] = w;
    }
    std::memcpy(g_thrown_at, next, sizeof(next));
}

void turn_x(const float in[12], float a, float out[12]) {
    const float c = std::cos(a), s = std::sin(a);
    for (int k = 0; k < 3; ++k) {
        out[k] = in[k];
        out[3 + k] = in[3 + k] * c + in[6 + k] * s;
        out[6 + k] = in[6 + k] * c - in[3 + k] * s;
        out[9 + k] = in[9 + k];
    }
}
void add_remedy(props::Draw* d, const Remedy& r, const float pose[12], float open) {
    d->add(r.o_body, pose);
    if (r.o_lid < 0) return;
    float seat[12], lid[12];
    std::memcpy(seat, pose, sizeof(seat));
    to_world(pose + 9, pose, pose + 3, pose + 6, r.at, seat + 9);
    if (r.tin) {
        turn_x(seat, -kLidTurn * open, lid);
        d->add(r.o_lid, lid);
    } else if (open < 1.0f) {
        turn_x(seat, 2.0f * open, lid);
        for (int k = 0; k < 3; ++k) lid[9 + k] += pose[3 + k] * 0.07f * open + pose[k] * 0.04f * open * open;
        d->add(r.o_lid, lid);
    }
}

}

void init() {
    g_on = config::get_bool("Holsters", "SatchelInHand", true);
    g_belt = config::get_bool("Holsters", "ThrowablesHolster", false);
    g_turn = config::get_float("Holsters", "SatchelTurn", 0.0f);
    if (props::loaded()) {
        g_bag = props::object("satchel");
        bool ok = g_bag >= 0;
        for (Remedy& r : g_rem) {
            r.o_body = props::object(r.body);
            r.o_lid = props::object(r.lid);
            const props::Frame* m = props::frame(r.mouth);
            if (m) std::memcpy(r.at, m->c, sizeof(r.at));
            ok = ok && r.o_body >= 0 && m;
        }
        const props::Frame* f = props::frame("satchel_front");
        ok = ok && f && f->w > 0.05f && f->h > 0.05f;
        if (ok) {
            std::memcpy(g_face.c, f->c, 12), std::memcpy(g_face.right, f->right, 12), std::memcpy(g_face.up, f->up, 12), std::memcpy(g_face.out, f->out, 12);
            g_face.w = f->w, g_face.h = f->h;
        } else {
            log::warn("[satchel] RDRVR_props.bin lacks some of the satchel's things: the satchel stays off");
        }
        g_models = ok;
    }
    audio::set_satchel_fx_enabled(enabled());
    log::info("[satchel] SatchelInHand %s; the throwables' own holster %s", enabled() ? "on" : g_on ? "on, without its models: off" : "off",
              belt_zone_on() ? "on" : "off");
}
bool enabled() { return g_on.load(std::memory_order_relaxed) && g_models.load(std::memory_order_relaxed); }
void set_enabled(bool on, bool save) {
    if (g_on.exchange(on) != on) log::info("[satchel] SatchelInHand %s", on ? "on" : "off");
    audio::set_satchel_fx_enabled(enabled() || map_board::enabled());
    if (save) config::set("Holsters", "SatchelInHand", on ? "1" : "0");
}
bool belt_zone_on() { return !enabled() || g_belt.load(std::memory_order_relaxed); }

void at_holster(int h, bool ok) {
    if (h < 0 || h > 1) return;
    ok = ok && enabled() && g_hold.load(std::memory_order_relaxed) < 0;
    g_ready[h] = ok;
}
bool holding(int h) { return h >= 0 && h < 2 && (g_hold.load() == h || g_item_hand.load() == h); }
bool trigger_mine(int h) { return holding(h) || (h >= 0 && h < 2 && g_ready[h].load()); }
bool busy(int h) { return holding(h) || (h >= 0 && h < 2 && g_near[h].load()); }
bool out() { return g_hold.load(std::memory_order_relaxed) >= 0; }

bool take(int h, int jh, int* weapon) {
    *weapon = -1;
    const int bag = g_hold.load();
    if (bag < 0 || h == bag || h < 0 || h > 1 || jh < 0 || jh > 1 || g_item_hand.load() >= 0) return false;
    const int i = nearest(g_at, g_shown, kThrownPlaces + kRem, g_grab[jh], kReach);
    if (i < 0) return false;
    controllers::pulse(h, 0.35f, 20);
    audio::fx(audio::Fx::SatchelTake, 0.6f, h ? 0.5f : -0.5f);
    g_near[h] = false;
    if (i < kThrownPlaces) {
        *weapon = g_thrown_at[i];
        log::info("[satchel] %s hand took throwable %d off the satchel", side(h), *weapon);
        return true;
    }
    g_item = i - kThrownPlaces;
    g_use.reset(hands::get(h).trigger > 0.3f);
    g_item_hand = h;
    log::info("[satchel] %s hand took the %s off the satchel (%d owned)", side(h), g_rem[g_item].label, g_rem[g_item].count);
    return true;
}

void frame(const body::BodyPoints* bp, const RdrvrActorState* st, const float (*grab)[3], bool armed) {
    const double now = log::now_ms();
    const float dt = static_cast<float>(now - g_last_ms) * 0.001f;
    g_last_ms = now;
    if (!bp || !st || !grab || !enabled() || !bp->cam_ok) {
        if (out() || g_item_hand.load() >= 0) {
            drop_item("out of first person");
            put_away("out of first person");
        }
        g_ready[0] = g_ready[1] = false;
        props::submit(props::kSatchel, nullptr);
        return;
    }
    const uint32_t actor = static_cast<uint32_t>(st->actor);
    std::memcpy(g_grab, grab, sizeof(g_grab));
    if (out() || g_item_hand.load() >= 0 || g_ready[0].load() || g_ready[1].load() || g_used >= 0) ask_counts(actor, now);
    if (g_used >= 0) {
        Remedy& r = g_rem[g_used];
        if (r.count >= 0 && r.count < g_used_from) {
            log::info("[satchel] the %s: %d left of %d", r.label, r.count, g_used_from);
            g_used = -1;
        } else if (now - g_used_ms > 5000.0) {
            log::warn("[satchel] the %s was used but the game's count stayed at %d", r.label, r.count);
            g_used = -1;
        }
    }
    for (int h = 0; h < 2; ++h) {
        const float t = hands::get(h).trigger;
        const bool was = g_trig[h];
        g_trig[h] = t > (was ? 0.3f : 0.6f);
        if (g_trig[h] && !was && g_ready[h].load() && !out()) {
            g_hold = h;
            g_ready[0] = g_ready[1] = false;
            forget_counts();
            controllers::pulse(h, 0.5f, 30);
            audio::fx(audio::Fx::SatchelOut, 0.8f, h ? 0.5f : -0.5f);
            log::info("[satchel] in the %s hand", side(h));
        }
    }
    auto john = [&](int h) { return bp->ctrl[0] == h ? 0 : 1; };
    int h = g_hold.load();
    if (h >= 0) {
        const hands::Hand c = hands::get(h);
        if (c.trigger < 0.3f && c.grip < 0.3f) put_away("let go");
    }
    if (const int ih = g_item_hand.load(); ih >= 0 && hands::get(ih).grip < 0.3f) drop_item("the grip");

    props::Draw d;
    d.frame = bp->frame;
    const float* cam = bp->cam;
    h = g_hold.load();
    if (h >= 0 && bp->hand_ok[john(h)]) {
        float pose[12];
        std::memcpy(pose + 9, grab[john(h)], 12);
        const float out = std::atan2(-g_face.out[0], -g_face.out[2]);
        g_hang.step(bp->target_rot[john(h)], h == 1, g_turn.load(std::memory_order_relaxed) * kPi / 180.0f - out, dt, pose, pose + 3, pose + 6);
        d.add(g_bag, pose);
        const float mid[3] = {0.0f, g_face.c[1], 0.0f};
        to_world(pose + 9, pose, pose + 3, pose + 6, mid, d.c);
        d.r = 0.2f;
        lay_thrown(*st);
        for (int i = 0; i < kThrownPlaces + kRem; ++i) {
            const bool thrown = i < kThrownPlaces;
            const int k = thrown ? i : i - kThrownPlaces;
            static constexpr float kNone[3] = {};
            float l[12], p[12];
            place(props::satchel_shape(), thrown, k, l);
            to_world(pose + 9, pose, pose + 3, pose + 6, l + 9, p + 9);
            for (int a = 0; a < 3; ++a) to_world(kNone, pose, pose + 3, pose + 6, l + a * 3, p + a * 3);
            for (int q = 0; q < 3; ++q) g_at[i][q] = p[9 + q] + (thrown ? 0.0f : p[3 + q] * 0.05f);
            if (thrown) {
                const int w = g_thrown_at[k];
                g_shown[i] = w >= 0 && !(armed && st->weapon == w);
                held_prop::want(held_prop::kSatchelSlot + k, g_shown[i] ? offhand::item_fragment(w) : nullptr, g_shown[i] ? p : nullptr);
            } else {
                const bool in_hand = g_item_hand.load() >= 0 && g_item == k && !g_use.used;
                g_shown[i] = g_rem[k].count > (in_hand ? 1 : 0);
                if (g_shown[i]) add_remedy(&d, g_rem[k], p, 0.0f);
            }
        }
        const int o = 1 - h;
        const bool n = !armed && g_item_hand.load() < 0 && bp->hand_ok[john(o)] && nearest(g_at, g_shown, kThrownPlaces + kRem, grab[john(o)], kReach) >= 0;
        if (g_near[o].exchange(n) != n && n) controllers::pulse(o, 0.12f, 10);
        g_near[h] = false;
    }
    if (const int ih = g_item_hand.load(); ih >= 0 && bp->hand_ok[john(ih)]) {
        const Remedy& r = g_rem[g_item];
        const float* R = bp->target_rot[john(ih)];
        const float* g = grab[john(ih)];
        float p[12], open_at[3];
        for (int q = 0; q < 3; ++q) p[q] = R[q * 3], p[3 + q] = R[q * 3 + 1], p[6 + q] = R[q * 3 + 2];
        for (int q = 0; q < 3; ++q) p[9 + q] = g[q] - p[3 + q] * 0.5f * r.at[1];
        to_world(p + 9, p, p + 3, p + 6, r.at, open_at);
        float mouth[3];
        for (int q = 0; q < 3; ++q) mouth[q] = cam[12 + q] - cam[4 + q] * 0.08f - cam[8 + q] * 0.04f;
        const bool was_open = g_use.opened;
        const float trigger = hands::get(ih).trigger;
        const bool bait = g_item == kBait;
        const bool used = bait ? g_use.pour(trigger, p[4], now) : g_use.step(trigger, dist(open_at, mouth), now);
        if (g_use.opened && !was_open) {
            controllers::pulse(ih, 0.5f, 20);
            audio::fx(r.tin ? audio::Fx::TinOpen : audio::Fx::CorkPop, 0.8f, ih ? 0.4f : -0.4f);
        }
        if (used) {
            const uint64_t args[2] = {actor, reinterpret_cast<uint64_t>(r.item)};
            api::queue_native(kUseItem, args, 2);
            controllers::pulse(ih, 0.6f, 60);
            if (!bait) audio::fx(r.tin ? audio::Fx::Chew : audio::Fx::Drink, 0.9f, 0.0f);
            g_used = g_item, g_used_from = r.count, g_used_ms = now;
            log::info("[satchel] the %s %s (%d owned)", r.label, bait ? "poured out" : "used at the mouth", r.count);
        }
        add_remedy(&d, r, p, g_use.lid(now));
        if (h < 0) {
            std::memcpy(d.c, g, 12);
            d.r = 0.08f;
        }
    }
    props::submit(props::kSatchel, d.n ? &d : nullptr);
}

std::string command(const std::string& line) {
    if (float deg = 0.0f; std::sscanf(line.c_str(), "satchel turn %f", &deg) == 1 && std::isfinite(deg)) {
        g_turn = deg;
        return "satchel turn " + std::to_string(deg);
    }
    if (line.find(" on") != std::string::npos) set_enabled(true, false);
    if (line.find(" off") != std::string::npos) set_enabled(false, false);
    unsigned who = 0;
    int item = 0;
    if (std::sscanf(line.c_str(), "satchel thrown %u", &who) == 1) {
        std::string s;
        for (int i = 0; i < 25; ++i, Sleep(50))
            for (const int w : kThrown) offhand::thrown_left(w, who);
        for (const int w : kThrown) {
            const char* f = offhand::item_fragment(w);
            s += std::to_string(w) + ": " + std::to_string(offhand::thrown_left(w, who)) + " " + (f ? f : "no model") + ", ";
        }
        return s;
    }
    const bool use = std::sscanf(line.c_str(), "satchel use %d %u", &item, &who) == 2 && item >= 0 && item < kRem;
    if (use || std::sscanf(line.c_str(), "satchel count %u", &who) == 1) {
        RdrvrNativeResult a{};
        std::string s;
        if (use) {
            const uint64_t args[2] = {who, reinterpret_cast<uint64_t>(g_rem[item].item)};
            s = api::wait_native(api::queue_native(kUseItem, args, 2), &a, 1000) ? "used; " : "ERROR no answer; ";
        }
        for (const Remedy& r : g_rem) {
            const uint64_t args[2] = {reinterpret_cast<uint64_t>(r.item), who};
            const bool ok = api::wait_native(api::queue_native(kItemCount, args, 2), &a, 1000);
            s += std::string(r.label) + " " + (ok ? std::to_string(static_cast<int32_t>(static_cast<uint32_t>(a.value))) : "no answer") + ", ";
        }
        return s;
    }
    char b[400];
    int n = std::snprintf(b, sizeof(b), "satchel %s (models %s), hand %d, remedy hand %d, thrown %d %d %d %d, counts", enabled() ? "on" : "off",
                          g_models.load() ? "there" : "missing", g_hold.load(), g_item_hand.load(), g_thrown_at[0], g_thrown_at[1], g_thrown_at[2], g_thrown_at[3]);
    for (const Remedy& r : g_rem) n += std::snprintf(b + n, sizeof(b) - n, " %d", r.count);
    return b;
}

}
