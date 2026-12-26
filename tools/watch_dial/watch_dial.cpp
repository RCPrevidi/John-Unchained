#define NOMINMAX
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>

#include <zstd.h>

#include <cfenv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#pragma comment(lib, "bcrypt.lib")

namespace {

using Bytes = std::vector<uint8_t>;

[[noreturn]] void fail(const char* what) {
    std::fprintf(stderr, "rdrvr_watch_dial: %s\n", what);
    std::exit(1);
}

bool read_file(const std::wstring& path, Bytes* out, uint64_t off = 0, uint64_t len = ~0ull) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    _fseeki64(f, 0, SEEK_END);
    const uint64_t size = static_cast<uint64_t>(_ftelli64(f));
    if (off > size) {
        std::fclose(f);
        return false;
    }
    if (len == ~0ull || off + len > size) len = size - off;
    out->resize(static_cast<size_t>(len));
    _fseeki64(f, static_cast<long long>(off), SEEK_SET);
    const size_t got = len ? std::fread(out->data(), 1, static_cast<size_t>(len), f) : 0;
    std::fclose(f);
    return got == len;
}

uint32_t be32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
uint32_t le32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
uint16_t le16(const uint8_t* p) { uint16_t v; std::memcpy(&v, p, 2); return v; }

struct Aes {
    BCRYPT_ALG_HANDLE alg = nullptr;
    Aes() {
        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0) != 0) fail("no AES provider");
        BCryptSetProperty(alg, BCRYPT_CHAINING_MODE, reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_ECB)),
                          sizeof(BCRYPT_CHAIN_MODE_ECB), 0);
    }
    ~Aes() { BCryptCloseAlgorithmProvider(alg, 0); }
    bool dec16(const uint8_t key[32], uint8_t* buf, size_t n) const {
        BCRYPT_KEY_HANDLE k = nullptr;
        if (BCryptGenerateSymmetricKey(alg, &k, nullptr, 0, const_cast<PUCHAR>(key), 32, 0) != 0) return false;
        ULONG got = 0;
        bool ok = true;
        for (int r = 0; r < 16 && ok; ++r) ok = BCryptDecrypt(k, buf, ULONG(n), nullptr, nullptr, 0, buf, ULONG(n), &got, 0) == 0;
        BCryptDestroyKey(k);
        return ok;
    }
};

bool find_key(const Aes& aes, const Bytes& exe, const uint8_t first[16], uint8_t key[32]) {
    auto test = [&](size_t off) {
        if (off + 32 > exe.size()) return false;
        uint8_t b[16];
        std::memcpy(b, first, 16);
        if (!aes.dec16(&exe[off], b, 16)) return false;
        if (be32(b) == 0 && be32(b + 4) == 0 && be32(b + 8) == 0x80000001u) {
            std::memcpy(key, &exe[off], 32);
            return true;
        }
        return false;
    };
    if (test(0x2293500)) return true;
    if (exe.size() < 0x400) return false;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exe.data());
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(exe.data() + dos->e_lfanew);
    const auto* sec = IMAGE_FIRST_SECTION(nt);
    for (int s = 0; s < nt->FileHeader.NumberOfSections; ++s) {
        if (std::strncmp(reinterpret_cast<const char*>(sec[s].Name), ".data", 8) != 0) continue;
        const size_t lo = sec[s].PointerToRawData, hi = std::min<size_t>(exe.size(), lo + sec[s].SizeOfRawData);
        for (size_t off = lo; off + 32 <= hi; off += 4) {
            bool seen[256] = {};
            int distinct = 0;
            for (int i = 0; i < 32; ++i)
                if (!seen[exe[off + i]]) seen[exe[off + i]] = true, ++distinct;
            if (distinct >= 24 && test(off)) return true;
        }
    }
    return false;
}

