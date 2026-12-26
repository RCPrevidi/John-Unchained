#pragma once
#include <cstdint>
#include <string>

struct ID3D12Resource;

namespace rdrvr::scope_picture {

void restart();
void scene_drawn(int size);
void in_post(void* postfx);
bool ready();
void give_up(const char* why);
bool failed();
ID3D12Resource* shown(uint32_t* size);
void text(char* out, size_t len);
std::string save(const std::string& path);

}
