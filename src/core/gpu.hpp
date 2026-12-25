// The few PS4 GPU structures the plugin builds: texture and sampler descriptors for the headset compositor, and the
// "this frame is done" packets. Bit layouts: shadPS4 src/video_core/amdgpu (resource.h, tiling.h, pm4_cmds.h) and
// gnmdriver.cpp (PatchFlipRequest); the descriptors match ALVR-PS4's, which its author ran on real consoles.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace gvr::gpu {

struct Texture {
    uint32_t word[8];
};
struct Sampler {
    uint32_t word[4];
};

// libSceVideoOut buffer attribute, 0x28 bytes.
struct BufferAttribute {
    uint32_t format;
    int32_t tiling;  // 0 tiled, 1 linear
    int32_t aspect;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t option;
    uint32_t reserved0;
    uint64_t reserved1;
};
static_assert(sizeof(BufferAttribute) == 0x28);

enum class ChannelOrder { Bgra, Rgba, Other };

// The order of the bytes in memory for a video-out pixel format.
[[nodiscard]] ChannelOrder OrderOf(uint32_t format);

// Describes one of the game's own display buffers as a texture. false = a format this plugin does not know.
[[nodiscard]] bool DescribeBuffer(const BufferAttribute& attribute, const void* address, Texture& out);

// Bilinear, black outside the picture.
[[nodiscard]] Sampler BlackBorder();

inline constexpr size_t kFlipPacketWords = 64;  // Gnm reserves this much at the end of a frame's last command buffer

struct FrameDone {
    uint64_t label = 0;       // the GPU writes `value` (64 bit) here once everything before it is finished
    uint64_t value = 0;
    uint64_t clearLabel = 0;  // optional: a video-out buffer label to set to 0 at the same moment
};

// Turns the "flip here" placeholder into "frame done", keeping the label write or interrupt the game asked for with
// it. false = the words are not a placeholder; nothing is changed then.
[[nodiscard]] bool ReplaceFlipPacket(uint32_t* words, const FrameDone& done);

// Fills a whole kFlipPacketWords command buffer that only reports "frame done".
void BuildFrameDone(uint32_t* words, const FrameDone& done);

}  // namespace gvr::gpu