uint32_t joaat(const std::string& s) {
    uint32_t h = 0;
    for (char c : s) {
        h += static_cast<uint8_t>(c >= 'A' && c <= 'Z' ? c + 32 : c);
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    return h + (h << 15);
}

bool archive_file(const Aes& aes, const Bytes& exe, const std::wstring& rpf, const std::string& want, Bytes* out) {
    Bytes h;
    if (!read_file(rpf, &h, 0, 16) || h.size() < 16) return false;
    const uint32_t n = be32(&h[4]);
    const uint64_t names_at = uint64_t(be32(&h[8])) * 8;
    const size_t toc_len = (size_t(n) * 20 + 15) / 16 * 16;
    Bytes toc, names;
    if (!read_file(rpf, &toc, 16, toc_len) || toc.size() != toc_len) return false;
    uint8_t key[32];
    if (!find_key(aes, exe, toc.data(), key)) fail("the archive key was not found in RDR.exe");
    if (!aes.dec16(key, toc.data(), toc.size())) return false;
    if (!read_file(rpf, &names, names_at, 4u << 20)) return false;
    names.resize(names.size() / 16 * 16);
    if (!aes.dec16(key, names.data(), names.size())) return false;
    SecureZeroMemory(key, sizeof key);
    std::map<uint32_t, std::string> nm;
    for (size_t i = 0; i < names.size();) {
        size_t e = i;
        while (e < names.size() && names[e] >= 0x20 && names[e] <= 0x7e) ++e;
        if (e > i && e < names.size() && names[e] == 0) {
            std::string s(names.begin() + i, names.begin() + e);
            nm[joaat(s)] = s;
        }
        i = e + 1;
    }
    struct E { uint32_t h, a, b, c; };
    std::vector<E> ent(n);
    for (uint32_t i = 0; i < n; ++i) {
        const uint8_t* p = &toc[size_t(i) * 20];
        ent[i] = {be32(p), be32(p + 4), be32(p + 8), be32(p + 12)};
    }
    if (!n || ent[0].h || ent[0].a || ent[0].b != 0x80000001u) return false;
    bool found = false;
    std::vector<std::pair<uint32_t, std::string>> stack{{0u, std::string()}};
    while (!stack.empty() && !found) {
        auto [i, prefix] = stack.back();
        stack.pop_back();
        const E& e = ent[i];
        auto it = nm.find(e.h);
        const std::string name = it != nm.end() ? it->second : std::string();
        if (e.b & 0x80000000u) {
            const uint32_t first = e.b & 0x7fffffff;
            for (uint32_t j = first; j < first + e.c && j < n; ++j) stack.push_back({j, i ? prefix + name + "/" : std::string()});
        } else {
            const std::string path = prefix + name;
            if (path.size() >= want.size() && path.compare(path.size() - want.size(), want.size(), want) == 0) {
                const uint64_t off = (e.c & 0x80000000u) ? uint64_t(e.b & 0x7fffff00u) * 8 : uint64_t(e.b & 0x7fffffff) * 8;
                if (!read_file(rpf, out, off, e.a & 0x7fffffff)) return false;
                found = true;
            }
        }
    }
    return found;
}

struct Tex {
    int w = 0, h = 0;
    Bytes rgba;
};

void dxt5(const uint8_t* d, int w, int h, Bytes* out) {
    std::vector<double> img(size_t(w) * h * 4, 0.0);
    size_t o = 0;
    auto c565 = [](uint32_t v, double* c) {
        c[0] = double(((v >> 11) & 31) * 255) / 31;
        c[1] = double(((v >> 5) & 63) * 255) / 63;
        c[2] = double((v & 31) * 255) / 31;
    };
    for (int by = 0; by < h / 4; ++by)
        for (int bx = 0; bx < w / 4; ++bx) {
            const int a0 = d[o], a1 = d[o + 1];
            uint64_t abits = 0;
            for (int k = 0; k < 6; ++k) abits |= uint64_t(d[o + 2 + k]) << (8 * k);
            double ap[8] = {double(a0), double(a1)};
            if (a0 > a1) {
                for (int k = 1; k <= 6; ++k) ap[1 + k] = double(a0 * (7 - k) + a1 * k) / 7;
            } else {
                for (int k = 1; k <= 4; ++k) ap[1 + k] = double(a0 * (5 - k) + a1 * k) / 5;
                ap[6] = 0.0;
                ap[7] = 255.0;
            }
            o += 8;
            const uint32_t c0 = le16(d + o), c1 = le16(d + o + 2), bits = le32(d + o + 4);
            o += 8;
            double p[4][3];
            c565(c0, p[0]);
            c565(c1, p[1]);
            for (int k = 0; k < 3; ++k) {
                p[2][k] = (2 * p[0][k] + p[1][k]) / 3;
                p[3][k] = (p[0][k] + 2 * p[1][k]) / 3;
            }
            for (int i = 0; i < 16; ++i) {
                const int y = by * 4 + i / 4, x = bx * 4 + i % 4;
                double* px = &img[(size_t(y) * w + x) * 4];
                const double* c = p[(bits >> (2 * i)) & 3];
                px[0] = c[0], px[1] = c[1], px[2] = c[2];
                px[3] = ap[(abits >> (3 * i)) & 7];
            }
        }
    out->resize(img.size());
    for (size_t i = 0; i < img.size(); ++i) (*out)[i] = static_cast<uint8_t>(img[i]);
}

bool textures(const Bytes& rsc, std::map<std::string, Tex>* out) {
    if (rsc.size() < 16 || std::memcmp(rsc.data(), "RSC\x05", 4) != 0) fail("pause_main.wsf is not an RSC05 resource");
    const uint32_t fl = le32(&rsc[8]);
    const size_t vs = size_t(fl & 0x7ff) << (((fl >> 11) & 0xf) + 8);
    const size_t ps = size_t((fl >> 15) & 0x7ff) << (((fl >> 26) & 0xf) + 8);
    if (le32(&rsc[12]) != 0xFD2FB528u) fail("pause_main.wsf is not zstd-compressed (unknown format)");
    Bytes d(vs + ps);
    ZSTD_DStream* zs = ZSTD_createDStream();
    ZSTD_inBuffer in{&rsc[12], rsc.size() - 12, 0};
    ZSTD_outBuffer ob{d.data(), d.size(), 0};
    while (in.pos < in.size && ob.pos < ob.size) {
        const size_t r = ZSTD_decompressStream(zs, &ob, &in);
        if (ZSTD_isError(r)) fail("zstd: the resource does not unpack");
        if (r == 0) break;
    }
    ZSTD_freeDStream(zs);
    d.resize(ob.pos);
    auto ptr = [&](size_t o) -> size_t {
        const uint32_t v = le32(&d[o]);
        return v >> 28 == 5 ? (v & 0x0fffffff) : v >> 28 == 6 ? vs + (v & 0x0fffffff) : 0;
    };
    for (size_t i = 0x24; i + 4 <= d.size(); ++i) {
        if (std::memcmp(&d[i], "DXT5", 4) != 0) continue;
        const size_t rec = i - 0x24;
        if (rec % 4 || rec + 0x50 > d.size() || le32(&d[rec + 0x18]) >> 28 != 5) continue;
        const size_t np = ptr(rec + 0x18);
        if (!np || np >= d.size()) continue;
        std::string name;
        for (size_t k = np; k < d.size() && d[k]; ++k) name += char(d[k]);
        if (name.size() < 4 || name.compare(name.size() - 4, 4, ".dds") != 0) continue;
        Tex t;
        t.w = le16(&d[rec + 0x20]);
        t.h = le16(&d[rec + 0x22]);
        const size_t data = ptr(rec + 0x4c);
        if (!data || data + size_t(t.w) * t.h > d.size()) continue;
        dxt5(&d[data], t.w, t.h, &t.rgba);
        (*out)[name] = std::move(t);
    }
    return true;
}

constexpr double kDialCx = 515.6, kDialCy = 659.6, kDialR = 302.0;

Bytes dial_disc(const Tex& t, int side) {
    std::fesetround(FE_TONEAREST);
    Bytes out(size_t(side) * side * 4);
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x) {
            const double sx = kDialCx + ((x + 0.5) / side - 0.5) * 2 * kDialR - 0.5;
            const double sy = kDialCy + ((y + 0.5) / side - 0.5) * 2 * kDialR - 0.5;
            const int x0 = int(std::floor(sx)), y0 = int(std::floor(sy));
            const double fx = sx - x0, fy = sy - y0;
            double acc[3] = {0.0, 0.0, 0.0};
            const double wys[2] = {1 - fy, fy}, wxs[2] = {1 - fx, fx};
            for (int dy = 0; dy < 2; ++dy)
                for (int dx = 0; dx < 2; ++dx) {
                    const int xi = std::min(std::max(x0 + dx, 0), t.w - 1), yi = std::min(std::max(y0 + dy, 0), t.h - 1);
                    const uint8_t* p = &t.rgba[(size_t(yi) * t.w + xi) * 4];
                    const double a = p[3] / 255.0;
                    for (int k = 0; k < 3; ++k) acc[k] += (p[k] * a + 255 * (1 - a)) * wxs[dx] * wys[dy];
                }
            uint8_t* o = &out[(size_t(y) * side + x) * 4];
            for (int k = 0; k < 3; ++k) o[k] = uint8_t(std::min(255.0, std::max(0.0, std::nearbyint(acc[k]))));
            o[3] = 255;
        }
    return out;
}

