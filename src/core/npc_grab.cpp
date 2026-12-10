#include "core/npc_grab.h"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "common/rdrvr_api.h"
#include "core/anchors.h"
#include "core/api.h"
#include "core/body.h"
#include "core/config.h"
#include "core/controls.h"
#include "core/dual.h"
#include "core/gun_melee.h"
#include "core/hands.h"
#include "core/holster.h"
#include "core/log.h"
#include "core/menu.h"
#include "core/offhand.h"
#include "core/physics.h"
#include "core/strike.h"

namespace rdrvr::npc_grab {
namespace {

constexpr uint32_t kGetObjectPosition = 0x31201B4Cu;
constexpr uint32_t kBonePosition = 0x30516389u;
constexpr uint32_t kIsActorHuman = 0x882C84DCu;
constexpr uint32_t kCreateLeash = 0x9BCC06E2u;
constexpr uint32_t kAttachBone = 0x82A73B3Du;
constexpr uint32_t kStayConstrained = 0x5A72DD49u;
constexpr uint32_t kAttachWorld = 0x0FCDB481u;
constexpr uint32_t kConstrain = 0x8EA68EB5u;
constexpr uint32_t kConstraintLength = 0x7F190CA3u;
constexpr uint32_t kReleaseConstraint = 0x7A1376B0u;
constexpr uint32_t kDestroyObject = 0x21144994u;
constexpr uint32_t kIsMoverFrozen = 0x9C12BD5Au;
constexpr uint32_t kEnableMover = 0xE29F0A39u;
constexpr uint8_t kTypeActor = 0x0f, kTypeCorpse = 0x1d;

std::atomic<bool> g_on{true}, g_living{true};
std::atomic<bool> g_knock{true};
constexpr double kKnockEveryMs = 700.0;
constexpr int kKnockMax = 12;
float g_reach = 0.30f;
float g_len = 0.15f;
float g_radius = 0.002f;
constexpr float kScanRange = 2.0f;
constexpr double kScanMs = 150.0, kCandMs = 400.0, kMoveMs = 30.0, kStageMs = 600.0;
constexpr float kGripOn = 0.6f, kGripOff = 0.35f;
const char* const kCorpseBones[] = {"neck", "wrist_l", "wrist_r", "ankle_l", "ankle_r"};
const char* const kLivingBones[] = {"neck"};
const char* const kRopeName = "rdrvrGrab";

uint64_t f32bits(float f) {
    uint32_t u = 0;
    std::memcpy(&u, &f, 4);
    return u;
}
uint64_t pack2(float a, float b) { return f32bits(a) | (f32bits(b) << 32); }
float dist3(const float a[3], const float b[3]) {
    return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}
bool result(uint64_t id, RdrvrNativeResult* r) { return id && api::wait_native(id, r, 0); }
bool raw(uintptr_t a, void* out, size_t n) {
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(a), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
template <class T>
bool rd(uintptr_t a, T* out) {
    return a && raw(a, out, sizeof(T));
}
bool actor_place(uint32_t h, float out[3]) {
    uintptr_t pool = 0, obj = 0, apool = 0, actor = 0, mover = 0;
    uint16_t gen = 0, idx = 0, agen = 0, sgen = 0;
    if (!rd(anchors::addr(anchors::Id::ObjectsPool), &pool) || !pool) return false;
    const uintptr_t slot = pool + static_cast<uintptr_t>(h & 0xffff) * 0x10;
    if (!rd(slot + 8, &gen) || gen != static_cast<uint16_t>(h >> 16) || !rd(slot, &obj) || !obj) return false;
    if (!rd(obj + 0xb0, &idx) || !rd(obj + 0xb2, &agen) || !rd(anchors::addr(anchors::Id::ActorPool), &apool) || !apool) return false;
    if (!rd(apool + idx * 0x10u + 8, &sgen) || sgen != agen || !rd(apool + idx * 0x10u, &actor) || !actor) return false;
    return rd(actor + 0x88, &mover) && mover && raw(mover + 0x70, out, 12) && std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}

struct BoneQ {
    uint32_t obj = 0;
    const char* bone = "";
    bool corpse = false;
    uint64_t id = 0, human_id = 0, frozen_id = 0;
};
struct Scan {
    int stage = 0;
    double t0 = 0.0, next = 0.0;
    float palm[3] = {};
    std::vector<uint32_t> objs;
    std::vector<uint8_t> types;
    std::vector<uint64_t> ids;
    std::vector<BoneQ> bq;
};
struct Cand {
    double ms = -1e12;
    uint32_t obj = 0;
    const char* bone = "";
    bool corpse = false;
    float d = 1e9f;
    float p[3] = {};
};
struct Hold {
    int stage = 0;
    uint64_t create_id = 0;
    uint32_t leash = 0, obj = 0;
    const char* bone = "";
    bool corpse = false;
    double t0 = 0.0, last_move = 0.0;
    uint32_t attacker = 0;
    double knock_ms = -1e12;
    int knocks = 0;
};
Scan g_scan[2];
Cand g_cand[2];
Hold g_hold[2];
bool g_grip[2] = {false, false};
std::atomic<bool> g_want[2] = {false, false}, g_held[2] = {false, false};
std::atomic<bool> g_test{false};
std::mutex g_mutex;
std::atomic<uint64_t> g_scans{0}, g_grabs{0}, g_fails{0}, g_releases{0}, g_moves{0};

bool hand_empty(int c, const RdrvrActorState& st) {
    if (c == controls::gun_hand() && st.weapon >= 0) return false;
    const dual::State ds = dual::state();
    if (ds.on && ds.ctrl == c) return false;
    return !holster::grip_wanted(c) && !holster::grip_consumed(c) && !physics::holding(c) && !offhand::held(c);
}
bool palm_of(const body::BodyPoints& bp, int c, float out[3]) {
    for (int j = 0; j < 2; ++j) {
        if (bp.ctrl[j] != c || !bp.hand_ok[j]) continue;
        for (int k = 0; k < 3; ++k) out[k] = bp.hand[j][k] - bp.target_rot[j][k * 3 + 2] * 0.08f;
        return true;
    }
    return false;
}

void scan_tick(int c, const float palm[3], const RdrvrActorState& st, double now) {
    Scan& s = g_scan[c];
    if (s.stage != 0 && now - s.t0 > kStageMs) s.stage = 0, s.next = now;
    if (s.stage == 0) {
        if (now < s.next) return;
        static uint32_t objs[8192];
        static uint8_t types[8192];
        const int n = gun_melee::object_handles(objs, types, 8192);
        s.objs.clear(), s.types.clear(), s.ids.clear(), s.bq.clear();
        for (int i = 0; i < n && s.objs.size() < 24; ++i) {
            if (types[i] != kTypeActor && types[i] != kTypeCorpse) continue;
            uint64_t id = 0;
            if (types[i] == kTypeActor) {
                float p[3];
                if (!g_living.load(std::memory_order_relaxed) || static_cast<int32_t>(objs[i]) == st.object || !actor_place(objs[i], p) ||
                    dist3(p, palm) > kScanRange)
                    continue;
            } else {
                const uint64_t a[2] = {objs[i], 0};
                id = api::queue_native(kGetObjectPosition, a, 2, 2);
                if (!id) continue;
            }
            s.objs.push_back(objs[i]);
            s.types.push_back(types[i]);
            s.ids.push_back(id);
        }
        std::memcpy(s.palm, palm, sizeof(s.palm));
        s.t0 = now;
        s.stage = s.objs.empty() ? 0 : 1;
        s.next = now + kScanMs;
        g_scans.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (s.stage == 1) {
        RdrvrNativeResult r{};
        uint64_t last = 0;
        for (uint64_t id : s.ids) last = id > last ? id : last;
        if (last && !api::result_posted(last, nullptr)) return;
        for (size_t i = 0; i < s.objs.size(); ++i) {
            if (s.ids[i]) {
                if (!result(s.ids[i], &r) || dist3(r.vec, s.palm) > kScanRange) continue;
            }
            const bool corpse = s.types[i] == kTypeCorpse;
            const char* const* bones = corpse ? kCorpseBones : kLivingBones;
            const int nb = corpse ? 5 : 1;
            uint64_t hid = 0, fid = 0;
            if (!corpse) {
                const uint64_t a[1] = {s.objs[i]};
                hid = api::queue_native(kIsActorHuman, a, 1, 0);
                fid = api::queue_native(kIsMoverFrozen, a, 1, 0);
            }
            for (int b = 0; b < nb; ++b) {
                const uint64_t a[3] = {s.objs[i], reinterpret_cast<uint64_t>(bones[b]), 0};
                BoneQ q;
                q.obj = s.objs[i], q.bone = bones[b], q.corpse = corpse, q.human_id = hid, q.frozen_id = fid;
                q.id = api::queue_native(kBonePosition, a, 3, 3);
                if (q.id) s.bq.push_back(q);
            }
        }
        s.stage = s.bq.empty() ? 0 : 2;
        if (s.bq.empty()) g_cand[c] = Cand{};
        return;
    }
    if (!api::result_posted(s.bq.back().id, nullptr)) return;
    Cand best;
    RdrvrNativeResult r{};
    for (const BoneQ& q : s.bq) {
        if (!result(q.id, &r) || (r.value & 0xff) == 0) continue;
        if (!q.corpse) {
            RdrvrNativeResult h{}, f{};
            if (!result(q.human_id, &h) || (h.value & 0xff) == 0) continue;
            if (!result(q.frozen_id, &f) || (f.value & 0xff) != 0) continue;
        }
        const float d = dist3(r.vec, palm);
        if (d < best.d) {
            best.d = d, best.obj = q.obj, best.bone = q.bone, best.corpse = q.corpse, best.ms = now;
            std::memcpy(best.p, r.vec, sizeof(best.p));
        }
    }
    g_cand[c] = best;
    s.stage = 0;
}

bool ko_points(uint32_t obj, float* ko) {
    uintptr_t a = gun_melee::actor_ptr(obj), H = 0;
    return a && rd(a + 0x60, &H) && H && rd(H + 0x2c, ko) && std::isfinite(*ko);
}
void knock_step(int c, Hold& h, const float* palm, double now) {
    if (h.corpse || !palm || !g_knock.load(std::memory_order_relaxed) || h.knocks >= kKnockMax || now - h.knock_ms < kKnockEveryMs) return;
    float ko = 0.0f;
    if (!ko_points(h.obj, &ko) || ko <= 0.0f) return;
    if (!strike::grab_knock_down(h.obj, h.attacker, palm)) return;
    h.knock_ms = now;
    ++h.knocks;
    log::info("[grab] the %s hand's man %u knocked down%s (knock-out points %.1f, try %d)", c ? "right" : "left", h.obj,
              h.knocks > 1 ? " again (up while held)" : "", ko, h.knocks);
}

void start(int c, const float palm[3], double now, uint32_t attacker) {
    const Cand& k = g_cand[c];
    Hold& h = g_hold[c];
    h = Hold{};
    h.obj = k.obj, h.bone = k.bone, h.corpse = k.corpse, h.t0 = now, h.attacker = attacker;
    if (!k.corpse) {
        const uint64_t a[1] = {k.obj};
        api::queue_native(kEnableMover, a, 1, 0);
    }
    const uint64_t a[15] = {k.obj, reinterpret_cast<uint64_t>(kRopeName), f32bits(10.0f), 5, 1, f32bits(g_radius), f32bits(10.0f),
                            f32bits(10000.0f), f32bits(200.0f), f32bits(8.0f), f32bits(100.0f), f32bits(1.0f), 1, 0, 0};
    h.create_id = api::queue_native(kCreateLeash, a, 15, 0);
    h.stage = h.create_id ? 1 : 0;
    log::info("[grab] the %s hand takes %s %u by the %s (%.2f m from the palm)", c ? "right" : "left", k.corpse ? "the body" : "the man",
              k.obj, k.bone, dist3(k.p, palm));
}
void move_end(Hold& h, const float p[3], double now) {
    const uint64_t a[6] = {h.leash, pack2(p[0], p[1]), f32bits(p[2]), 0, 0, 1};
    api::queue_native(kAttachWorld, a, 6, 0);
    h.last_move = now;
    g_moves.fetch_add(1, std::memory_order_relaxed);
}
void finish(int c, const char* why) {
    Hold& h = g_hold[c];
    if (h.stage == 2 && h.leash) {
        const uint64_t a[1] = {h.leash};
        api::queue_native(kReleaseConstraint, a, 1, 0);
        api::queue_native(kDestroyObject, a, 1, 0);
        g_releases.fetch_add(1, std::memory_order_relaxed);
        log::info("[grab] the %s hand lets go of %u (%s, held %.1f s; knocked down %d times)", c ? "right" : "left", h.obj, why,
                  (log::now_ms() - h.t0) / 1000.0, h.knocks);
    } else if (h.stage == 1) {
        g_fails.fetch_add(1, std::memory_order_relaxed);
    }
    if (h.stage != 1) h = Hold{};
    else h.stage = -1;
}
void tick(int c, const float* palm, bool empty, bool grip, double now, const RdrvrActorState& st) {
    Hold& h = g_hold[c];
    if (h.stage == -1) {
        RdrvrNativeResult r{};
        if (result(h.create_id, &r)) {
            const uint32_t leash = static_cast<uint32_t>(r.value);
            if (leash) {
                const uint64_t a[1] = {leash};
                api::queue_native(kDestroyObject, a, 1, 0);
            }
            h = Hold{};
        } else if (now - h.t0 > 2000.0) {
            h = Hold{};
        }
    }
    if (h.stage == 1) {
        RdrvrNativeResult r{};
        if (result(h.create_id, &r)) {
            h.leash = static_cast<uint32_t>(r.value);
            if (!h.leash || !palm) {
                g_fails.fetch_add(1, std::memory_order_relaxed);
                log::info("[grab] no rope made for %u (the game refused)", h.obj);
                h = Hold{};
            } else {
                const uint64_t ab[10] = {h.leash, h.obj, reinterpret_cast<uint64_t>(h.bone), 0, 0, 0, 0, 0, 1, 1};
                api::queue_native(kAttachBone, ab, 10, 0);
                const uint64_t as[2] = {h.leash, 1};
                api::queue_native(kStayConstrained, as, 2, 0);
                move_end(h, palm, now);
                const uint64_t ac[1] = {h.leash};
                api::queue_native(kConstrain, ac, 1, 0);
                const uint64_t al[2] = {h.leash, f32bits(g_len)};
                api::queue_native(kConstraintLength, al, 2, 0);
                h.stage = 2;
                g_grabs.fetch_add(1, std::memory_order_relaxed);
            }
        } else if (now - h.t0 > kStageMs) {
            finish(c, "no answer");
        }
    }
    if (h.stage == 2) {
        if (!grip || !palm) {
            finish(c, !grip ? "the hand opened" : "no hand");
        } else if (now - h.last_move >= kMoveMs) {
            move_end(h, palm, now);
        }
    }
    if (h.stage == 1 || h.stage == 2) knock_step(c, h, palm, now);
    const bool held = h.stage == 1 || h.stage == 2;
    if (!held && palm && empty) scan_tick(c, palm, st, now);
    const Cand& k = g_cand[c];
    const bool in_reach = palm && empty && now - k.ms < kCandMs && k.obj && dist3(k.p, palm) <= g_reach;
    g_want[c] = held || in_reach;
    g_held[c] = held;
}

}

void init() {
    g_on = config::get_bool("Hands", "GrabNpcs", true);
    g_living = config::get_bool("Hands", "GrabLiving", true);
    g_knock = config::get_bool("Hands", "GrabKnockDown", true);
    g_reach = static_cast<float>(std::fmin(0.6, std::fmax(0.05, config::get_float("Hands", "GrabReach", 0.30))));
    g_len = static_cast<float>(std::fmin(1.5, std::fmax(0.02, config::get_float("Hands", "GrabRope", 0.15))));
    g_radius = static_cast<float>(std::fmin(0.05, std::fmax(0.0005, config::get_float("Hands", "GrabRopeRadius", 0.002))));
    log::info("[grab] [Hands] GrabNpcs %d (living %d): an empty hand gripping a body part within %.2f m holds it on a %.2f m rope (the game's "
              "leash, radius %.3f): a corpse by the neck, a wrist or an ankle, a living human by the neck (knocked down while held: "
              "GrabKnockDown %d, [Strike] On %d)",
              g_on.load() ? 1 : 0, g_living.load() ? 1 : 0, g_reach, g_len, g_radius, g_knock.load() ? 1 : 0, strike::enabled() ? 1 : 0);
}

void frame(double now) {
    if (!g_on.load(std::memory_order_relaxed) || g_test.load(std::memory_order_relaxed)) return;
    std::lock_guard lock(g_mutex);
    RdrvrActorState st{};
    const bool have = api::actor_state(&st) && st.actor;
    const bool able = have && !menu::visible() && !(st.flags & (RDRVR_ACTOR_MOUNTED | RDRVR_ACTOR_DRIVING));
    body::BodyPoints bp{};
    const bool have_bp = body::body_points(&bp);
    for (int c = 0; c < 2; ++c) {
        const hands::Hand hd = hands::get(c);
        const bool was = g_grip[c];
        g_grip[c] = hd.grip > (was ? kGripOff : kGripOn);
        float palm[3];
        const bool pok = able && have_bp && palm_of(bp, c, palm);
        const bool empty = able && hand_empty(c, st);
        if (g_grip[c] && !was && g_hold[c].stage == 0 && pok && empty && now - g_cand[c].ms < kCandMs && g_cand[c].obj &&
            dist3(g_cand[c].p, palm) <= g_reach)
            start(c, palm, now, static_cast<uint32_t>(st.actor));
        tick(c, pok ? palm : nullptr, empty, g_grip[c], now, st);
    }
}

bool grip_wanted(int c) { return c >= 0 && c < 2 && g_want[c].load(std::memory_order_relaxed); }
bool holding(int c) { return c >= 0 && c < 2 && g_held[c].load(std::memory_order_relaxed); }

std::string status() {
    char b[256];
    std::snprintf(b, sizeof(b), "grab npcs %d (scans %llu, grabs %llu, failed %llu, let go %llu, rope moves %llu; holding %d %d)", g_on.load() ? 1 : 0,
                  static_cast<unsigned long long>(g_scans.load()), static_cast<unsigned long long>(g_grabs.load()),
                  static_cast<unsigned long long>(g_fails.load()), static_cast<unsigned long long>(g_releases.load()),
                  static_cast<unsigned long long>(g_moves.load()), g_held[0].load() ? 1 : 0, g_held[1].load() ? 1 : 0);
    return b;
}

std::string command(const std::vector<std::string>& t) {
    const std::string sub = t.size() >= 2 ? t[1] : "status";
    if (sub == "status") return status();
    char out[400];
    RdrvrActorState st{};
    if (!api::actor_state(&st) || !st.actor) return "ERROR no John";
    if ((sub == "at" || sub == "move") && t.size() >= 5) {
        float p[3];
        for (int k = 0; k < 3; ++k) p[k] = std::strtof(t[2 + k].c_str(), nullptr);
        g_test = true;
        const double t0 = log::now_ms();
        if (sub == "at") {
            {
                std::lock_guard lock(g_mutex);
                g_hold[1] = Hold{};
                g_cand[1] = Cand{};
                g_scan[1] = Scan{};
            }
            bool pressed = false;
            while (log::now_ms() - t0 < 3000.0) {
                const double now = log::now_ms();
                {
                    std::lock_guard lock(g_mutex);
                    if (!pressed && now - g_cand[1].ms < kCandMs && g_cand[1].obj && dist3(g_cand[1].p, p) <= g_reach) {
                        start(1, p, now, static_cast<uint32_t>(st.actor));
                        pressed = true;
                    }
                    tick(1, p, true, pressed, now, st);
                    if (pressed && g_hold[1].stage == 2) break;
                }
                Sleep(5);
            }
            std::lock_guard lock(g_mutex);
            const Cand& k = g_cand[1];
            std::snprintf(out, sizeof(out), "%s: candidate %u %s %.2f m; hold stage %d leash %u (%.0f ms)", pressed ? "grabbed" : "nothing within reach", k.obj,
                          k.bone, k.d, g_hold[1].stage, g_hold[1].leash, log::now_ms() - t0);
            return out;
        }
        while (log::now_ms() - t0 < 500.0) {
            {
                std::lock_guard lock(g_mutex);
                tick(1, p, true, true, log::now_ms(), st);
            }
            Sleep(5);
        }
        std::snprintf(out, sizeof(out), "held at (%.2f %.2f %.2f): hold stage %d, %s", p[0], p[1], p[2], g_hold[1].stage, status().c_str());
        return out;
    }
    if (sub == "release") {
        {
            std::lock_guard lock(g_mutex);
            tick(1, nullptr, true, false, log::now_ms(), st);
            g_hold[1] = g_hold[1].stage == -1 ? g_hold[1] : Hold{};
        }
        g_test = false;
        return "released: " + status();
    }
    return "ERROR usage: npcgrab status | at x y z | move x y z | release";
}

}
