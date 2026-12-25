// A tiny mark drawn by the game's own script code in the top left corner of the picture. It says which script tick
// drew the frame, so that the finished picture can be matched with the camera angles it was drawn with.
#pragma once

#include <stdint.h>

#include "gpu.hpp"

namespace gvr {

inline constexpr int kMarkBlocks = 4;  // 2 x 2 blocks of 4 x 4 pixels: one 8 x 8 GPU tile

struct MarkBlock {
    float x, y;           // centre, 0..1 of the screen
    float width, height;  // 0..1
    int red, green, blue;
};

void DescribeMark(uint32_t tick, uint32_t screenWidth, uint32_t screenHeight, MarkBlock (&out)[kMarkBlocks]);

// Byte offset of a pixel of block `block`, in a 32-bit display buffer. `inset` picks one of two pixels of it.
[[nodiscard]] uint32_t MarkOffset(int block, int inset, bool tiled, uint32_t pitch);
inline constexpr int kMarkInsets = 2;

// The tick modulo 8, or -1 when the pixels are not a mark.
[[nodiscard]] int ReadMark(const uint32_t (&pixels)[kMarkBlocks], gpu::ChannelOrder order);

// The full tick number: the newest one not after `newest` that ends in `low`.
[[nodiscard]] uint32_t FullTick(int low, uint32_t newest);

}  // namespace gvr
