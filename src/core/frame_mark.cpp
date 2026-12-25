#include "frame_mark.hpp"

namespace gvr {

namespace {

constexpr uint32_t kPixels = 4;  // side of a block

// Every block repeats the number in a different way, so that no ordinary picture passes for a mark.
uint32_t CodeOf(uint32_t low, int block) {
    switch (block) {
        case 0: return low;
        case 1: return low ^ 7u;
        case 2: return low ^ 5u;
        default: return low ^ 2u;
    }
}

}  // namespace

void DescribeMark(uint32_t tick, uint32_t screenWidth, uint32_t screenHeight, MarkBlock (&out)[kMarkBlocks]) {
    const float w = static_cast<float>(screenWidth), h = static_cast<float>(screenHeight);
    for (int i = 0; i < kMarkBlocks; ++i) {
        const uint32_t code = CodeOf(tick & 7u, i);
        MarkBlock& b = out[i];
        b.width = kPixels / w;
        b.height = kPixels / h;
        b.x = (static_cast<float>(i % 2) + 0.5f) * b.width;
        b.y = (static_cast<float>(i / 2) + 0.5f) * b.height;
        b.red = (code & 1u) != 0 ? 255 : 0;
        b.green = (code & 2u) != 0 ? 255 : 0;
        b.blue = (code & 4u) != 0 ? 255 : 0;
    }
}

uint32_t MarkOffset(int block, int inset, bool tiled, uint32_t pitch) {
    const uint32_t x = static_cast<uint32_t>(block % 2) * kPixels + 1 + static_cast<uint32_t>(inset);
    const uint32_t y = static_cast<uint32_t>(block / 2) * kPixels + 1 + static_cast<uint32_t>(inset);
    if (!tiled) return (y * pitch + x) * 4;
    // 32-bit displayable micro tile: pixel bits x0 x1 y0 x2 y1 y2, and the first tile of a surface is at offset 0.
    const uint32_t index = (x & 3u) | (y & 1u) << 2 | (x >> 2 & 1u) << 3 | (y >> 1 & 1u) << 4 | (y >> 2 & 1u) << 5;
    return index * 4;
}

int ReadMark(const uint32_t (&pixels)[kMarkBlocks], gpu::ChannelOrder order) {
    if (order == gpu::ChannelOrder::Other) return -1;
    const int redShift = order == gpu::ChannelOrder::Bgra ? 16 : 0;
    const int blueShift = 16 - redShift;
    uint32_t codes[kMarkBlocks];
    for (int i = 0; i < kMarkBlocks; ++i) {
        const uint32_t channels[3] = {pixels[i] >> redShift & 0xFF, pixels[i] >> 8 & 0xFF, pixels[i] >> blueShift & 0xFF};
        codes[i] = 0;
        for (int c = 0; c < 3; ++c) {
            if (channels[c] > 170) codes[i] |= 1u << c;
            else if (channels[c] > 85) return -1;
        }
    }
    for (int i = 1; i < kMarkBlocks; ++i) {
        if (codes[i] != CodeOf(codes[0], i)) return -1;
    }
    return static_cast<int>(codes[0]);
}

uint32_t FullTick(int low, uint32_t newest) { return newest - ((newest - static_cast<uint32_t>(low)) & 7u); }

}  // namespace gvr
