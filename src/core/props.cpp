#include "core/props.h"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "core/config.h"
#include "core/log.h"

namespace rdrvr::props {
namespace {

std::vector<Object> g_objects;
std::vector<Frame> g_frames;
std::vector<Keys> g_keys;
std::vector<uint8_t> g_atlas;
int g_side = 0, g_mips = 0;
satchel_hang::Shape g_bag;
bool g_loaded = false;
MapPicture g_map;

struct Ring {
    Draw d[4];
    int head = 0;
    bool on = false;
};
std::mutex g_mu;
Ring g_ring[kSources];
std::atomic<double> g_last_ms[kSources] = {-1e12, -1e12};

bool finite(const float* p, size_t n) {
    for (size_t k = 0; k < n; ++k)
        if (!std::isfinite(p[k])) return false;
    return true;
}
const char* read_all(FILE* f) {
    auto get = [&](void* p, size_t n) { return std::fread(p, 1, n, f) == n; };
    char magic[4];
    uint32_t h[6];
    if (!get(magic, 4) || std::memcmp(magic, "JUPR", 4) != 0 || !get(h, sizeof(h)) || h[0] != 1) return "not a version-1 props file";
    if (h[1] == 0 || h[1] > 64 || h[2] > 64 || h[3] > 16 || h[4] < 64 || h[4] > 4096 || (h[4] & (h[4] - 1)) || h[5] < 3 || h[5] > 12) return "its counts are out of range";
    g_objects.resize(h[1]);
    for (Object& o : g_objects) {
        uint32_t n[2];
        if (!get(o.name, sizeof(o.name)) || o.name[23] || !get(n, sizeof(n))) return "cut short";
        if (n[0] == 0 || n[0] > 65535 || n[1] == 0 || n[1] > 300000 || n[1] % 3) return "a mesh's size is out of range";
        o.v.resize(n[0]);
        o.i.resize(n[1]);
        if (!get(o.v.data(), o.v.size() * sizeof(Vert)) || !get(o.i.data(), o.i.size() * 2)) return "cut short";
        if (!finite(o.v[0].p, o.v.size() * 8)) return "a mesh holds no numbers";
        for (uint16_t i : o.i)
            if (i >= n[0]) return "a mesh's index is out of range";
    }
    g_frames.resize(h[2]);
    for (Frame& a : g_frames)
        if (!get(a.name, sizeof(a.name)) || a.name[23] || !get(a.right, 14 * 4) || !finite(a.right, 14)) return "a frame is bad";
    g_keys.resize(h[3]);
    for (Keys& a : g_keys) {
        uint32_t n = 0;
        if (!get(a.name, sizeof(a.name)) || a.name[23] || !get(&n, 4) || n == 0 || n > 1000) return "a motion is bad";
        a.k.resize(static_cast<size_t>(n) * 7);
        if (!get(a.k.data(), a.k.size() * 4) || !finite(a.k.data(), a.k.size())) return "a motion is bad";
    }
    g_side = static_cast<int>(h[4]);
    g_mips = static_cast<int>(h[5]);
    size_t bytes = 0;
    for (int m = 0; m < g_mips; ++m) {
        if (!(g_side >> m)) return "too many mips";
        bytes += static_cast<size_t>(g_side >> m) * (g_side >> m) * 4;
    }
    g_atlas.resize(bytes);
    return get(g_atlas.data(), bytes) ? nullptr : "its picture is cut short";
}

const char* read_map(FILE* f) {
    char magic[4];
    uint32_t h[6];
    if (std::fread(magic, 1, 4, f) != 4 || std::memcmp(magic, "JUMP", 4) != 0 || std::fread(h, 1, sizeof(h), f) != sizeof(h) || h[0] != 1) return "not a version-1 map file";
    if (h[1] < 64 || h[1] > 16384 || h[1] % 4 || h[2] < 64 || h[2] > 16384 || h[2] % 4 || h[3] < 1 || h[3] > 5 || h[4] < 64 || h[4] > 4096 ||
        (h[4] & (h[4] - 1)) || h[5] < 1 || h[5] > 5)
        return "its sizes are out of range";
    auto blocks = [](uint32_t w, uint32_t t) { return static_cast<size_t>((w + 3) / 4) * ((t + 3) / 4); };
    size_t n = 0;
    for (uint32_t m = 0; m < h[3]; ++m) n += blocks(h[1] >> m, h[2] >> m) * 8;
    g_map.icons_at = n;
    for (uint32_t m = 0; m < h[5]; ++m) n += blocks(h[4] >> m, h[4] >> m) * 16;
    g_map.bytes.resize(n);
    if (std::fread(g_map.bytes.data(), 1, n, f) != n) return "cut short";
    g_map.w = static_cast<int>(h[1]), g_map.h = static_cast<int>(h[2]), g_map.mips = static_cast<int>(h[3]);
    g_map.icon = static_cast<int>(h[4]), g_map.icon_mips = static_cast<int>(h[5]);
    return nullptr;
}
void load_map() {
    wchar_t buf[MAX_PATH];
    const wchar_t* path = log::path_in_game_dir(L"RDRVR_map.bin", buf, MAX_PATH);
    FILE* f = nullptr;
    if (path && _wfopen_s(&f, path, L"rb") != 0) f = nullptr;
    if (!f) {
        log::info("[props] no RDRVR_map.bin in the game folder: no map board (RDRVR_Converter\\rdrvr_watch_dial.exe makes it)");
        return;
    }
    const char* bad = read_map(f);
    std::fclose(f);
    if (bad) {
        g_map = MapPicture{};
        log::warn("[props] RDRVR_map.bin not used: %s", bad);
        return;
    }
    log::info("[props] RDRVR_map.bin: the map %dx%d, its icons %d px", g_map.w, g_map.h, g_map.icon);
}

}

void load() {
    static_assert(sizeof(Vert) == 32 && offsetof(Frame, h) - offsetof(Frame, right) == 13 * 4);
    wchar_t buf[MAX_PATH];
    const wchar_t* path = log::path_in_game_dir(L"RDRVR_props.bin", buf, MAX_PATH);
    FILE* f = nullptr;
    if (path && _wfopen_s(&f, path, L"rb") != 0) f = nullptr;
    if (!f) {
        log::info("[props] no RDRVR_props.bin in the game folder: no satchel in the hand, no map board");
        return;
    }
    const char* bad = read_all(f);
    std::fclose(f);
    if (bad) {
        g_objects.clear(), g_frames.clear(), g_keys.clear(), g_atlas.clear();
        log::warn("[props] RDRVR_props.bin not used: %s", bad);
        return;
    }
    g_loaded = true;
    const float size = config::get_float("Holsters", "SatchelSize", 1.2f), strap = config::get_float("Holsters", "SatchelStrap", 0.3f);
    g_bag.size = !(size > 0.8f) ? 0.8f : size > 1.6f ? 1.6f : size;
    g_bag.strap = !(strap > 0.2f) ? 0.2f : strap > 1.0f ? 1.0f : strap;
    for (Object& o : g_objects)
        if (!std::strcmp(o.name, "satchel"))
            for (Vert& v : o.v) satchel_hang::reshape(v.p, g_bag);
    for (Frame& a : g_frames)
        if (!std::strcmp(a.name, "satchel_front")) satchel_hang::reshape(a.c, g_bag), a.w *= g_bag.size, a.h *= g_bag.size;
    load_map();
    size_t tris = 0;
    for (const Object& o : g_objects) tris += o.i.size() / 3;
    log::info("[props] RDRVR_props.bin: %zu objects, %zu triangles, %zu frames, %zu motions, a %d px picture", g_objects.size(), tris, g_frames.size(),
              g_keys.size(), g_side);
}
bool loaded() { return g_loaded; }
const satchel_hang::Shape& satchel_shape() { return g_bag; }
const std::vector<Object>& objects() { return g_objects; }
int object(const char* name) {
    for (size_t k = 0; k < g_objects.size(); ++k)
        if (!std::strcmp(g_objects[k].name, name)) return static_cast<int>(k);
    return -1;
}
const Frame* frame(const char* name) {
    for (const Frame& a : g_frames)
        if (!std::strcmp(a.name, name)) return &a;
    return nullptr;
}
const Keys* keys(const char* name) {
    for (const Keys& a : g_keys)
        if (!std::strcmp(a.name, name)) return &a;
    return nullptr;
}
int atlas_side() { return g_side; }
int atlas_mips() { return g_mips; }
const std::vector<uint8_t>& atlas() { return g_atlas; }
void drop_atlas() { std::vector<uint8_t>().swap(g_atlas); }
const MapPicture* map_picture() { return g_map.w ? &g_map : nullptr; }
void drop_map_picture() { std::vector<uint8_t>().swap(g_map.bytes); }

void Draw::add(int object, const float* pose) {
    if (object < 0 || n >= kMaxItems) return;
    item[n].object = object;
    std::memcpy(item[n].pose, pose, sizeof(item[n].pose));
    ++n;
}
void Draw::add(const Decal& d) {
    if (nd < kMaxDecals) decal[nd++] = d;
}
void submit(Source s, const Draw* d) {
    std::lock_guard lock(g_mu);
    Ring& r = g_ring[s];
    if (!d) {
        r = Ring{};
        g_last_ms[s] = -1e12;
        return;
    }
    if (!(r.on && r.d[r.head].frame == d->frame)) r.head = (r.head + 1) & 3;
    r.d[r.head] = *d;
    r.d[r.head].ms = log::now_ms();
    r.on = true;
    g_last_ms[s] = r.d[r.head].ms;
}
bool drawing() {
    const double now = log::now_ms();
    for (const auto& m : g_last_ms)
        if (now - m.load(std::memory_order_relaxed) < 250.0) return true;
    return false;
}
bool get(Source s, uint64_t frame, Draw* out) {
    std::lock_guard lock(g_mu);
    const Ring& r = g_ring[s];
    if (!r.on || log::now_ms() - r.d[r.head].ms > 250.0) return false;
    const Draw* best = &r.d[r.head];
    for (const Draw& d : r.d)
        if (d.n && d.frame == frame && best->ms - d.ms < 250.0) best = &d;
    *out = *best;
    return out->n > 0;
}

}
