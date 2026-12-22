#include "core/traversal.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>

#include "common/rdrvr_api.h"
#include "core/anchors.h"
#include "core/api.h"
#include "core/config.h"
#include "core/hooks.h"
#include "core/ladder.h"
#include "core/locate.h"
#include "core/log.h"

namespace rdrvr::traversal {
namespace {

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
template <class T>
bool wr(uintptr_t a, T v) {
    if (!a) return false;
    __try {
        *reinterpret_cast<T*>(a) = v;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

const uint8_t kLadderSearchHead[] = {0x48, 0x8b, 0xc4, 0x48, 0x89, 0x50, 0x10, 0x55, 0x56, 0x57, 0x41, 0x55, 0x48, 0x8d, 0x6c, 0x24};
using LadderSearch_t = uint64_t(__fastcall*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);
LadderSearch_t o_search = nullptr;

std::atomic<bool> g_game_ladders{false};
std::atomic<bool> g_hooked{false};
std::atomic<uint64_t> g_refused{0}, g_passed_on_ladder{0};
std::atomic<double> g_last_refused_ms{-1e12};

std::atomic<uintptr_t> g_actor{0}, g_mover{0};
std::atomic<double> g_cache_ms{-1e12};

uintptr_t find_player_actor() {
    RdrvrActorState st{};
    if (!api::actor_state(&st) || !st.object) return 0;
    const uint32_t h = static_cast<uint32_t>(st.object);
    uintptr_t pool = 0, obj = 0, apool = 0, actor = 0;
    uint16_t gen = 0, idx = 0, agen = 0, sgen = 0;
    if (!rd(anchors::addr(anchors::Id::ObjectsPool), &pool) || !pool) return 0;
    const uintptr_t slot = pool + static_cast<uintptr_t>(h & 0xffff) * 0x10;
    if (!rd(slot + 8, &gen) || gen != static_cast<uint16_t>(h >> 16) || !rd(slot, &obj) || !obj) return 0;
    if (!rd(obj + 0xb0, &idx) || !rd(obj + 0xb2, &agen) || !rd(anchors::addr(anchors::Id::ActorPool), &apool) || !apool) return 0;
    if (!rd(apool + idx * 0x10u + 8, &sgen) || sgen != agen || !rd(apool + idx * 0x10u, &actor)) return 0;
    return actor;
}
void refresh(double now) {
    if (now - g_cache_ms.load(std::memory_order_relaxed) < 200.0) return;
    g_cache_ms.store(now, std::memory_order_relaxed);
    const uintptr_t actor = find_player_actor();
    uintptr_t mover = 0;
    if (actor) rd(actor + 0x88, &mover);
    g_actor.store(actor, std::memory_order_relaxed);
    g_mover.store(mover, std::memory_order_relaxed);
}

uintptr_t comp_of(uintptr_t actor) {
    uintptr_t ped = 0, K = 0;
    return actor && rd(actor + 0x38, &ped) && ped && rd(ped + 0xaa8, &K) ? K : 0;
}
bool on_ladder(uintptr_t K) {
    uintptr_t lad = 0;
    uint32_t s = 0;
    return K && rd(K + 0x38, &lad) && lad && rd(lad + 0x18, &s) && s != 0;
}
bool on_ledge(uintptr_t K) {
    uintptr_t L = 0;
    int32_t s = 0;
    return K && rd(K + 0x48, &L) && L && rd(L + 0xf8, &s) && s != 0;
}

bool linked_anim(uintptr_t K) {
    uintptr_t lk = 0, pool = 0;
    uint16_t idx = 0, gen = 0, sgen = 0;
    if (!K || !rd(K + 0x50, &lk) || !lk || !rd(lk + 0x18, &idx) || !rd(lk + 0x1a, &gen) || idx == 0xffff) return false;
    if (!rd(anchors::addr(anchors::Id::ActorPool), &pool) || !pool) return false;
    return rd(pool + static_cast<uintptr_t>(idx) * 0x10u + 8, &sgen) && sgen == gen;
}

uint64_t __fastcall hk_search(uintptr_t mover, uintptr_t out, uintptr_t a3, uintptr_t a4) {
    if (g_game_ladders.load(std::memory_order_relaxed) || !mover) return o_search(mover, out, a3, a4);
    const double now = log::now_ms();
    refresh(now);
    if (mover != g_mover.load(std::memory_order_relaxed)) return o_search(mover, out, a3, a4);
    if (on_ladder(comp_of(g_actor.load(std::memory_order_relaxed)))) {
        g_passed_on_ladder.fetch_add(1, std::memory_order_relaxed);
        return o_search(mover, out, a3, a4);
    }
    ladder::tick(mover, now);
    wr<uint64_t>(mover + 0xae4, 0);
    wr<uint32_t>(mover + 0xae0, 0);
    const uint64_t n = g_refused.fetch_add(1, std::memory_order_relaxed);
    if (n == 0) log::info("[traversal] [Controls] GameLadders 0: the game's ladder search refused for John (the first time; NPCs keep theirs)");
    g_last_refused_ms.store(now, std::memory_order_relaxed);
    return 0;
}

std::atomic<int> g_why_last{0};
std::atomic<double> g_why_since{0.0};
std::atomic<uint64_t> g_episodes{0};
bool s_linked_last = false;
double s_linked_since = 0.0;
uint64_t s_linked_n = 0;

}

bool game_traversal_now(int* why) {
    const double now = log::now_ms();
    refresh(now);
    const uintptr_t K = comp_of(g_actor.load(std::memory_order_relaxed));
    const int w = on_ladder(K) ? 1 : on_ledge(K) ? 2 : 0;
    const int was = g_why_last.exchange(w, std::memory_order_relaxed);
    if (w != was) {
        if (w) {
            g_episodes.fetch_add(1, std::memory_order_relaxed);
            g_why_since.store(now, std::memory_order_relaxed);
            log::info("[traversal] the game's %s moves John: the stick and the room scale glue stand aside", w == 1 ? "ladder" : "vault / ledge");
        } else {
            log::info("[traversal] the game's %s over after %.2f s: the stick and the glue move John again", was == 1 ? "ladder" : "vault / ledge",
                      (now - g_why_since.load(std::memory_order_relaxed)) / 1000.0);
        }
    }
    const bool linked = linked_anim(K);
    if (linked != s_linked_last) {
        s_linked_last = linked;
        if (linked) {
            s_linked_since = now;
            if (++s_linked_n <= 40)
                log::info("[traversal] a linked animation plays on John (IS_ACTOR_PERFORMING_LINKED_ANIMATION; log only, the mod's drive "
                          "not stood aside): #%llu",
                          static_cast<unsigned long long>(s_linked_n));
        } else if (s_linked_n <= 40) {
            log::info("[traversal] the linked animation #%llu over after %.2f s", static_cast<unsigned long long>(s_linked_n),
                      (now - s_linked_since) / 1000.0);
        }
    }
    if (why) *why = w;
    return w != 0;
}

bool game_traversal_peek() {
    refresh(log::now_ms());
    const uintptr_t K = comp_of(g_actor.load(std::memory_order_relaxed));
    return on_ladder(K) || on_ledge(K);
}

void install() {
    g_game_ladders = config::get_bool("Controls", "GameLadders", false);
    if (g_game_ladders.load()) {
        log::info("[traversal] [Controls] GameLadders 1: John takes ladders the game's way (walking into them)");
        return;
    }
    const uintptr_t f = locate::addr(locate::What::LadderSearch);
    uint8_t head[sizeof(kLadderSearchHead)] = {};
    DWORD64 image = 0;
    PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(static_cast<DWORD64>(f), &image, nullptr);
    if (!f || !raw(f, head, sizeof(head)) || std::memcmp(head, kLadderSearchHead, sizeof(head)) != 0 || !fn || image + fn->BeginAddress != f) {
        log::warn("[traversal] [Controls] GameLadders 0: the ladder search at +%llx is not the known code: off (the game's ladders for John)",
                  static_cast<unsigned long long>(locate::rva(locate::What::LadderSearch)));
        return;
    }
    if (!hooks::install("traversal LadderSearch", reinterpret_cast<void*>(f), &hk_search, &o_search)) return;
    g_hooked = true;
    log::info("[traversal] [Controls] GameLadders 0: John never takes a ladder by walking into it ([Controls] Climb does ladders); "
              "NPCs keep the game's ladders; the ladder search +%llx hooked",
              static_cast<unsigned long long>(locate::rva(locate::What::LadderSearch)));
}

}
