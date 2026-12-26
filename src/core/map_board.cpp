#include "core/map_board.h"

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
#include "core/locate.h"
#include "core/log.h"
#include "core/map_math.h"
#include "core/props.h"
#include "core/satchel.h"

namespace rdrvr::map_board {
namespace {

using namespace map_math;
using locate::What;

constexpr uintptr_t kMapAt = 0xc550;
constexpr uintptr_t kScale = 0x9c, kOffX = 0xa8, kOffZ = 0xac, kWayI = 0x191c0, kWayPos = 0x191d0, kWaySet = 0x191f0;
constexpr int kIcons = 401;
constexpr uintptr_t kPrompts = 0xc280, kPromptN = 0xc2a8, kPromptInput = 0x98, kPromptOn = 0xe8;
struct Icon {
    uint8_t b[0x90];
    template <class T>
    T at(size_t o) const {
        T v;
        std::memcpy(&v, b + o, sizeof(T));
        return v;
    }
};
constexpr int kTypePlayer = 36, kTypeWaypoint = 87;

constexpr float kTilt = 0.40f;
constexpr float kReach = 0.12f;
constexpr float kTouch = 0.10f;
constexpr float kIconHalf = 0.0042f, kMarkHalf = 0.0065f;
constexpr float kSnap = 0.045f;
constexpr float kLensSnap = 0.22f;
constexpr float kLift = 0.006f;
constexpr int kMaxShown = 48, kMaxLens = 24;
constexpr float kCompassSize = 2.0f, kCompassAt[3] = {-0.070f, 0.185f, -0.014f};

std::atomic<bool> g_on{true}, g_models{false};
std::atomic<int> g_hand{-1}, g_want{-1};
std::atomic<bool> g_close{false}, g_hold_ok[2] = {false, false}, g_point_ok[2] = {false, false}, g_at_board[2] = {false, false}, g_points[2] = {false, false};
std::atomic<int> g_flicks{0};
int g_board = -1, g_body = -1, g_glass_model = -1;
struct Part {
    const char* name;
    int object = -1;
    const props::Keys* keys = nullptr;
} g_part[] = {{"compass_cover"}, {"compass_sight"}, {"compass_clip"}};
float g_fit[12] = {}, g_body_pose[12] = {};
Page g_page, g_face;
std::atomic<int> g_glass_hand{-1};
std::atomic<bool> g_glass_near[2] = {false, false};

Hold g_x;
Flick g_flick[2];

struct Live {
    bool ok = false, own = false;
    Calib cal{0.8f, 1558.0f, -3650.0f};
    bool way = false;
    float way_x = 0, way_y = 0;
    int n = 0;
    float at[kIcons][2] = {};
    int cell[kIcons] = {}, index[kIcons] = {};
} g_live;
int g_tick = 0;
double g_open_ms = 0, g_last_ms = 0;
float g_zoom = 0, g_lens = 0;
int g_zoom_to = 0, g_lens_to = 0, g_snapped = -1;
Glass g_glass;
bool g_trig = false;

struct Ask {
    std::atomic<int> state{0};
    float x = 0, y = 0;
    int icon = -1;
    bool clear = false;
    double ms = 0;
} g_ask;

bool mem(uintptr_t a, void* out, size_t n) {
    SIZE_T got = 0;
    return a > 0x10000 && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(a), out, n, &got) && got == n;
}
template <class T>
bool rd(uintptr_t a, T* out) {
    return mem(a, out, sizeof(T));
}
uintptr_t game_map() {
    uintptr_t m = 0;
    return locate::rva(What::MapMgr) && rd(locate::addr(What::MapMgr), &m) && m ? m + kMapAt : 0;
}
bool x_prompted() {
    struct {
        uintptr_t p[5];
        int32_t n;
    } s;
    static_assert(offsetof(decltype(s), n) == kPromptN - kPrompts);
    const uintptr_t m = game_map();
    if (!m || !mem(m - kMapAt + kPrompts, &s, sizeof(s))) return false;
    for (int i = 0; i < s.n && i < 5; ++i) {
        struct {
            char text[16];
            uint64_t n, room;
        } name;
        uint8_t on = 0;
        if (!rd(s.p[i] + kPromptOn, &on) || !(on & 1) || !rd(s.p[i] + kPromptInput, &name)) continue;
        if (name.room < 16 && name.n < 16 ? prompt_may_be_x(name.text, static_cast<size_t>(name.n)) : true) return true;
    }
    return false;
}
bool read_way(uintptr_t m, bool* on, float p[3]) {
    int32_t i = -1;
    uint8_t s = 0;
    if (!rd(m + kWayI, &i) || i < 0 || i > 1 || !rd(m + kWaySet + i, &s)) return false;
    *on = s != 0;
    return !s || mem(m + kWayPos + 16 * static_cast<uintptr_t>(i), p, 12);
}
bool icon_shown(const Icon& r) {
    return map_math::icon_shown(r.at<uint8_t>(8) != 0, r.at<int32_t>(0x70), r.at<int32_t>(0x6c), r.at<float>(0xc), r.at<uint16_t>(0x40));
}
int icon_type(const Icon& r) {
    const uintptr_t k = r.at<uintptr_t>(0x88);
    int32_t t = -1;
    return k && rd(k + 8, &t) ? t : -1;
}

void read_game() {
    Live& v = g_live;
    v.ok = false;
    const uintptr_t m = game_map();
    if (!m) return;
    Calib c;
    v.own = rd(m + kScale, &c.scale) && rd(m + kOffX, &c.ox) && rd(m + kOffZ, &c.oz) && c.sane();
    if (v.own) v.cal = c;
    float p[3] = {};
    v.way = false;
    if (read_way(m, &v.way, p) && v.way) v.cal.to_map(p[0], p[2], &v.way_x, &v.way_y);
    v.n = 0;
    static uintptr_t ptr[kIcons];
    if (locate::rva(What::MapIcons) && mem(locate::addr(What::MapIcons), ptr, sizeof(ptr)))
        for (int i = 1; i < kIcons; ++i) {
            Icon r;
            if (!ptr[i] || !mem(ptr[i], r.b, sizeof(r.b)) || !icon_shown(r)) continue;
            const int type = icon_type(r), cell = icon_cell(type);
            const float x = r.at<float>(0x50), z = r.at<float>(0x58);
            if (cell < 0 || type == kTypePlayer || type == kTypeWaypoint || !fin(x) || !fin(z)) continue;
            v.cal.to_map(x, z, &v.at[v.n][0], &v.at[v.n][1]);
            bool twice = false;
            for (int k = 0; k < v.n && !twice; ++k)
                twice = v.cell[k] == cell && std::fabs(v.at[k][0] - v.at[v.n][0]) < 3.0f && std::fabs(v.at[k][1] - v.at[v.n][1]) < 3.0f;
            if (twice) continue;
            v.cell[v.n] = cell, v.index[v.n] = i;
            ++v.n;
        }
    v.ok = true;
}

bool call_game(uintptr_t m, bool clear, float x, float y, int icon) {
    __try {
        reinterpret_cast<void (*)(uintptr_t, uint8_t)>(locate::addr(What::MapClear))(m, 0);
        if (clear) return true;
        auto* sel = reinterpret_cast<int32_t*>(locate::addr(What::MapSel));
        const int32_t was = *sel;
        *sel = icon;
        reinterpret_cast<void (*)(uintptr_t, float, float, uint8_t)>(locate::addr(What::MapSet))(m, x, y, 0);
        *sel = was;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void on_tick() {
    if (g_ask.state.load(std::memory_order_acquire) != 1) return;
    const uintptr_t m = game_map();
    Calib c;
    bool ok = m && locate::rva(What::MapSet) && locate::rva(What::MapClear) && locate::rva(What::MapSel) && rd(m + kScale, &c.scale) &&
              rd(m + kOffX, &c.ox) && rd(m + kOffZ, &c.oz) && c.sane();
    int icon = g_ask.icon;
    if (ok && icon >= 0) {
        uintptr_t p = 0;
        Icon r;
        if (!rd(locate::addr(What::MapIcons) + 8 * static_cast<uintptr_t>(icon), &p) || !p || !mem(p, r.b, sizeof(r.b)) || !icon_shown(r)) icon = -1;
    }
    ok = ok && call_game(m, g_ask.clear, g_ask.x, g_ask.y, icon);
    g_ask.state.store(ok ? 2 : 3, std::memory_order_release);
}
void ask(bool clear, float x, float y, int icon) {
    if (g_ask.state.load() == 1) return;
    g_ask.clear = clear, g_ask.x = x, g_ask.y = y, g_ask.icon = icon, g_ask.ms = log::now_ms();
    g_ask.state.store(1, std::memory_order_release);
    api::run_on_tick(on_tick);
}

void put_away(const char* why) {
    const int h = g_hand.exchange(-1);
    if (h >= 0) {
        log::info("[map] put away (%s)", why);
        audio::fx(audio::Fx::MapAway, 0.6f, h ? 0.5f : -0.5f);
    }
    for (int c = 0; c < 2; ++c) g_at_board[c] = g_points[c] = false;
    g_glass_near[0] = g_glass_near[1] = false;
    g_glass_hand = -1;
    g_glass.held = g_glass.down = false;
    g_flicks = 0;
    g_trig = false, g_snapped = -1;
    g_live.ok = false;
}

Page in_world(const Page& p, const float b[12]) {
    float in[12], out[12];
    std::memcpy(in, p.r, 12), std::memcpy(in + 3, p.u, 12), std::memcpy(in + 6, p.o, 12), std::memcpy(in + 9, p.c, 12);
    compose(b, in, out);
    Page w;
    std::memcpy(w.r, out, 12), std::memcpy(w.u, out + 3, 12), std::memcpy(w.o, out + 6, 12), std::memcpy(w.c, out + 9, 12);
    w.w = p.w, w.h = p.h;
    return w;
}
props::Decal on_page(const Page& p, props::Decal::Kind kind, float x, float y, float hw, float hh, float lift) {
    props::Decal d;
    d.kind = kind;
    for (int k = 0; k < 3; ++k) {
        d.pose[k] = p.r[k] * hw, d.pose[3 + k] = p.u[k] * hh, d.pose[6 + k] = p.o[k];
        d.pose[9 + k] = p.c[k] + p.r[k] * x * p.w * 0.5f + p.u[k] * y * p.h * 0.5f + p.o[k] * lift;
    }
    return d;
}
void add_icon(props::Draw* d, const Page& p, int cell, float x, float y, float half, float turn, float lift) {
    props::Decal i = on_page(p, props::Decal::kIcon, x, y, half, half, lift);
    i.win[0] = (static_cast<float>(cell % 16) + 0.5f) / 16.0f, i.win[1] = (static_cast<float>(cell / 16) + 0.5f) / 16.0f;
    i.win[2] = i.win[3] = 0.47f / 16.0f;
    i.turn = turn;
    d->add(i);
}
void set_window(props::Decal* d, float mx, float my, float hw, float hh) {
    to_picture(mx, my, &d->win[0], &d->win[1]);
    d->win[2] = hw / (2.0f * kMapHalf), d->win[3] = hh / (kMapTop - kMapBottom);
}
bool load_page(const char* name, Page* p) {
    const props::Frame* f = props::frame(name);
    if (!f || !(f->w > 0.005f) || !(f->h > 0.005f)) return false;
    std::memcpy(p->r, f->right, 12), std::memcpy(p->u, f->up, 12), std::memcpy(p->o, f->out, 12), std::memcpy(p->c, f->c, 12);
    p->w = f->w, p->h = f->h;
    return true;
}

}

void init() {
    g_on = config::get_bool("Holsters", "MapBoard", true);
    if (props::loaded() && props::map_picture()) {
        g_board = props::object("board");
        const bool ok = g_board >= 0 && load_page("page", &g_page);
        if (!ok) log::warn("[map] RDRVR_props.bin has no board or no page on it: no map board");
        g_page = turn_page(g_page);
        g_glass_model = props::object("glass");
        g_body = props::object("compass_body");
        const props::Keys* at = props::keys("compass_body");
        if (g_body < 0 || !at || !load_page("compass_face", &g_face)) {
            g_body = -1;
            if (ok) log::warn("[map] RDRVR_props.bin has no whole compass: the board goes without it");
        } else {
            float p[12];
            key_pose(at->k.data(), 1, 0.0f, p);
            compass_fit(p + 9, kCompassAt, kCompassSize, g_fit);
            compose(g_fit, p, g_body_pose);
            const float in[12] = {g_face.r[0], g_face.r[1], g_face.r[2], g_face.u[0], g_face.u[1], g_face.u[2], g_face.o[0], g_face.o[1], g_face.o[2], g_face.c[0], g_face.c[1], g_face.c[2]};
            compose(g_fit, in, p);
            std::memcpy(g_face.c, p + 9, 12);
            std::memcpy(g_face.r, g_page.r, 12), std::memcpy(g_face.u, g_page.u, 12), std::memcpy(g_face.o, g_page.o, 12);
            g_face.w *= kCompassSize, g_face.h *= kCompassSize;
            for (Part& p : g_part) p.object = props::object(p.name), p.keys = props::keys(p.name);
        }
        g_models = ok;
    }
    if (enabled()) audio::set_satchel_fx_enabled(true);
    log::info("[map] MapBoard %s", enabled() ? "on" : g_on ? "on, without its models or its map: off" : "off");
}
bool enabled() { return g_on.load(std::memory_order_relaxed) && g_models.load(std::memory_order_relaxed); }
void set_enabled(bool on, bool save) {
    if (g_on.exchange(on) != on) log::info("[map] MapBoard %s", on ? "on" : "off");
    audio::set_satchel_fx_enabled(enabled() || satchel::enabled());
    if (save) config::set("Holsters", "MapBoard", on ? "1" : "0");
}

bool button(int c, bool x, bool allowed, double now, bool* tap) {
    *tap = false;
    if (c < 0 || c > 1) return false;
    const bool ok = allowed && enabled() && (g_hand.load() == c || (g_hold_ok[c].load() && !(x && x_prompted())));
    switch (g_x.step(x, ok, now)) {
        case Hold::kOpen: g_close = false, g_want = c; break;
        case Hold::kClose: g_want = -1, g_close = true; break;
        case Hold::kTap: *tap = true; break;
        default: break;
    }
    return g_x.mine();
}
bool stick_mine(int c, float y) {
    if (c < 0 || c > 1) return false;
    const bool mine = g_at_board[c].load();
    const int s = g_flick[c].step(mine ? y : 0.0f);
    if (s) g_flicks += s;
    return mine;
}
bool trigger_mine(int c) { return c >= 0 && c < 2 && g_at_board[c].load(); }
bool grip_mine(int c) { return c >= 0 && c < 2 && (g_glass_near[c].load() || g_glass_hand.load() == c); }
int hand_pose(int c) { return c < 0 || c > 1 ? 0 : g_hand.load() == c || g_glass_hand.load() == c ? 1 : g_points[c].load() ? 2 : 0; }
void hand_free(int c, bool hold, bool point) {
    if (c < 0 || c > 1) return;
    g_hold_ok[c] = hold && enabled();
    g_point_ok[c] = point;
}

void frame(const body::BodyPoints* bp, const float (*grab)[3]) {
    const double now = log::now_ms();
    const float dt = clampf(static_cast<float>(now - g_last_ms) * 0.001f, 0.0f, 0.1f);
    g_last_ms = now;
    if (const int s = g_ask.state.load(std::memory_order_acquire); s > 1) {
        if (s == 2) log::info("[map] the waypoint %s at map %.0f %.0f%s", g_ask.clear ? "taken off" : "asked for", g_ask.x, g_ask.y, g_ask.icon >= 0 ? " (an icon)" : "");
        else log::warn("[map] the waypoint was not set: the game's map is not as expected");
        g_ask.state = 0;
    } else if (int one = 1; s == 1 && now - g_ask.ms > 2000.0 && g_ask.state.compare_exchange_strong(one, 0)) {
        log::warn("[map] the waypoint was not set: no script tick took it");
    }
    if (!bp || !grab || !bp->cam_ok || !enabled()) {
        g_want = -1;
        g_hold_ok[0] = g_hold_ok[1] = false;
        put_away("out of first person");
        props::submit(props::kMap, nullptr);
        return;
    }
    if (g_close.exchange(false)) put_away("X let go");
    if (const int c = g_want.exchange(-1); c >= 0 && g_hand.load() < 0) {
        g_hand = c;
        g_open_ms = now;
        g_zoom = 0.0f, g_zoom_to = 0;
        g_tick = 0;
        controllers::pulse(c, 0.4f, 25);
        audio::fx(audio::Fx::MapOut, 0.8f, c ? 0.5f : -0.5f);
        log::info("[map] in the %s hand; the waypoint %s", c ? "right" : "left",
                  locate::rva(What::MapSet) && locate::rva(What::MapClear) && locate::rva(What::MapSel) ? "can be set" : "cannot be set in this build");
    }
    const int h = g_hand.load();
    if (h < 0) {
        props::submit(props::kMap, nullptr);
        return;
    }
    if (!g_hold_ok[h].load()) {
        put_away("the hand is wanted");
        props::submit(props::kMap, nullptr);
        return;
    }
    const int jh = bp->ctrl[0] == h ? 0 : 1, o = 1 - h, jo = 1 - jh;
    if (!bp->hand_ok[jh]) {
        props::submit(props::kMap, nullptr);
        return;
    }
    if (g_tick++ % 3 == 0) read_game();

    float b[12];
    const float* R = bp->target_rot[jh];
    const float ct = std::cos(kTilt), st = std::sin(kTilt);
    for (int k = 0; k < 3; ++k) {
        const float r = R[k * 3], u = R[k * 3 + 1], a = R[k * 3 + 2];
        b[k] = -r;
        b[3 + k] = u * ct - a * st;
        b[6 + k] = -(a * ct + u * st);
        b[9 + k] = grab[jh][k];
    }
    if (h == 1)
        for (int k = 0; k < 3; ++k) b[9 + k] -= b[k] * 2.0f * g_page.c[0];
    const Page page = in_world(g_page, b);
    const float aspect = g_page.w / g_page.h;

    props::Draw d;
    d.frame = bp->frame;
    float board[12];
    compose(b, kBoardTurn, board);
    d.add(g_board, board);
    std::memcpy(d.c, page.c, 12);
    d.r = 0.2f;

    float jx, jy;
    g_live.cal.to_map(bp->root[0], bp->root[2], &jx, &jy);
    const float head = heading(-bp->cam[8], -bp->cam[10]);
    if (const int f = g_flicks.exchange(0)) {
        int& z = g_glass.held ? g_lens_to : g_zoom_to;
        const int top = (g_glass.held ? kLensZooms : kZooms) - 1, to = z + f < 0 ? 0 : z + f > top ? top : z + f;
        controllers::pulse(o, to != z ? 0.3f : 0.1f, 12);
        z = to;
    }
    g_lens += (static_cast<float>(g_lens_to) - g_lens) * (1.0f - std::exp(-dt / 0.10f));
    g_zoom += (static_cast<float>(g_zoom_to) - g_zoom) * (1.0f - std::exp(-dt / 0.10f));
    const View v = view_at(g_zoom, jx, jy, aspect);

    bool at_board = false, points = false, by_glass = false;
    float px = 0, py = 0, palm[3] = {};
    const bool free_o = g_point_ok[o].load() && bp->hand_ok[jo];
    if (free_o)
        for (int k = 0; k < 3; ++k) {
            const float e = grab[jo][k] - page.c[k];
            palm[0] += e * page.r[k], palm[1] += e * page.u[k], palm[2] += e * page.o[k];
        }
    {
        const bool was_held = g_glass.held, held = g_glass.step(hands::get(o).grip > (was_held ? 0.3f : 0.6f), free_o, palm, page.w, page.h);
        by_glass = free_o && !held && g_glass.near_it(palm, page.w, page.h);
        if (g_glass_near[o].exchange(by_glass) != by_glass && by_glass) controllers::pulse(o, 0.12f, 10);
        g_glass_near[h] = false;
        g_glass_hand = held ? o : -1;
        if (held != was_held) {
            if (held) controllers::pulse(o, 0.35f, 20);
            log::info("[map] the magnifying glass %s", held ? "taken" : "let go");
        }
    }
    if (g_point_ok[o].load() && bp->hand_ok[jo]) {
        const float* Q = bp->target_rot[jo];
        const float dir[3] = {-Q[2], -Q[5], -Q[8]};
        float tip[3], q[3] = {};
        for (int k = 0; k < 3; ++k) tip[k] = bp->tips_ok[jo] ? bp->index_tip[jo][k] : grab[jo][k] + dir[k] * 0.09f;
        for (int k = 0; k < 3; ++k) {
            const float e = tip[k] - page.c[k];
            q[0] += e * page.r[k], q[1] += e * page.u[k], q[2] += e * page.o[k];
        }
        const float m = g_at_board[o].load() ? kTouch + 0.03f : kTouch;
        at_board = std::fabs(q[0]) < page.w * 0.5f + m && std::fabs(q[1]) < page.h * 0.5f + m && std::fabs(q[2]) < m;
        points = point_at(page, tip, dir, kReach, &px, &py);
        at_board = at_board || points || g_glass.held;
        points = points && !g_glass.held;
    }
    if (g_at_board[o].exchange(at_board) != at_board && at_board) controllers::pulse(o, 0.12f, 10);
    g_points[o] = at_board;
    g_at_board[h] = g_points[h] = false;

    static float at[kMaxShown][2];
    int which[kMaxShown], n = 0;
    if (g_live.ok)
        for (int i = 0; i < g_live.n && n < kMaxShown; ++i) {
            float x, y;
            v.to_page(g_live.at[i][0], g_live.at[i][1], &x, &y);
            if (std::fabs(x) > 1.0f - 2.0f * kIconHalf / page.w || std::fabs(y) > 1.0f - 2.0f * kIconHalf / page.h) continue;
            at[n][0] = x, at[n][1] = y, which[n] = i;
            ++n;
        }
    const View lv = lens_view(v, g_glass.x, g_glass.y, g_lens, page.w);
    static float lat[kMaxLens][2];
    int lwhich[kMaxLens], ln = 0;
    if (g_live.ok)
        for (int i = 0; i < g_live.n && ln < kMaxLens; ++i) {
            float x, y;
            lv.to_page(g_live.at[i][0], g_live.at[i][1], &x, &y);
            if (!(std::hypot(x, y) < 0.86f)) continue;
            lat[ln][0] = x, lat[ln][1] = y, lwhich[ln] = i;
            ++ln;
        }
    const bool lens = g_glass.held;
    const int s = points ? snap(at, n, px, py, aspect, kSnap) : -1, ls = lens ? snap(lat, ln, 0, 0, 1.0f, kLensSnap * 0.5f) : -1;
    const int meant = s >= 0 ? which[s] : ls >= 0 ? lwhich[ls] : -1;
    const int snapped = meant >= 0 ? g_live.index[meant] : -1;
    if (snapped != g_snapped && snapped >= 0) controllers::pulse(o, 0.2f, 10);
    g_snapped = snapped;
    float way[1][2] = {{9.0f, 9.0f}}, lway[1][2] = {{9.0f, 9.0f}};
    if (g_live.ok && g_live.way) v.to_page(g_live.way_x, g_live.way_y, &way[0][0], &way[0][1]), lv.to_page(g_live.way_x, g_live.way_y, &lway[0][0], &lway[0][1]);
    const bool on_way = meant < 0 && ((points && snap(way, 1, px, py, aspect, kSnap) == 0) || (lens && snap(lway, 1, 0, 0, 1.0f, kLensSnap * 0.5f) == 0));
    const float t = hands::get(o).trigger;
    const bool was = g_trig;
    g_trig = t > (was ? 0.3f : 0.6f);
    if (g_trig && !was && (points || lens) && g_live.ok) {
        float mx, my;
        if (meant >= 0) mx = g_live.at[meant][0], my = g_live.at[meant][1];
        else if (lens) mx = lv.cx, my = lv.cy;
        else v.to_map(px, py, &mx, &my);
        ask(on_way, mx, my, snapped);
        controllers::pulse(o, 0.6f, 30);
        audio::fx(audio::Fx::MapMark, 0.8f, o ? 0.4f : -0.4f);
    }

    props::Decal paper = on_page(page, props::Decal::kPage, 0, 0, page.w * 0.5f, page.h * 0.5f, 0.0f);
    set_window(&paper, v.cx, v.cy, v.hw, v.hh);
    d.add(paper);
    float x, y;
    v.to_page(jx, jy, &x, &y);
    if (std::fabs(x) <= 1.0f && std::fabs(y) <= 1.0f) add_icon(&d, page, icon_cell(kTypePlayer), x, y, kMarkHalf, head, 0.0016f);
    const int way_cell = icon_cell(kTypeWaypoint);
    if (std::fabs(way[0][0]) <= 1.0f && std::fabs(way[0][1]) <= 1.0f)
        add_icon(&d, page, way_cell, way[0][0], way[0][1], on_way ? kMarkHalf * 1.4f : kMarkHalf, 0.0f, 0.0013f);
    if (points && meant < 0 && !on_way) add_icon(&d, page, way_cell, px, py, kMarkHalf * 0.6f, 0.0f, 0.0010f);

    if (g_body >= 0) {
        float w[12], k12[12], q[12];
        compose(b, g_body_pose, w);
        d.add(g_body, w);
        const float open = static_cast<float>(now - g_open_ms) * 0.001f - 0.25f;
        for (const Part& p : g_part) {
            if (p.object < 0 || !p.keys) continue;
            key_pose(p.keys->k.data(), static_cast<int>(p.keys->k.size() / 7), open, k12);
            compose(g_fit, k12, q);
            compose(b, q, w);
            d.add(p.object, w);
        }
        const Page face = in_world(g_face, b);
        d.add(on_page(face, props::Decal::kRadar, 0, 0, face.w * 0.5f, face.h * 0.5f, 0.0006f));
    }
    for (int i = 0; i < n; ++i) add_icon(&d, page, g_live.cell[which[i]], at[i][0], at[i][1], i == s ? kIconHalf * 1.6f : kIconHalf, 0.0f, i == s ? 0.0011f : 0.0005f);
    {
        const float gx = g_glass.x, gy = g_glass.y, r = Glass::kR;
        const props::Decal rim = on_page(page, props::Decal::kBrassDisc, gx, gy, r * 1.10f, r * 1.10f, kLift);
        if (g_glass_model >= 0) {
            float w[12];
            for (int k = 0; k < 3; ++k) w[k] = -page.r[k], w[3 + k] = page.u[k], w[6 + k] = -page.o[k], w[9 + k] = rim.pose[9 + k];
            d.add(g_glass_model, w);
        } else {
            props::Decal handle = rim;
            handle.kind = props::Decal::kBrassQuad;
            for (int k = 0; k < 3; ++k) {
                const float along = page.r[k] * Glass::kDirX + page.u[k] * Glass::kDirY, across = page.r[k] * -Glass::kDirY + page.u[k] * Glass::kDirX;
                handle.pose[k] = across * 0.0055f, handle.pose[3 + k] = -along * Glass::kHandle * 0.5f;
                handle.pose[9 + k] += along * (r + Glass::kHandle * 0.5f);
            }
            d.add(handle);
            d.add(rim);
        }
        Page g = page;
        std::memcpy(g.c, rim.pose + 9, 12);
        g.w = g.h = 2.0f * r;
        props::Decal pic = on_page(g, props::Decal::kDisc, 0, 0, r, r, 0.0008f);
        set_window(&pic, lv.cx, lv.cy, lv.hw, lv.hh);
        d.add(pic);
        for (int i = 0; i < ln; ++i)
            add_icon(&d, g, g_live.cell[lwhich[i]], lat[i][0], lat[i][1], i == ls ? kIconHalf * 2.2f : kIconHalf * 1.6f, 0.0f, i == ls ? 0.0017f : 0.0012f);
        lv.to_page(jx, jy, &x, &y);
        if (std::hypot(x, y) < 0.86f) add_icon(&d, g, icon_cell(kTypePlayer), x, y, kMarkHalf * 1.3f, head, 0.0022f);
        if (std::hypot(lway[0][0], lway[0][1]) < 0.86f) add_icon(&d, g, way_cell, lway[0][0], lway[0][1], on_way ? kMarkHalf * 1.8f : kMarkHalf * 1.3f, 0.0f, 0.0020f);
        if (lens && meant < 0 && !on_way) add_icon(&d, g, way_cell, 0, 0, kMarkHalf * 0.8f, 0.0f, 0.0018f);
    }
    props::submit(props::kMap, &d);
}

std::string command(const std::string& line) {
    if (line.find(" on") != std::string::npos) set_enabled(true, false);
    if (line.find(" off") != std::string::npos) set_enabled(false, false);
    if (g_hand.load() < 0) read_game();
    float x = 0, y = 0;
    int n = 0;
    if (g_hand.load() < 0) {
        if (line == "map clear") ask(true, 0, 0, -1);
        else if (std::sscanf(line.c_str(), "map way %f %f", &x, &y) == 2 && fin(x) && fin(y)) ask(false, x, y, -1);
        else if (std::sscanf(line.c_str(), "map icon %d", &n) == 1 && n >= 0 && n < g_live.n) ask(false, g_live.at[n][0], g_live.at[n][1], g_live.index[n]);
    }
    if (line == "map icons") {
        std::string s;
        for (int k = 0; k < g_live.n; ++k) s += " " + std::to_string(k) + ":" + std::to_string(g_live.cell[k]) + "@" + std::to_string(static_cast<int>(g_live.at[k][0])) + "," + std::to_string(static_cast<int>(g_live.at[k][1]));
        return "icons (cell@place):" + s;
    }
    char b[400];
    std::snprintf(b, sizeof(b), "map %s (models %s), hand %d, zoom %d; the game's map %s, its numbers %s (%.4f %.1f %.1f), %d icons, waypoint %s %.0f %.0f",
                  enabled() ? "on" : "off", g_models.load() ? "there" : "missing", g_hand.load(), g_zoom_to, g_live.ok ? "read" : "NOT read",
                  g_live.own ? "its own" : "the measured ones", g_live.cal.scale, g_live.cal.ox, g_live.cal.oz, g_live.n, g_live.way ? "at" : "none", g_live.way_x,
                  g_live.way_y);
    return b;
}

}
