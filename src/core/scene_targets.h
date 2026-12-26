#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rdrvr::scene_targets {

constexpr size_t kObject = 0xd0, kChanged = 0x2c, kKind = 0x30, kContents = 0x68, kContentsEnd = 0xb4, kWidth = 0xb0, kHeight = 0xb2;
constexpr size_t kRecord = 0x68;

inline void exchange(unsigned char* a, unsigned char* b) {
    if (!a || !b || a == b) return;
    unsigned char t[kContentsEnd - kContents];
    std::memcpy(t, a + kContents, sizeof(t));
    std::memcpy(a + kContents, b + kContents, sizeof(t));
    std::memcpy(b + kContents, t, sizeof(t));
    a[kChanged] = b[kChanged] = 1;
}

struct Recipe {
    const char* name;
    const char* mine;
    int type;
    uint32_t format;
    uint8_t b00, b08, b12;
    uint16_t w10, w34;
    uint32_t d3c;
    uint8_t b40, b64, b65, b66;
    float f5c;
};
enum Which { kCollectorDepth, kCollector, kDepthResolve, kRefraction, kLight, kTree, kGrassColour, kGrassLight, kScene, kVelocity, kReactivity, kCount };
inline constexpr Recipe kRecipes[kCount] = {
    {"Shadow Collector Depth Buffer", "RDRVR scope Collector Depth", 2, 0x0f, 0, 1, 1, 0x101, 1, 0x10101, 1, 0, 1, 0, 0},
    {"Shadow Collector", "RDRVR scope Collector", 3, 2, 0, 1, 0, 0x101, 1, 0x10101, 1, 0, 1, 0, 0},
    {"Depth Resolve", "RDRVR scope Depth Resolve", 2, 0x0f, 0, 0, 0, 1, 1, 0x10101, 1, 0, 1, 0, 0},
    {"Refraction RT", "RDRVR scope Refraction", 3, 0x18, 0, 1, 0, 0x101, 0, 0x10100, 1, 0, 1, 0, 0},
    {"Light Buffer", "RDRVR scope Light", 3, 2, 0, 1, 1, 0x101, 0x101, 0x10101, 1, 0x9f, 1, 0, 0},
    {"Tree FS Colour Diffuse", "RDRVR scope Tree", 3, 2, 0, 1, 0, 0x101, 1, 0x10101, 1, 0, 1, 0, 0},
    {"Grass FS Colour", "RDRVR scope Grass Colour", 3, 0x18, 0, 1, 0, 0x101, 1, 0x10101, 1, 0, 1, 0, 0},
    {"Grass FS Light Multiply", "RDRVR scope Grass Light", 3, 0x18, 0, 1, 0, 0x101, 1, 0x10101, 1, 0, 1, 0, 0},
    {"FullScreenCopy", "RDRVR scope Scene", 3, 7, 1, 1, 1, 0x101, 1, 0x10101, 1, 0, 1, 0, 1.0f},
    {"Velocity RT", "RDRVR scope Velocity", 3, 9, 0, 1, 0, 0x101, 1, 0x10001, 0, 0, 1, 1, 0},
    {"Reactivity RT", "RDRVR scope Reactivity", 3, 0x0d, 0, 1, 0, 0x101, 1, 0x10001, 0, 0, 1, 1, 0},
};
inline void record(const Recipe& r, unsigned char (&d)[kRecord]) {
    std::memset(d, 0, sizeof(d));
    const uint32_t one = 1;
    const uint64_t one8 = 1;
    const float clear = 1.0f;
    d[0x00] = r.b00, d[0x08] = r.b08, d[0x12] = r.b12, d[0x40] = r.b40, d[0x64] = r.b64, d[0x65] = r.b65, d[0x66] = r.b66;
    std::memcpy(d + 0x0c, &one, 4);
    std::memcpy(d + 0x10, &r.w10, 2);
    std::memcpy(d + 0x24, &one8, 8);
    std::memcpy(d + 0x34, &r.w34, 2);
    std::memcpy(d + 0x38, &r.format, 4);
    std::memcpy(d + 0x3c, &r.d3c, 4);
    d[0x40] = r.b40;
    std::memcpy(d + 0x5c, &r.f5c, 4);
    std::memcpy(d + 0x60, &clear, 4);
}

bool begin(void* renderer, int size);
void end(void* renderer);
const char* why();
bool refused();
void* scene(int size);
void* image(const char* name, int size);
uintptr_t original(uintptr_t rt);

}
