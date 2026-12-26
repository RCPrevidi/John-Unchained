#include "core/locate.h"

#include <windows.h>

#include <cstring>

#include "core/anchors.h"
#include "core/config.h"
#include "core/log.h"

namespace rdrvr::locate {
namespace {

constexpr int kCount = static_cast<int>(What::Count);
struct Known {
    const char* name;
    uint32_t v40;
};
const Known kKnown[kCount] = {
    {"MoverUpdate", 0x554f60}, {"LadderNearest", 0x6190d0}, {"LadderNormal", 0x5695d0}, {"LadderSearch", 0x568b60},
    {"PostChain", 0x6793e0},   {"LadderLists", 0x568d21},   {"ColliderVel", 0x8db1c4},  {"MapSet", 0x604e50}, {"MapClear", 0x605250}, {"World", 0x2ab6020},
    {"RungSpacing", 0x22d1e90}, {"PhysLevel", 0x2ac3120},   {"PhysSim", 0x2ac3128},     {"ScriptUseContexts", 0x2ab57b8},
    {"MapMgr", 0x2c36648}, {"MapSel", 0x226e37c}, {"MapIcons", 0x2bf2520},
    {"CurveEval", 0x8c0790},
};
uint32_t g_rva[kCount] = {};

bool resolve_guarded(uint32_t* out) {
    __try {
        const auto* img = reinterpret_cast<const uint8_t*>(anchors::base());
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(img + reinterpret_cast<const IMAGE_DOS_HEADER*>(img)->e_lfanew);
        const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
        for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
            if (std::memcmp(s[i].Name, ".text", 6) != 0) continue;
            resolve(img, s[i].VirtualAddress, s[i].Misc.VirtualSize, nt->OptionalHeader.SizeOfImage, out);
            return true;
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}

void install() {
    const bool v40 = anchors::is_v40();
    if (v40)
        for (int i = 0; i < kCount; ++i) g_rva[i] = kKnown[i].v40;
    const bool test = v40 && config::get_bool("Debug", "LocateTest", false);
    if (v40 && !test) return;
    uint32_t got[kCount] = {};
    const double t0 = log::now_ms();
    const bool ran = resolve_guarded(got);
    int found = 0;
    for (int i = 0; i < kCount; ++i) {
        found += got[i] != 0;
        if (!got[i])
            log::warn("[locate] %s: not found in this build", kKnown[i].name);
        else
            log::info("[locate] %s: +%#x (v1.0.40 +%#x)%s", kKnown[i].name, got[i], kKnown[i].v40,
                      v40 && got[i] != kKnown[i].v40 ? " WRONG" : "");
    }
    log::info("[locate] %d of %d found by their bytes in %.0f ms%s", found, kCount, log::now_ms() - t0, ran ? "" : ", the search faulted");
    if (!v40 && ran)
        for (int i = 0; i < kCount; ++i) g_rva[i] = got[i];
}

uint32_t rva(What w) { return g_rva[static_cast<int>(w)]; }
uintptr_t addr(What w) { return rva(w) ? anchors::base() + rva(w) : 0; }
const char* name(What w) { return kKnown[static_cast<int>(w)].name; }

}
