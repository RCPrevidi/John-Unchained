#include "core/scope_picture.h"

#include <windows.h>
#include <d3d12.h>

#include <atomic>
#include <bit>
#include <cmath>
#include <cstdio>
#include <utility>
#include <vector>

#include "core/anchors.h"
#include "core/d3d_hooks.h"
#include "core/log.h"
#include "core/scene_targets.h"

namespace rdrvr::scope_picture {
namespace {
using anchors::Id;

constexpr size_t kLuminance = 0x80, kEffect = 0x5c8, kFullResMap = 0x5d0, kRenderAnisoMap = 0x5e0, kAdaptedLuminanceMap = 0x5e8,
                 kToneMapping = 0x7fc, kCopyRt = 0x7a0;

using PostPass_t = void (*)(void* postfx, void* dst, void* src, uintptr_t technique, uintptr_t var, uintptr_t a6, uintptr_t a7, uintptr_t a8,
                            uintptr_t a9, uintptr_t a10, uintptr_t a11, uintptr_t a12, uintptr_t a13, uintptr_t a14);
using VarDirty_t = void (*)(void* eff, int index);

template <class T>
T& at(void* p, size_t o) {
    return *reinterpret_cast<T*>(static_cast<char*>(p) + o);
}
template <class T>
T& global(Id id) {
    return *reinterpret_cast<T*>(anchors::addr(id));
}
uintptr_t bits(float v) { return std::bit_cast<uint32_t>(v); }

struct Image {
    const char* name = "";
    void* rt = nullptr;
    ID3D12Resource* res = nullptr;
    ID3D12Resource* stage = nullptr;
    int size = 0;
    std::atomic<int> views{0};
    uint64_t view[4] = {};
};
constexpr int kSizes = 6;
Image g_pics[kSizes] = {{"RDRVR scope Picture 1"}, {"RDRVR scope Picture 2"}, {"RDRVR scope Picture 3"},
                       {"RDRVR scope Picture 4"}, {"RDRVR scope Picture 5"}, {"RDRVR scope Picture 6"}};
Image g_black = {"RDRVR scope Black"};
std::atomic<bool> g_black_ok{false}, g_failed{false}, g_hooked{false};
int g_pending = 0;
std::atomic<uint32_t> g_fresh{0};
std::atomic<Image*> g_shown{nullptr};
std::atomic<uint64_t> g_asked{0}, g_bound{0}, g_toned{0}, g_copied{0}, g_missed{0};
std::atomic<int> g_dump_state{0};
ID3D12Resource* g_dump = nullptr;
D3D12_PLACED_SUBRESOURCE_FOOTPRINT g_dump_at{};
Image* g_owed = nullptr;
ID3D12GraphicsCommandList* g_owed_cl = nullptr;

bool fail(const char* what) {
    if (!g_failed.exchange(true)) log::error("[scope] the picture in the lens refused: %s; the full-eye view instead", what);
    return false;
}

Image* of_view(uint64_t h) {
    auto has = [h](const Image& i) {
        for (int k = i.views.load(std::memory_order_acquire); k > 0; --k)
            if (i.view[k - 1] == h) return true;
        return false;
    };
    if (has(g_black)) return &g_black;
    for (Image& i : g_pics)
        if (has(i)) return &i;
    return nullptr;
}

void settle(ID3D12GraphicsCommandList* cl, Image& i) {
    ID3D12GraphicsCommandList* wcl = nullptr;
    uint32_t st = 0;
    if (!d3d::watched_state(i.res, &wcl, &st) || wcl != cl) st = D3D12_RESOURCE_STATE_RENDER_TARGET;
    if (&i == &g_black) {
        D3D12_RESOURCE_BARRIER t{};
        t.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        t.Transition = {i.res, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, static_cast<D3D12_RESOURCE_STATES>(st), D3D12_RESOURCE_STATE_RENDER_TARGET};
        const bool turn = st != D3D12_RESOURCE_STATE_RENDER_TARGET;
        if (turn) d3d::raw_barrier(cl, 1, &t);
        D3D12_CPU_DESCRIPTOR_HANDLE h{static_cast<SIZE_T>(i.view[0])};
        const float none[4] = {0, 0, 0, 0};
        d3d::raw_clear_rtv(cl, &h, none);
        std::swap(t.Transition.StateBefore, t.Transition.StateAfter);
        if (turn) d3d::raw_barrier(cl, 1, &t);
        g_black_ok.store(true, std::memory_order_release);
        return;
    }
    D3D12_RESOURCE_BARRIER b[2]{};
    for (auto& x : b) x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION, x.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b[0].Transition.pResource = i.res;
    b[0].Transition.StateBefore = static_cast<D3D12_RESOURCE_STATES>(st);
    b[0].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    b[1].Transition.pResource = i.stage;
    b[1].Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    b[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
    d3d::raw_barrier(cl, 2, b);
    D3D12_TEXTURE_COPY_LOCATION d{}, s{};
    d.pResource = i.stage, d.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    s.pResource = i.res, s.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    d3d::raw_copy_region(cl, &d, &s);
    if (g_dump_state.load(std::memory_order_acquire) == 2 && g_dump && g_dump_at.Footprint.Width == static_cast<UINT>(i.size)) {
        D3D12_TEXTURE_COPY_LOCATION f{};
        f.pResource = g_dump, f.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, f.PlacedFootprint = g_dump_at;
        d3d::raw_copy_region(cl, &f, &s);
        g_dump_state.store(3, std::memory_order_release);
    }
    for (auto& x : b) {
        const D3D12_RESOURCE_STATES t = x.Transition.StateBefore;
        x.Transition.StateBefore = x.Transition.StateAfter;
        x.Transition.StateAfter = t;
    }
    d3d::raw_barrier(cl, 2, b);
    g_shown.store(&i, std::memory_order_release);
    g_fresh.fetch_add(1, std::memory_order_acq_rel);
    g_copied.fetch_add(1, std::memory_order_relaxed);
}

void tap(ID3D12GraphicsCommandList* cl, unsigned n, const D3D12_CPU_DESCRIPTOR_HANDLE* rts, int, const D3D12_CPU_DESCRIPTOR_HANDLE*) {
    Image* now = n && rts ? of_view(rts[0].ptr) : nullptr;
    if (g_owed && g_owed != now) {
        if (g_owed_cl == cl) settle(cl, *g_owed);
        else g_missed.fetch_add(1, std::memory_order_relaxed);
        g_owed = nullptr;
    }
    if (now) g_owed = now, g_owed_cl = cl, g_bound.fetch_add(1, std::memory_order_relaxed);
}

bool make(Image& i, int size, bool stage) {
    if (!i.rt) {
        i.rt = scene_targets::image(i.name, size);
        i.size = size;
        if (!i.rt) return fail("the game made no image for it");
        char where[64] = "";
        i.res = static_cast<ID3D12Resource*>(const_cast<void*>(d3d::resource_in_object(i.rt, scene_targets::kObject, i.name, where, sizeof(where))));
        if (!i.res) return fail("its texture was not found");
        if (stage) {
            D3D12_RESOURCE_DESC d = i.res->GetDesc();
            if (d.Format != DXGI_FORMAT_R16G16B16A16_FLOAT || d.SampleDesc.Count != 1 || d.MipLevels != 1) return fail("its texture is not of the kind asked for");
            d.Flags = D3D12_RESOURCE_FLAG_NONE;
            ID3D12Device* dev = nullptr;
            if (FAILED(i.res->GetDevice(IID_PPV_ARGS(&dev))) || !dev) return fail("no device");
            D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
            const HRESULT hr = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&i.stage));
            dev->Release();
            if (FAILED(hr)) return fail("no room for its copy on the graphics card");
            i.stage->SetName(L"RDRVR scope stage");
        }
        d3d::watch_add(i.res);
    }
    if (!i.views.load(std::memory_order_relaxed)) {
        const int k = d3d::rtv_handles_of(i.res, i.view, 4);
        if (k > 0) i.views.store(k > 4 ? 4 : k, std::memory_order_release);
    }
    return true;
}

void set_tex(void* eff, int handle, void* tex) {
    if (!handle) return;
    void*& slot = *reinterpret_cast<void**>(at<char*>(eff, 0) - 8 + static_cast<ptrdiff_t>(handle) * 0x10);
    if (slot != tex || (tex && at<char>(tex, 0x2c) != 0)) {
        slot = tex;
        reinterpret_cast<VarDirty_t>(anchors::addr(Id::EffectVarDirty))(eff, handle - 1);
    }
    if (global<DWORD>(Id::RenderThreadId) == GetCurrentThreadId()) global<uint64_t>(Id::BindCache) = 0;
}

void* tex_of(void* eff, int handle) { return *reinterpret_cast<void**>(at<char*>(eff, 0) - 8 + static_cast<ptrdiff_t>(handle) * 0x10); }

void full_screen(void* postfx, void* dst, void* src, int technique, int var) {
    reinterpret_cast<PostPass_t>(anchors::addr(Id::PostDrawPass))(postfx, dst, src, static_cast<uint32_t>(technique), static_cast<uint32_t>(var), 0,
                                                                bits(-1.0f), bits(1.0f), bits(1.0f), bits(-1.0f), bits(0.0f), bits(0.0f), bits(1.0f), bits(1.0f));
}
}

