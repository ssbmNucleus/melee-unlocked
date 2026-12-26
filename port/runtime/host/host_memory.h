// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>


namespace host {

extern uint8_t* ram;             // guest RAM (MEM1)
extern uint32_t ram_size;        // its size in bytes: 24 MB, the console's, unless a build gives the game more
extern uint8_t* aram;            // 16 MB audio RAM (host side)

// ---- guest memory (host side, big-endian) ----
uint32_t rd32(uint32_t addr);
uint16_t rd16(uint32_t addr);
uint8_t rd8(uint32_t addr);
void wr32(uint32_t addr, uint32_t v);
void wr16(uint32_t addr, uint16_t v);
void wr8(uint32_t addr, uint8_t v);
uint8_t* ptr(uint32_t addr, uint32_t bytes = 1); // checks the complete RAM span
// The same lookup without dying: nullptr when the span is not the game's memory. The source port
// also has the game's own image, whose statics the console build kept in RAM; its physical form
// (address & 0x3FFFFFFF) is 0x10000000 + offset for an image at 0x50000000.
uint8_t* try_ptr(uint32_t addr, uint32_t bytes = 1);
extern uint8_t* game_image;       // native game image
extern uint32_t game_image_size;
void mark_ram_write(uint32_t addr, uint32_t bytes); // direct HLE/DMA write invalidation for renderer snapshots
std::string cstr(uint32_t addr, size_t max = 256);

}  // namespace host
