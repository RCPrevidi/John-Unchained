#pragma once

#include <cstdint>

namespace rdrvr::traversal {

void install();
bool game_traversal_now(int* why = nullptr);
bool game_traversal_peek();

}
