#pragma once

constexpr int kTile = 596, kMapW = 12 * kTile, kMapH = 5208, kMapMips = 5, kIconSide = 1024, kIconMips = 5;

struct Rpf {
    std::wstring path;
    std::map<uint32_t, std::pair<uint64_t, uint32_t>> at;
    bool open(const Aes& aes, const Bytes& exe, const std::wstring& p) {
        path = p;
        Bytes h, toc;
        if (!read_file(p, &h, 0, 16) || h.size() < 16 || std::memcmp(h.data(), "RPF6", 4) != 0) return false;
        const uint32_t n = be32(&h[4]);
        if (!n || n > 1000000) return false;
        const size_t len = (size_t(n) * 20 + 15) / 16 * 16;
        if (!read_file(p, &toc, 16, len) || toc.size() != len) return false;
        uint8_t key[32];
        if (!find_key(aes, exe, toc.data(), key)) return false;
        const bool ok = aes.dec16(key, toc.data(), toc.size());
        SecureZeroMemory(key, sizeof key);
        if (!ok) return false;
        for (uint32_t i = 1; i < n; ++i) {
            const uint8_t* e = &toc[size_t(i) * 20];
            const uint32_t b = be32(e + 8), c = be32(e + 12);
            if (b & 0x80000000u) continue;
            at[be32(e)] = {(c & 0x80000000u) ? uint64_t(b & 0x7fffff00u) * 8 : uint64_t(b & 0x7fffffff) * 8, be32(e + 4) & 0x7fffffff};
        }
        return true;
    }
    bool read(const std::string& name, Bytes* out) const {
        const auto it = at.find(joaat(name));
        return it != at.end() && read_file(path, out, it->second.first, it->second.second) && out->size() == it->second.second;
    }
};

inline bool blocks(const Bytes& rsc, const char* fourcc, const char* name, int w, int h, int skip, int mips, Bytes* out) {
    if (rsc.size() < 16 || std::memcmp(rsc.data(), "RSC\x05", 4) != 0 || le32(&rsc[12]) != 0xFD2FB528u) return false;
    const uint32_t fl = le32(&rsc[8]);
    const size_t vs = size_t(fl & 0x7ff) << (((fl >> 11) & 0xf) + 8), ps = size_t((fl >> 15) & 0x7ff) << (((fl >> 26) & 0xf) + 8);
    Bytes d(vs + ps);
    ZSTD_DStream* zs = ZSTD_createDStream();
    ZSTD_inBuffer in{&rsc[12], rsc.size() - 12, 0};
    ZSTD_outBuffer ob{d.data(), d.size(), 0};
    bool ok = true;
    while (ok && in.pos < in.size && ob.pos < ob.size) {
        const size_t r = ZSTD_decompressStream(zs, &ob, &in);
        ok = !ZSTD_isError(r);
        if (r == 0) break;
    }
    ZSTD_freeDStream(zs);
    d.resize(ob.pos);
    const size_t unit = fourcc[3] == '1' ? 8 : 16;
    for (size_t rec = 0; ok && rec + 0x50 <= std::min(vs, d.size()); rec += 4) {
        if (std::memcmp(&d[rec + 0x24], fourcc, 4) != 0 || le16(&d[rec + 0x20]) != w || le16(&d[rec + 0x22]) != h) continue;
        if (name) {
            const size_t np = le32(&d[rec + 0x18]) & 0x0fffffff, len = std::strlen(name) + 1;
            if (np + len > d.size() || std::memcmp(&d[np], name, len) != 0) continue;
        }
        const uint32_t v = le32(&d[rec + 0x4c]);
        size_t from = v >> 28 == 5 ? (v & 0x0fffffff) : v >> 28 == 6 ? vs + (v & 0x0fffffff) : d.size(), n = 0;
        for (int m = 0; m < skip + mips; ++m) {
            const size_t b = size_t(std::max(1, ((w >> m) + 3) / 4)) * std::max(1, ((h >> m) + 3) / 4) * unit;
            (m < skip ? from : n) += b;
        }
        if (from + n > d.size()) return false;
        out->assign(d.begin() + from, d.begin() + from + n);
        return true;
    }
    return false;
}