void put(Bytes& b, const void* p, size_t n) { b.insert(b.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n); }

#include "map_file.h"

}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: rdrvr_watch_dial.exe <game folder> [out file]\n");
        return 2;
    }
    const std::wstring game = argv[1];
    const std::wstring outp = argc > 2 ? argv[2] : game + L"\\RDRVR_watch.bin";
    Bytes exe;
    if (!read_file(game + L"\\RDR.exe", &exe)) fail("RDR.exe not found in that folder");
    Aes aes;
    if (const char* bad = make_map(aes, exe, game, argc > 3 ? std::wstring(argv[3]) : game + L"\\RDRVR_map.bin"))
        std::fprintf(stderr, "rdrvr_watch_dial: no map for the map board: %s\n", bad);
    Bytes rsc;
    if (!archive_file(aes, exe, game + L"\\update\\game\\flash.rpf", "efigs/pause_main.wsf", &rsc) &&
        !archive_file(aes, exe, game + L"\\game\\flash.rpf", "efigs/pause_main.wsf", &rsc))
        fail("flash/efigs/pause_main.wsf not found in game\\flash.rpf");
    std::map<std::string, Tex> tex;
    textures(rsc, &tex);
    for (auto it = tex.begin(); it != tex.end();) {
        const size_t s = it->first.find_last_of("/\\:");
        if (s != std::string::npos) {
            tex[it->first.substr(s + 1)] = std::move(it->second);
            it = tex.erase(it);
        } else {
            ++it;
        }
    }
    if (!tex.count("pause_main_0036.dds"))
        for (const auto& [k, t] : tex) std::fprintf(stderr, "  texture in the file: %s %dx%d\n", k.c_str(), t.w, t.h);
    const Tex* dial = tex.count("pause_main_0036.dds") ? &tex["pause_main_0036.dds"] : nullptr;
    const Tex* hour = tex.count("pause_main_0042.dds") ? &tex["pause_main_0042.dds"] : nullptr;
    const Tex* minute = tex.count("pause_main_0038.dds") ? &tex["pause_main_0038.dds"] : nullptr;
    if (!dial || dial->w != 1024 || dial->h != 1024) fail("the dial texture (pause_main_0036, 1024x1024) was not found");
    if (!hour || hour->w != 216 || hour->h != 40) fail("the hour hand (pause_main_0042, 216x40) was not found");
    if (!minute || minute->w != 312 || minute->h != 40) fail("the minute hand (pause_main_0038, 312x40) was not found");
    constexpr int kSide = 448;
    Bytes f;
    put(f, "RDRW", 4);
    const uint32_t ver = 1, count = 3;
    const float r = float(kDialR);
    put(f, &ver, 4), put(f, &r, 4), put(f, &count, 4);
    struct Img { int w, h; float px, py; const Bytes* p; };
    const Bytes disc = dial_disc(*dial, kSide);
    const Img imgs[3] = {{kSide, kSide, kSide / 2.0f, kSide / 2.0f, &disc},
                         {216, 40, 157.0f, 18.0f, &hour->rgba},
                         {312, 40, 252.5f, 18.5f, &minute->rgba}};
    for (const Img& im : imgs) {
        const uint16_t w = uint16_t(im.w), h = uint16_t(im.h);
        put(f, &w, 2), put(f, &h, 2), put(f, &im.px, 4), put(f, &im.py, 4);
        put(f, im.p->data(), im.p->size());
    }
    FILE* o = _wfopen(outp.c_str(), L"wb");
    if (!o || std::fwrite(f.data(), 1, f.size(), o) != f.size()) fail("cannot write the output file");
    std::fclose(o);
    std::wprintf(L"wrote %ls (%zu bytes): the dial %dx%d and both hands, from this game's own files\n", outp.c_str(), f.size(),
                 kSide, kSide);
    return 0;
}