void restart() { g_fresh.store(0, std::memory_order_release); }
bool ready() { return g_fresh.load(std::memory_order_acquire) >= 2; }
bool failed() {
    if (!g_failed.load(std::memory_order_relaxed) && !anchors::is_v40()) fail("only read in the game's v1.0.40");
    return g_failed.load(std::memory_order_relaxed) || scene_targets::refused();
}
void give_up(const char* why) { fail(why); }
void scene_drawn(int size) { g_pending = size; }

void in_post(void* postfx) {
    const int size = g_pending;
    g_pending = 0;
    if (size) g_asked.fetch_add(1, std::memory_order_relaxed);
    if (!size || !postfx || failed()) return;
    void* scene = scene_targets::scene(size);
    void* eff = at<void*>(postfx, kEffect);
    const int tone = at<int>(postfx, kToneMapping), var = at<int>(postfx, kFullResMap), lum = at<int>(postfx, kAdaptedLuminanceMap),
              bloom = at<int>(postfx, kRenderAnisoMap), copy = at<int>(postfx, kCopyRt);
    if (!scene || !eff || !at<void*>(postfx, kLuminance) || !tone || !var || !lum || !bloom || !copy) {
        fail("the game's tone mapping is not where it was read to be");
        return;
    }
    if (!g_hooked.exchange(true)) d3d::set_bind_tap(d3d::kBindTapScope, &tap);
    if (!make(g_black, 64, false)) return;
    void* const was_var = tex_of(eff, var);
    void* const was_lum = tex_of(eff, lum);
    void* const was_bloom = tex_of(eff, bloom);
    if (!g_black_ok.load(std::memory_order_acquire)) {
        full_screen(postfx, g_black.rt, scene, copy, var);
        set_tex(eff, var, was_var);
        return;
    }
    Image* pic = nullptr;
    for (Image& i : g_pics)
        if (i.size == size || !i.size) {
            pic = &i;
            break;
        }
    if (!pic) {
        fail("too many sizes tried in one session");
        return;
    }
    if (!make(*pic, size, true)) return;
    set_tex(eff, lum, at<void*>(postfx, kLuminance));
    set_tex(eff, bloom, g_black.rt);
    full_screen(postfx, pic->rt, scene, tone, var);
    set_tex(eff, lum, was_lum);
    set_tex(eff, bloom, was_bloom);
    set_tex(eff, var, was_var);
    g_toned.fetch_add(1, std::memory_order_relaxed);
}

