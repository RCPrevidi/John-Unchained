#include "core/scene_targets.h"

#include <windows.h>
#include <d3d12.h>

#include <atomic>
#include <cstdio>

#include "core/anchors.h"
#include "core/d3d_hooks.h"
#include "core/log.h"

namespace rdrvr::scene_targets {
namespace {
using anchors::Id;

using Create_t = void* (*)(void* factory, const char* name, int type, int w, int h, int bpp, const void* record);

constexpr int kSizes = 6;
struct Set {
    int size = 0;
    unsigned char* rt[kCount]{};
};
Set g_sets[kSizes];
Set* g_in = nullptr;
unsigned char* g_game[kCount]{};
int g_was[2]{};
char g_why[160] = "";
std::atomic<bool> g_refused{false};

struct Copy {
    std::atomic<uintptr_t> of{0}, ours{0};
    alignas(16) unsigned char bytes[0x100]{};
};
Copy g_copies[kCount];

bool raw(uintptr_t a, void* out, size_t n) {
    SIZE_T got = 0;
    return a && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(a), out, n, &got) && got == n;
}
template <class T>
T rd(uintptr_t a, bool* ok) {
    T v{};
    if (!raw(a, &v, sizeof(v))) *ok = false;
    return v;
}
bool refuse(const char* what, const char* name) {
    std::snprintf(g_why, sizeof(g_why), "%s (%s)", what, name);
    g_refused = true;
    log::error("[scope] the small set of scene images refused: %s", g_why);
    return false;
}

bool find(uintptr_t renderer, unsigned char* (&out)[kCount]) {
    bool ok = true;
    uintptr_t p[kCount]{};
    p[kDepthResolve] = rd<uintptr_t>(renderer + 0x540, &ok);
    p[kRefraction] = rd<uintptr_t>(renderer + 0x548, &ok);
    const uintptr_t lighting = rd<uintptr_t>(anchors::addr(Id::LightingManager), &ok);
    if (lighting && rd<char>(lighting + 0x9c80, &ok)) p[kLight] = rd<uintptr_t>(lighting + 0x878, &ok);
    const uintptr_t shadow = rd<uintptr_t>(anchors::addr(Id::ShadowCollectorOwner), &ok);
    p[kCollector] = rd<uintptr_t>(shadow + 0x40, &ok);
    p[kCollectorDepth] = rd<uintptr_t>(shadow + 0x48, &ok);
    p[kTree] = rd<uintptr_t>(anchors::addr(Id::ExtraSceneTarget), &ok);
    if (rd<uint64_t>(anchors::addr(Id::GrassEnabled), &ok)) {
        const uintptr_t grass = rd<uintptr_t>(anchors::addr(Id::GrassManager), &ok);
        if (grass) p[kGrassLight] = rd<uintptr_t>(grass + 0xb128, &ok), p[kGrassColour] = rd<uintptr_t>(grass + 0xb130, &ok);
    }
    const uintptr_t post = rd<uintptr_t>(anchors::addr(Id::PostFxSingleton), &ok);
    p[kScene] = rd<uintptr_t>(post + 0x10, &ok);
    p[kVelocity] = rd<uintptr_t>(post + 0x3f0, &ok);
    p[kReactivity] = rd<uintptr_t>(post + 0x3f8, &ok);
    if (!ok) return refuse("the game's images could not be read", "an owner");
    const bool must[kCount] = {true, true, true, true, false, false, false, false, true, false, false};
    for (int i = 0; i < kCount; ++i) {
        if (!p[i]) {
            if (must[i]) return refuse("the game has no such image", kRecipes[i].name);
            continue;
        }
        if (rd<uintptr_t>(p[i], &ok) != anchors::addr(Id::RtVtbl) || !ok || rd<int>(p[i] + kKind, &ok) != kRecipes[i].type || !ok)
            return refuse("not an image object of the kind expected", kRecipes[i].name);
        for (int k = 0; k < i; ++k)
            if (p[k] == p[i]) return refuse("two owners hold the same image", kRecipes[i].name);
        out[i] = reinterpret_cast<unsigned char*>(p[i]);
    }
    return true;
}

const D3D12_RESOURCE_DESC* desc_of(const void* rt, const char* name, D3D12_RESOURCE_DESC* d) {
    char where[64] = "";
    auto* r = static_cast<ID3D12Resource*>(const_cast<void*>(d3d::resource_in_object(rt, kObject, name, where, sizeof(where))));
    if (!r) return nullptr;
    *d = r->GetDesc();
    return d;
}

bool make(Set& s, int size, unsigned char* const (&game)[kCount]) {
    void* factory = *reinterpret_cast<void**>(anchors::addr(Id::GrcContext));
    if (!factory) return refuse("no image factory", "GrcContext");
    const auto create = reinterpret_cast<Create_t>((*reinterpret_cast<void***>(factory))[0x88 / 8]);
    for (int i = 0; i < kCount; ++i) {
        if (!game[i] || s.rt[i]) continue;
        Recipe r = kRecipes[i];
        if (i == kScene && *reinterpret_cast<const uint64_t*>(anchors::addr(Id::TargetFormatFlag))) r.format = 6;
        D3D12_RESOURCE_DESC a{}, b{};
        if (!desc_of(game[i], r.name, &a)) return refuse("the game's texture was not found", r.name);
        if (a.SampleDesc.Count != 1) return refuse("a multisampled image", r.name);
        alignas(16) unsigned char d[kRecord];
        record(r, d);
        auto* rt = static_cast<unsigned char*>(create(factory, r.mine, r.type, size, size, 0x20, d));
        if (!rt) return refuse("the factory made no image", r.name);
        if (!desc_of(rt, r.mine, &b)) return refuse("the small texture was not found", r.name);
        if (a.Format != b.Format || a.Flags != b.Flags || b.SampleDesc.Count != 1 || a.MipLevels != b.MipLevels ||
            a.DepthOrArraySize != b.DepthOrArraySize || b.Width != static_cast<UINT64>(size) || b.Height != static_cast<UINT>(size)) {
            log::error("[scope] %s: the game's format %d flags %d, the small one's %d / %d, %llux%u", r.name, static_cast<int>(a.Format),
                       static_cast<int>(a.Flags), static_cast<int>(b.Format), static_cast<int>(b.Flags), static_cast<unsigned long long>(b.Width), b.Height);
            return refuse("the small texture is not the same kind", r.name);
        }
        s.rt[i] = rt;
    }
    s.size = size;
    return true;
}
}

