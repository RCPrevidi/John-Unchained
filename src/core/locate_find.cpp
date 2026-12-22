#include "core/locate.h"

#include <cstring>

namespace rdrvr::locate {
namespace {

struct Func {
    What what;
    uint32_t rva;
    int n;
    const char *b, *m;
};
struct Ref {
    What what;
    uint32_t rva, site;
    int disp, end, n;
    const char *b, *m;
};
const Func kFuncs[] = {
#define LFUNC(name, rva, n, b, m) {What::name, rva, n, b, m},
#define LREF(name, rva, site, disp, end, n, b, m)
#include "core/locate_sig.inc"
#undef LFUNC
#undef LREF
};
const Ref kRefs[] = {
#define LFUNC(name, rva, n, b, m)
#define LREF(name, rva, site, disp, end, n, b, m) {What::name, rva, site, disp, end, n, b, m},
#include "core/locate_sig.inc"
#undef LFUNC
#undef LREF
};

constexpr uint32_t kCodeWindow = 0x8000, kDataWindow = 0x40000;

uint32_t only_match(const uint8_t* img, uint32_t lo, uint32_t hi, uint32_t near, const char* b, const char* m, int n) {
    const uint32_t from = near > lo + kCodeWindow ? near - kCodeWindow : lo;
    const uint32_t len = static_cast<uint32_t>(n);
    if (hi < lo + len) return 0;
    const uint32_t to = near + kCodeWindow < hi - len ? near + kCodeWindow : hi - len;
    uint32_t hit = 0;
    for (uint32_t at = from; at <= to; ++at) {
        const uint8_t* s = img + at;
        int i = 0;
        while (i < n && (!m[i] || s[i] == static_cast<uint8_t>(b[i]))) ++i;
        if (i < n) continue;
        if (hit) return 0;
        hit = at;
    }
    return hit;
}

}

void resolve(const uint8_t* img, uint32_t text_rva, uint32_t text_size, uint32_t image_size, uint32_t* out) {
    const uint32_t lo = text_rva, hi = text_rva + text_size;
    std::memset(out, 0, sizeof(uint32_t) * static_cast<size_t>(What::Count));
    for (const Func& f : kFuncs) out[static_cast<int>(f.what)] = only_match(img, lo, hi, f.rva, f.b, f.m, f.n);
    int votes[static_cast<int>(What::Count)] = {};
    bool split[static_cast<int>(What::Count)] = {};
    for (const Ref& r : kRefs) {
        const uint32_t s = only_match(img, lo, hi, r.site, r.b, r.m, r.n);
        if (!s) continue;
        int32_t d = 0;
        std::memcpy(&d, img + s + r.disp, sizeof(d));
        const int64_t to = static_cast<int64_t>(s) + r.end + d, off = to - static_cast<int64_t>(r.rva);
        const int w = static_cast<int>(r.what);
        if (to <= 0 || to >= image_size || off > kDataWindow || off < -static_cast<int64_t>(kDataWindow) ||
            (out[w] && out[w] != static_cast<uint32_t>(to))) {
            split[w] = true;
            continue;
        }
        out[w] = static_cast<uint32_t>(to);
        ++votes[w];
    }
    for (const Ref& r : kRefs) {
        const int w = static_cast<int>(r.what);
        if (split[w] || votes[w] < 2) out[w] = 0;
    }
}

}