ID3D12Resource* shown(uint32_t* size) {
    const Image* i = g_shown.load(std::memory_order_acquire);
    if (!i || !i->stage) return nullptr;
    *size = static_cast<uint32_t>(i->size);
    return i->stage;
}

std::string save(const std::string& path) {
    const Image* i = g_shown.load(std::memory_order_acquire);
    if (!i || !i->stage) return "ERROR no picture yet";
    ID3D12Device* dev = nullptr;
    if (FAILED(i->stage->GetDevice(IID_PPV_ARGS(&dev))) || !dev) return "ERROR no device";
    const D3D12_RESOURCE_DESC d = i->stage->GetDesc();
    UINT64 bytes = 0;
    dev->GetCopyableFootprints(&d, 0, 1, 0, &g_dump_at, nullptr, nullptr, &bytes);
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, bd.Width = bytes, bd.Height = 1, bd.DepthOrArraySize = 1, bd.MipLevels = 1;
    bd.SampleDesc.Count = 1, bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    g_dump = nullptr;
    const HRESULT hr = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&g_dump));
    dev->Release();
    if (FAILED(hr)) return "ERROR no readback buffer";
    g_dump_state.store(2, std::memory_order_release);
    for (int k = 0; k < 40 && g_dump_state.load(std::memory_order_acquire) != 3; ++k) Sleep(50);
    if (g_dump_state.exchange(0) != 3) return "ERROR no new picture came";
    Sleep(1000);
    const unsigned char* p = nullptr;
    if (FAILED(g_dump->Map(0, nullptr, reinterpret_cast<void**>(const_cast<unsigned char**>(&p))))) return "ERROR not readable";
    const int n = i->size;
    std::vector<unsigned char> out(static_cast<size_t>(n) * n * 4);
    double mean[3] = {};
    int odd = 0;
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            const auto* h = reinterpret_cast<const uint16_t*>(p + y * static_cast<size_t>(g_dump_at.Footprint.RowPitch) + x * 8);
            unsigned char* o = &out[(static_cast<size_t>(n - 1 - y) * n + x) * 4];
            for (int k = 0; k < 3; ++k) {
                const int e = h[k] >> 10 & 31, m = h[k] & 1023;
                float v = e == 31 ? 0.0f : e ? std::ldexp(1.0f + m / 1024.0f, e - 15) : std::ldexp(m / 1024.0f, -14);
                if (h[k] >> 15) v = 0.0f;
                if (e == 31) ++odd;
                mean[k] += v;
                o[2 - k] = static_cast<unsigned char>(v >= 1.0f ? 255 : v * 255.0f + 0.5f);
            }
            o[3] = 255;
        }
    g_dump->Unmap(0, nullptr);
    BITMAPFILEHEADER fh{0x4d42, static_cast<DWORD>(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) + out.size()), 0, 0, sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER)};
    BITMAPINFOHEADER ih{sizeof(BITMAPINFOHEADER), n, n, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "wb") || !f) return "ERROR the file cannot be written";
    std::fwrite(&fh, sizeof(fh), 1, f), std::fwrite(&ih, sizeof(ih), 1, f), std::fwrite(out.data(), 1, out.size(), f);
    std::fclose(f);
    char o[160];
    const double c = static_cast<double>(n) * n;
    std::snprintf(o, sizeof(o), "scope picture %d px saved, mean %.4f %.4f %.4f, not-a-number %d", n, mean[0] / c, mean[1] / c, mean[2] / c, odd);
    return o;
}

void text(char* out, size_t len) {
    std::snprintf(out, len, "lens picture: %llu asked, %d views, %llu bound, %llu toned, %llu copied, %llu missed, fresh %u, black %d, failed %d", static_cast<unsigned long long>(g_asked.load()),
                  g_black.views.load(), static_cast<unsigned long long>(g_bound.load()), static_cast<unsigned long long>(g_toned.load()),
                  static_cast<unsigned long long>(g_copied.load()), static_cast<unsigned long long>(g_missed.load()), g_fresh.load(), g_black_ok.load() ? 1 : 0,
                  failed() ? 1 : 0);
}

}