bool begin(void* renderer, int size) {
    if (g_refused || g_in || !renderer || size < 64 || size > 4096) return false;
    unsigned char* game[kCount]{};
    if (!find(reinterpret_cast<uintptr_t>(renderer), game)) return false;
    Set* s = nullptr;
    for (Set& k : g_sets)
        if (k.size == size || !k.size) {
            s = &k;
            break;
        }
    if (!s) {
        std::snprintf(g_why, sizeof(g_why), "%d sizes made already: restart the game for another", kSizes);
        return false;
    }
    if (!make(*s, size, game)) return false;
    char* r = static_cast<char*>(renderer);
    std::memcpy(g_was, r + 0x554, sizeof(g_was));
    for (int i = 0; i < kCount; ++i) {
        g_game[i] = game[i];
        if (!game[i]) continue;
        std::memcpy(g_copies[i].bytes, game[i], kObject);
        uintptr_t tex = 0;
        std::memcpy(&tex, s->rt[i] + kContents, sizeof(tex));
        g_copies[i].ours.store(tex, std::memory_order_relaxed);
        g_copies[i].of.store(reinterpret_cast<uintptr_t>(game[i]), std::memory_order_release);
        exchange(game[i], s->rt[i]);
    }
    const int now[2] = {size, size};
    std::memcpy(r + 0x554, now, sizeof(now));
    g_in = s;
    return true;
}

void end(void* renderer) {
    if (!g_in) return;
    for (int i = 0; i < kCount; ++i)
        if (g_game[i]) exchange(g_game[i], g_in->rt[i]);
    std::memcpy(static_cast<char*>(renderer) + 0x554, g_was, sizeof(g_was));
    g_in = nullptr;
}

const char* why() { return g_why; }
bool refused() { return g_refused; }

void* scene(int size) {
    if (g_in || !size) return nullptr;
    for (const Set& k : g_sets)
        if (k.size == size) return k.rt[kScene];
    return nullptr;
}

void* image(const char* name, int size) {
    void* factory = *reinterpret_cast<void**>(anchors::addr(Id::GrcContext));
    if (!factory) return nullptr;
    alignas(16) unsigned char d[kRecord];
    record(kRecipes[kScene], d);
    return reinterpret_cast<Create_t>((*reinterpret_cast<void***>(factory))[0x88 / 8])(factory, name, kRecipes[kScene].type, size, size, 0x20, d);
}

uintptr_t original(uintptr_t rt) {
    if (rt)
        for (const Copy& c : g_copies)
            if (c.of.load(std::memory_order_acquire) == rt) {
                uintptr_t tex = 0;
                const bool out = raw(rt + kContents, &tex, sizeof(tex)) && tex && tex == c.ours.load(std::memory_order_relaxed);
                return out ? reinterpret_cast<uintptr_t>(c.bytes) : rt;
            }
    return 0;
}

}
