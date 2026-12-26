#pragma once

#include <cstddef>
#include <cstdint>

namespace rdrvr::locate {

enum class What : int {
    MoverUpdate, LadderNearest, LadderNormal, LadderSearch, PostChain, LadderLists, ColliderVel, MapSet, MapClear,
    World, RungSpacing, PhysLevel, PhysSim, ScriptUseContexts, MapMgr, MapSel, MapIcons, CurveEval,
    Count
};

void install();
uint32_t rva(What w);
uintptr_t addr(What w);
const char* name(What w);

void resolve(const uint8_t* img, uint32_t text_rva, uint32_t text_size, uint32_t image_size, uint32_t* out);

}
