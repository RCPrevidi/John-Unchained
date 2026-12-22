#include <windows.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

#include "core/locate.h"

using namespace rdrvr::locate;
namespace {
struct P { What w; uint32_t rva, site; int disp, end, n; const char *b, *m; };
const P kAll[] = {
#define LFUNC(name, rva, n, b, m) {What::name, rva, rva, 0, 0, n, b, m},
#define LREF(name, rva, site, disp, end, n, b, m) {What::name, rva, site, disp, end, n, b, m},
#include "core/locate_sig.inc"
};
constexpr int N = static_cast<int>(What::Count);
int bad = 0;
void check(bool ok, const char* what) { std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what); bad += !ok; }
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    std::ifstream in(argv[1], std::ios::binary);
    std::vector<char> f((std::istreambuf_iterator<char>(in)), {});
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(f.data() + reinterpret_cast<const IMAGE_DOS_HEADER*>(f.data())->e_lfanew);
    const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
    const uint32_t tr = s->VirtualAddress, ts = s->Misc.VirtualSize, is = nt->OptionalHeader.SizeOfImage;
    std::vector<uint8_t> img(tr + ts + 0x1000);
    std::memcpy(img.data() + tr, f.data() + s->PointerToRawData, ts);
    uint32_t want[N] = {}, out[N];
    for (const P& p : kAll) want[static_cast<int>(p.w)] = p.rva;
    LARGE_INTEGER a, b, q;
    QueryPerformanceFrequency(&q), QueryPerformanceCounter(&a);
    resolve(img.data(), tr, ts, is, out);
    QueryPerformanceCounter(&b);
    std::printf("search: %.1f ms\n", 1000.0 * (b.QuadPart - a.QuadPart) / q.QuadPart);
    check(!std::memcmp(out, want, sizeof(want)), "v1.0.40: every address right");

    std::vector<uint8_t> v = img;
    auto moved = [](uint32_t r) { return r > 0x2000000 ? r + 0xf080 : r > 0x700000 ? r + 0x560 : r - 0x390; };
    for (const P& p : kAll) std::memset(v.data() + p.site, 0xcc, p.n);
    for (const P& p : kAll) {
        const uint32_t at = moved(p.site);
        std::memcpy(v.data() + at, img.data() + p.site, p.n);
        for (int i = 0; i < p.n; ++i) if (!p.m[i]) v[at + i] = static_cast<uint8_t>(0x5a + i);
        if (p.end) {
            const int32_t d = static_cast<int32_t>(moved(p.rva)) - static_cast<int32_t>(at) - p.end;
            std::memcpy(v.data() + at + p.disp, &d, 4);
        }
    }
    resolve(v.data(), tr, ts, is, out);
    bool ok = true;
    for (int i = 0; i < N; ++i)
        if (out[i] != moved(want[i])) ok = false, std::printf("   %d: %#x, not %#x\n", i, out[i], moved(want[i]));
    check(ok, "a moved build: every address right");

    ok = true;
    for (const P& p : kAll) {
        if (p.end) continue;
        std::vector<uint8_t> w = v;
        int k = p.n - 1;
        while (!p.m[k]) --k;
        w[moved(p.site) + k] ^= 1;
        resolve(w.data(), tr, ts, is, out);
        for (int i = 0; i < N; ++i) ok &= out[i] == (i == static_cast<int>(p.w) ? 0u : moved(want[i]));
    }
    check(ok, "a function that differs in one byte: 0, the rest right");
    ok = true;
    for (const P& p : kAll) {
        if (!p.end) continue;
        std::vector<uint8_t> w = v;
        w[moved(p.site) + p.disp] += 8;
        resolve(w.data(), tr, ts, is, out);
        ok &= out[static_cast<int>(p.w)] == 0;
    }
    check(ok, "references that disagree: 0");
    std::vector<uint8_t> w = v;
    for (const P& p : kAll) if (p.w == What::MoverUpdate) std::memcpy(w.data() + moved(p.site) + 0x3000, v.data() + moved(p.site), p.n);
    resolve(w.data(), tr, ts, is, out);
    check(out[static_cast<int>(What::MoverUpdate)] == 0, "a function found twice: 0");
    std::vector<uint8_t> none(img.size(), 0xcc);
    resolve(none.data(), tr, ts, is, out);
    ok = true;
    for (uint32_t r : out) ok &= r == 0;
    check(ok, "none of the code: all 0");
    return bad != 0;
}
