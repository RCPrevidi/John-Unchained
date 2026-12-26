#include <cstdio>

#include "core/scene_targets.h"

using namespace rdrvr::scene_targets;
static int g_bad = 0;
#define CHECK(x) do { if (!(x)) { ++g_bad; std::printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)

int main() {
    unsigned char a[kObject], b[kObject], a0[kObject], b0[kObject];
    for (size_t i = 0; i < kObject; ++i) a[i] = static_cast<unsigned char>(i), b[i] = static_cast<unsigned char>(255 - i);
    a[kChanged] = b[kChanged] = 0;
    std::memcpy(a0, a, kObject), std::memcpy(b0, b, kObject);
    exchange(a, b);
    for (size_t i = 0; i < kObject; ++i) {
        if (i == kChanged) continue;
        const bool in = i >= kContents && i < kContentsEnd;
        CHECK(a[i] == (in ? b0[i] : a0[i]) && b[i] == (in ? a0[i] : b0[i]));
    }
    CHECK(a[kChanged] == 1 && b[kChanged] == 1);
    CHECK(kWidth >= kContents && kHeight + 2 <= kContentsEnd && kKind < kContents);
    a[kChanged] = b[kChanged] = 0;
    exchange(a, b);
    CHECK(a[kChanged] == 1 && b[kChanged] == 1);
    a[kChanged] = b[kChanged] = 0;
    CHECK(!std::memcmp(a, a0, kObject) && !std::memcmp(b, b0, kObject));
    exchange(a, a), exchange(a, nullptr), exchange(nullptr, a);
    CHECK(!std::memcmp(a, a0, kObject));

    unsigned char d[kRecord], want[kRecord] = {};
    want[0] = 1, want[8] = 1, want[0xc] = 1, want[0x10] = want[0x11] = 1, want[0x12] = 1, want[0x24] = 1, want[0x34] = 1, want[0x38] = 7;
    want[0x3c] = want[0x3d] = want[0x3e] = 1, want[0x40] = 1, want[0x65] = 1;
    const float one = 1.0f;
    std::memcpy(want + 0x5c, &one, 4), std::memcpy(want + 0x60, &one, 4);
    record(kRecipes[kScene], d);
    CHECK(!std::memcmp(d, want, kRecord));
    for (int i = 0; i < kCount; ++i) {
        CHECK(kRecipes[i].type == 2 || kRecipes[i].type == 3);
        CHECK((kRecipes[i].format == 0x0f) == (kRecipes[i].type == 2));
        CHECK(std::strcmp(kRecipes[i].name, kRecipes[i].mine) != 0);
        for (int k = 0; k < i; ++k) CHECK(std::strcmp(kRecipes[i].mine, kRecipes[k].mine) != 0 && std::strcmp(kRecipes[i].name, kRecipes[k].name) != 0);
    }
    std::printf("scene_targets: %s\n", g_bad ? "FAILED" : "all ok");
    return g_bad != 0;
}
