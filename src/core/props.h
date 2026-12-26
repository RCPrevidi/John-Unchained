#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "core/satchel_hang.h"

namespace rdrvr::props {

struct Vert {
    float p[3], n[3], uv[2];
};
struct Object {
    char name[24] = {};
    std::vector<Vert> v;
    std::vector<uint16_t> i;
};
struct Frame {
    char name[24] = {};
    float right[3] = {}, up[3] = {}, out[3] = {}, c[3] = {}, w = 0, h = 0;
};
struct Keys {
    char name[24] = {};
    std::vector<float> k;
};

void load();
bool loaded();
const std::vector<Object>& objects();
const satchel_hang::Shape& satchel_shape();
int object(const char* name);
const Frame* frame(const char* name);
const Keys* keys(const char* name);
int atlas_side();
int atlas_mips();
const std::vector<uint8_t>& atlas();
void drop_atlas();

struct MapPicture {
    int w = 0, h = 0, mips = 0, icon = 0, icon_mips = 0;
    std::vector<uint8_t> bytes;
    size_t icons_at = 0;
};
const MapPicture* map_picture();
void drop_map_picture();

constexpr int kMaxItems = 24, kMaxDecals = 96, kSources = 2;
enum Source { kSatchel = 0, kMap = 1 };
struct Item {
    int object = -1;
    float pose[12] = {};
};
struct Decal {
    enum Kind { kPage, kDisc, kIcon, kRadar, kBrassDisc, kBrassQuad } kind = kPage;
    float pose[12] = {};
    float win[4] = {};
    float turn = 0;
};
struct Draw {
    Item item[kMaxItems];
    int n = 0;
    Decal decal[kMaxDecals];
    int nd = 0;
    float c[3] = {}, r = 0;
    double ms = 0;
    uint64_t frame = 0;
    void add(int object, const float* pose);
    void add(const Decal& d);
};
void submit(Source s, const Draw* d);
bool drawing();
bool get(Source s, uint64_t frame, Draw* out);

}