inline void bc1_out(const uint8_t* b, uint8_t px[16][3]) {
    const uint32_t c[2] = {le16(b), le16(b + 2)}, bits = le32(b + 4);
    int p[4][3];
    for (int k = 0; k < 2; ++k) {
        p[k][0] = int((c[k] >> 11 & 31) * 255 / 31);
        p[k][1] = int((c[k] >> 5 & 63) * 255 / 63);
        p[k][2] = int((c[k] & 31) * 255 / 31);
    }
    for (int k = 0; k < 3; ++k) {
        p[2][k] = c[0] > c[1] ? (2 * p[0][k] + p[1][k]) / 3 : (p[0][k] + p[1][k]) / 2;
        p[3][k] = c[0] > c[1] ? (p[0][k] + 2 * p[1][k]) / 3 : 0;
    }
    for (int i = 0; i < 16; ++i)
        for (int k = 0; k < 3; ++k) px[i][k] = uint8_t(p[bits >> (2 * i) & 3][k]);
}
inline void bc1_in(const uint8_t px[16][3], uint8_t* b) {
    auto lum = [](const uint8_t* p) { return p[0] * 2 + p[1] * 5 + p[2]; };
    int lo = 0, hi = 0;
    for (int i = 1; i < 16; ++i) {
        if (lum(px[i]) < lum(px[lo])) lo = i;
        if (lum(px[i]) > lum(px[hi])) hi = i;
    }
    auto pack = [](const uint8_t* p) { return uint16_t(((p[0] * 31 + 127) / 255) << 11 | ((p[1] * 63 + 127) / 255) << 5 | ((p[2] * 31 + 127) / 255)); };
    uint16_t c0 = pack(px[hi]), c1 = pack(px[lo]);
    uint32_t bits = 0;
    if (c0 < c1) std::swap(c0, c1), std::swap(lo, hi);
    if (c0 != c1) {
        double ax[3], len = 0;
        for (int k = 0; k < 3; ++k) ax[k] = double(px[lo][k]) - px[hi][k], len += ax[k] * ax[k];
        for (int i = 0; i < 16; ++i) {
            double t = 0;
            for (int k = 0; k < 3; ++k) t += (double(px[i][k]) - px[hi][k]) * ax[k];
            static const uint32_t code[4] = {0, 2, 3, 1};
            bits |= code[len > 0 ? std::min(3, std::max(0, int(t / len * 3 + 0.5))) : 0] << (2 * i);
        }
    }
    std::memcpy(b, &c0, 2);
    std::memcpy(b + 2, &c1, 2);
    std::memcpy(b + 4, &bits, 4);
}

inline const char* make_map(const Aes& aes, const Bytes& exe, const std::wstring& game, const std::wstring& outp) {
    Rpf from[2];
    const bool have[2] = {from[0].open(aes, exe, game + L"\\update\\game\\mapres.rpf"), from[1].open(aes, exe, game + L"\\game\\mapres.rpf")};
    if (!have[0] && !have[1]) return "mapres.rpf was not read";
    constexpr int kB = kTile / 4, kRowB = kMapW / 4;
    Bytes top(size_t(kRowB) * (kMapH / 4) * 8), icons, f;
    for (int n = 0; n < 108; ++n) {
        Bytes t;
        bool got = false;
        for (int k = 0; k < 2 && !got; ++k) {
            Bytes r;
            got = have[k] && from[k].read("streaming_worldmap_" + std::to_string(n + 1) + ".wtd", &r) && blocks(r, "DXT1", nullptr, kTile, kTile, 0, 1, &t);
        }
        if (!got) return "a piece of the map was not found";
        for (int y = 0; y < kB; ++y) {
            const int row = n / 12 * kB + y;
            if (row < kMapH / 4) std::memcpy(&top[(size_t(row) * kRowB + size_t(n % 12) * kB) * 8], &t[size_t(y) * kB * 8], size_t(kB) * 8);
        }
    }
    bool got = false;
    for (int k = 0; k < 2 && !got; ++k) {
        Bytes r;
        got = have[k] && from[k].read("mapblips.wtd", &r) && blocks(r, "DXT5", "allblips.dds", 2048, 2048, 1, kIconMips, &icons);
    }
    if (!got) return "the map's icons were not found";
    const uint32_t h[6] = {1, uint32_t(kMapW), uint32_t(kMapH), uint32_t(kMapMips), uint32_t(kIconSide), uint32_t(kIconMips)};
    put(f, "JUMP", 4);
    put(f, h, sizeof h);
    put(f, top.data(), top.size());
    int w = kMapW, ht = kMapH;
    Bytes px(size_t(w) * ht * 3);
    for (int by = 0; by < ht / 4; ++by)
        for (int bx = 0; bx < w / 4; ++bx) {
            uint8_t b[16][3];
            bc1_out(&top[(size_t(by) * kRowB + bx) * 8], b);
            for (int i = 0; i < 16; ++i) std::memcpy(&px[(size_t(by * 4 + i / 4) * w + bx * 4 + i % 4) * 3], b[i], 3);
        }
    for (int m = 1; m < kMapMips; ++m) {
        const int w2 = w / 2, h2 = ht / 2;
        Bytes q(size_t(w2) * h2 * 3);
        for (int y = 0; y < h2; ++y)
            for (int x = 0; x < w2; ++x)
                for (int k = 0; k < 3; ++k) {
                    const uint8_t* p = &px[(size_t(y * 2) * w + x * 2) * 3 + k];
                    q[(size_t(y) * w2 + x) * 3 + k] = uint8_t((p[0] + p[3] + p[size_t(w) * 3] + p[size_t(w) * 3 + 3] + 2) / 4);
                }
        px.swap(q);
        w = w2, ht = h2;
        for (int by = 0; by < (ht + 3) / 4; ++by)
            for (int bx = 0; bx < (w + 3) / 4; ++bx) {
                uint8_t b[16][3], o[8];
                for (int i = 0; i < 16; ++i)
                    std::memcpy(b[i], &px[(size_t(std::min(ht - 1, by * 4 + i / 4)) * w + std::min(w - 1, bx * 4 + i % 4)) * 3], 3);
                bc1_in(b, o);
                put(f, o, 8);
            }
    }
    put(f, icons.data(), icons.size());
    FILE* o = _wfopen(outp.c_str(), L"wb");
    if (!o) return "the file cannot be written";
    const bool ok = std::fwrite(f.data(), 1, f.size(), o) == f.size();
    if (std::fclose(o) != 0 || !ok) return "the file cannot be written";
    std::wprintf(L"wrote %ls (%zu bytes): the map %dx%d and its icons, from this game's own files\n", outp.c_str(), f.size(), kMapW, kMapH);
    return nullptr;
}
