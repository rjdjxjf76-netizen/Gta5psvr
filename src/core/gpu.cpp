#include "gpu.hpp"

namespace gvr::gpu {

namespace {

constexpr uint32_t kFormatBgraSrgb = 0x80000000u;
constexpr uint32_t kFormatRgbaSrgb = 0x80002200u;
constexpr uint32_t kFormat10Bit = 0x88060000u;
constexpr uint32_t kFormat10BitSrgb = 0x88000000u;

// Type 3 packets: the count field is the number of words after the header, minus one.
constexpr uint32_t Header(uint32_t opcode, uint32_t words) { return 0xC0000000u | (words - 2) << 16 | opcode << 8; }
constexpr uint32_t kNop = 0x10;
constexpr uint32_t kWriteData = 0x37;
constexpr uint32_t kEventWriteEop = 0x47;

constexpr uint32_t kPlaceholder = 0xC03E1000u;
static_assert(kPlaceholder == Header(kNop, kFlipPacketWords));

// Second word of the placeholder
constexpr uint32_t kPrepareFlip = 0x68750777u;
constexpr uint32_t kPrepareFlipLabel = 0x68750778u;
constexpr uint32_t kPrepareFlipInterrupt = 0x68750780u;
constexpr uint32_t kPrepareFlipInterruptLabel = 0x68750781u;

constexpr uint32_t kWriteToMemory = 0x500u;
// Flush the colour and depth caches (event 0x14, index 5), then write back and invalidate L1 and L2.
constexpr uint32_t kEndOfPipeFlushAll = 0x14u | 0x500u | 0x3Bu << 12;
constexpr uint32_t kWrite64Bits = 2u << 29;

constexpr size_t kEopWords = 6;
constexpr size_t kWriteWords = 5;

uint32_t Low(uint64_t value) { return static_cast<uint32_t>(value); }
uint32_t High(uint64_t value) { return static_cast<uint32_t>(value >> 32); }

void WriteDone(uint32_t* words, size_t count, const FrameDone& done) {
    size_t used = 0;
    words[used++] = Header(kEventWriteEop, kEopWords);
    words[used++] = kEndOfPipeFlushAll;
    words[used++] = Low(done.label) & ~7u;
    words[used++] = (High(done.label) & 0xFFFFu) | kWrite64Bits;
    words[used++] = Low(done.value);
    words[used++] = High(done.value);
    if (done.clearLabel != 0) {
        words[used++] = Header(kWriteData, kWriteWords);
        words[used++] = kWriteToMemory;
        words[used++] = Low(done.clearLabel) & ~3u;
        words[used++] = High(done.clearLabel);
        words[used++] = 0;
    }
    words[used] = Header(kNop, static_cast<uint32_t>(count - used));
    for (size_t i = used + 1; i < count; ++i) words[i] = 0;
}

}  // namespace

ChannelOrder OrderOf(uint32_t format) {
    if (format == kFormatBgraSrgb) return ChannelOrder::Bgra;
    if (format == kFormatRgbaSrgb) return ChannelOrder::Rgba;
    return ChannelOrder::Other;
}

bool DescribeBuffer(const BufferAttribute& a, const void* address, Texture& out) {
    constexpr uint32_t kRed = 4, kGreen = 5, kBlue = 6, kOne = 1;
    const uint64_t base = reinterpret_cast<uint64_t>(address);
    if (address == nullptr || (base & 0xFF) != 0 || base >> 46 != 0) return false;
    if (a.width == 0 || a.width > 4096 || a.height == 0 || a.height > 4096 || a.pitch < a.width || a.pitch > 8192) {
        return false;
    }

    uint32_t data, number, swizzle;
    switch (a.format) {
        case kFormatBgraSrgb:
        case kFormatRgbaSrgb:
            data = 10;   // 8_8_8_8
            number = 9;  // sRGB
            swizzle = a.format == kFormatBgraSrgb ? kBlue | kGreen << 3 | kRed << 6 : kRed | kGreen << 3 | kBlue << 6;
            break;
        case kFormat10Bit:
        case kFormat10BitSrgb:
            data = 9;    // 2_10_10_10
            number = 0;  // no sRGB variant exists, so this one comes out too bright
            swizzle = kBlue | kGreen << 3 | kRed << 6;
            break;
        default:
            return false;
    }
    const uint32_t tiling = a.tiling == 0 ? 10 : 8;  // display 2D thin : display linear aligned
    constexpr uint32_t k2d = 9;

    out = {};
    out.word[0] = static_cast<uint32_t>(base >> 8);
    out.word[1] = (static_cast<uint32_t>(base >> 40) & 0x3F) | data << 20 | number << 26;
    out.word[2] = (a.width - 1) | (a.height - 1) << 14;
    out.word[3] = swizzle | kOne << 9 | tiling << 20 | k2d << 28;
    out.word[4] = (a.pitch - 1) << 13;
    return true;
}

Sampler BlackBorder() {
    constexpr uint32_t kBorder = 6, kBilinear = 1, kOpaqueBlack = 1;
    Sampler s = {};
    s.word[0] = kBorder | kBorder << 3 | kBorder << 6;
    s.word[2] = kBilinear << 20 | kBilinear << 22;
    s.word[3] = kOpaqueBlack << 30;
    return s;
}

void BuildFrameDone(uint32_t* words, const FrameDone& done) { WriteDone(words, kFlipPacketWords, done); }

bool ReplaceFlipPacket(uint32_t* words, const FrameDone& done) {
    if (words[0] != kPlaceholder) return false;
    const uint32_t kind = words[1];
    const uint32_t addressLow = words[2], addressHigh = words[3], value = words[4];
    const uint32_t event = words[5], cache = words[6];

    switch (kind) {
        case kPrepareFlip:
            WriteDone(words, kFlipPacketWords, done);
            return true;
        case kPrepareFlipLabel: {
            constexpr size_t at = kFlipPacketWords - kWriteWords;
            WriteDone(words, at, done);
            words[at] = Header(kWriteData, kWriteWords);
            words[at + 1] = kWriteToMemory;
            words[at + 2] = addressLow & ~3u;
            words[at + 3] = addressHigh;
            words[at + 4] = value;
            return true;
        }
        case kPrepareFlipInterrupt:
        case kPrepareFlipInterruptLabel: {
            constexpr size_t at = kFlipPacketWords - kEopWords;
            const bool label = kind == kPrepareFlipInterruptLabel;
            WriteDone(words, at, done);
            words[at] = Header(kEventWriteEop, kEopWords);
            words[at + 1] = (event & 0x3Fu) | 0x500u | (cache & 0x3Fu) << 12;
            words[at + 2] = label ? addressLow & ~3u : 0;
            words[at + 3] = label ? (addressHigh & 0xFFFFu) | 0x22000000u : 0x01000000u;
            words[at + 4] = label ? value : 0;
            words[at + 5] = 0;
            return true;
        }
        default:
            return false;
    }
}

}  // namespace gvr::gpu
