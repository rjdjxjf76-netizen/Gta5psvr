// The arithmetic behind the headset picture, checked without a console.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <vector>

#include "flip_queue.hpp"
#include "frame_mark.hpp"
#include "gpu.hpp"
#include "head_look.hpp"
#include "rotation.hpp"

namespace {

int g_failures = 0;

#define CHECK(condition)                                                    \
    do {                                                                    \
        if (!(condition)) {                                                 \
            printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #condition);   \
            ++g_failures;                                                   \
        }                                                                   \
    } while (0)

bool Near(float a, float b, float tolerance = 0.01f) { return fabsf(a - b) <= tolerance; }

void TestRotation() {
    using namespace gvr;
    CHECK(Near(Tangent(45), 1));
    CHECK(Near(ArcTangent(1), 45));
    CHECK(Near(Wrap(190), -170));
    CHECK(Near(Wrap(-900), 180) || Near(Wrap(-900), -180));
    CHECK(Wrap(NAN) == 0);
    for (float yaw = -170; yaw <= 170; yaw += 34) {
        for (float pitch = -80; pitch <= 80; pitch += 20) {
            for (float roll = -60; roll <= 60; roll += 30) {
                const Angles back = ToAngles(FromAngles({yaw, pitch, roll}));
                CHECK(Near(back.yaw, yaw, 0.05f) && Near(back.pitch, pitch, 0.05f) && Near(back.roll, roll, 0.05f));
            }
        }
    }
    // Looking 90 degrees left from -Z is -X; looking up is +Y.
    const auto forward = [](const Quat& q) {
        const Quat f = Multiply(Multiply(q, Quat{0, 0, -1, 0}), Inverse(q));
        return f;
    };
    const Quat left = forward(FromAngles({90, 0, 0}));
    CHECK(Near(left.x, -1) && Near(left.y, 0) && Near(left.z, 0));
    const Quat up = forward(FromAngles({0, 90, 0}));
    CHECK(Near(up.y, 1));
    // Roll leans the top of the picture to the right (+X).
    const Quat q = FromAngles({0, 0, 90});
    const Quat top = Multiply(Multiply(q, Quat{0, 1, 0, 0}), Inverse(q));
    CHECK(Near(top.x, 1));
    CHECK(IsRotation(FromAngles({12, 34, 56})));
    CHECK(!IsRotation(Quat{0, 0, 0, 0}));
    CHECK(!IsRotation(Quat{NAN, 0, 0, 1}));
}

// Walks type 3 packets and applies the memory writes, as the GPU would. Returns false on a malformed stream.
bool RunPackets(const uint32_t* words, size_t count, std::vector<std::pair<uint64_t, uint64_t>>& writes, int& interrupts) {
    size_t at = 0;
    while (at < count) {
        const uint32_t header = words[at];
        if (header >> 30 != 3) return false;
        const size_t length = (header >> 16 & 0x3FFF) + 2;
        if (at + length > count) return false;
        const uint32_t opcode = header >> 8 & 0xFF;
        const uint32_t* w = words + at;
        if (opcode == 0x47) {
            const uint64_t address = w[2] | static_cast<uint64_t>(w[3] & 0xFFFF) << 32;
            const uint32_t select = w[3] >> 29;
            if (select == 1) writes.push_back({address, w[4]});
            if (select == 2) writes.push_back({address, w[4] | static_cast<uint64_t>(w[5]) << 32});
            if ((w[3] >> 24 & 3) != 0) ++interrupts;
        } else if (opcode == 0x37) {
            writes.push_back({w[2] | static_cast<uint64_t>(w[3]) << 32, w[4]});
        } else if (opcode != 0x10) {
            return false;
        }
        at += length;
    }
    return at == count;
}

void TestPackets() {
    using namespace gvr::gpu;
    const FrameDone done = {0x880001000, 0x100000005ull, 0};
    const FrameDone clearing = {0x880001000, 7, 0x990000010};
    for (const uint32_t kind : {0x68750777u, 0x68750778u, 0x68750780u, 0x68750781u}) {
        for (const FrameDone& what : {done, clearing}) {
            uint32_t words[kFlipPacketWords + 2] = {};
            words[kFlipPacketWords] = 0xAAAAAAAA;
            words[0] = 0xC03E1000u;
            words[1] = kind;
            words[2] = 0x12345678;
            words[3] = 0x8;
            words[4] = 99;
            words[5] = 0x2F;
            words[6] = 0x3B;
            CHECK(ReplaceFlipPacket(words, what));
            CHECK(words[kFlipPacketWords] == 0xAAAAAAAA);
            std::vector<std::pair<uint64_t, uint64_t>> writes;
            int interrupts = 0;
            CHECK(RunPackets(words, kFlipPacketWords, writes, interrupts));
            const bool label = kind == 0x68750778u || kind == 0x68750781u;
            const bool interrupt = kind == 0x68750780u || kind == 0x68750781u;
            CHECK(writes.size() == 1u + (what.clearLabel != 0) + label);
            CHECK(!writes.empty() && writes[0].first == what.label && writes[0].second == what.value);
            if (what.clearLabel != 0) CHECK(writes[1].first == what.clearLabel && writes[1].second == 0);
            if (label) CHECK(writes.back().first == 0x812345678ull && writes.back().second == 99);
            CHECK(interrupts == (interrupt ? 1 : 0));
        }
    }
    uint32_t other[kFlipPacketWords] = {0xC03E1000u, 0x68750776u};
    CHECK(!ReplaceFlipPacket(other, done));  // already used by the driver
    other[0] = 0;
    CHECK(!ReplaceFlipPacket(other, done));

    uint32_t alone[kFlipPacketWords];
    BuildFrameDone(alone, clearing);
    std::vector<std::pair<uint64_t, uint64_t>> writes;
    int interrupts = 0;
    CHECK(RunPackets(alone, kFlipPacketWords, writes, interrupts) && writes.size() == 2);
}

void TestTexture() {
    using namespace gvr::gpu;
    BufferAttribute a = {};
    a.format = 0x80000000u;
    a.tiling = 1;
    a.width = 1920;
    a.height = 1080;
    a.pitch = 1920;
    Texture t;
    void* const address = reinterpret_cast<void*>(0x1234567800ull);
    CHECK(DescribeBuffer(a, address, t));
    // The same words ALVR-PS4 builds for a linear BGRA image.
    CHECK(t.word[0] == 0x12345678u);
    CHECK(t.word[1] == (10u << 20 | 9u << 26));
    CHECK(t.word[2] == (1919u | 1079u << 14));
    CHECK(t.word[3] == (6u | 5u << 3 | 4u << 6 | 1u << 9 | 8u << 20 | 9u << 28));
    CHECK(t.word[4] == 1919u << 13);
    CHECK(t.word[5] == 0 && t.word[6] == 0 && t.word[7] == 0);
    a.tiling = 0;
    CHECK(DescribeBuffer(a, address, t) && (t.word[3] >> 20 & 0x1F) == 10);
    a.format = 0x80002200u;
    CHECK(DescribeBuffer(a, address, t) && (t.word[3] & 0x1FF) == (4u | 5u << 3 | 6u << 6));
    a.format = 0x12345678u;
    CHECK(!DescribeBuffer(a, address, t));
    a.format = 0x80000000u;
    CHECK(!DescribeBuffer(a, nullptr, t));
    CHECK(!DescribeBuffer(a, reinterpret_cast<void*>(0x1234567801ull), t));
    a.pitch = 100;
    CHECK(!DescribeBuffer(a, address, t));
}

void TestMark() {
    using namespace gvr;
    for (const bool tiled : {true, false}) {
        for (const auto order : {gpu::ChannelOrder::Bgra, gpu::ChannelOrder::Rgba}) {
            for (uint32_t tick = 1000; tick < 1008; ++tick) {
                std::vector<uint32_t> screen(1920 * 16, 0xFF404040u);
                MarkBlock blocks[kMarkBlocks];
                DescribeMark(tick, 1920, 1080, blocks);
                for (const MarkBlock& b : blocks) {
                    for (int y = 0; y < 16; ++y) {
                        for (int x = 0; x < 32; ++x) {
                            const float u = (x + 0.5f) / 1920, v = (y + 0.5f) / 1080;
                            if (fabsf(u - b.x) > b.width / 2 || fabsf(v - b.y) > b.height / 2) continue;
                            const uint32_t red = static_cast<uint32_t>(b.red), blue = static_cast<uint32_t>(b.blue);
                            const uint32_t colour = 0xFF000000u | static_cast<uint32_t>(b.green) << 8 |
                                                    (order == gpu::ChannelOrder::Bgra ? red << 16 | blue : blue << 16 | red);
                            size_t at = static_cast<size_t>(y) * 1920 + static_cast<size_t>(x);
                            if (tiled) {
                                if (x > 7 || y > 7) continue;
                                const size_t bits[] = {size_t(x) & 1, size_t(x) >> 1 & 1, size_t(y) & 1,
                                                       size_t(x) >> 2 & 1, size_t(y) >> 1 & 1, size_t(y) >> 2 & 1};
                                at = 0;
                                for (int i = 0; i < 6; ++i) at |= bits[i] << i;
                            }
                            screen[at] = colour;
                        }
                    }
                }
                for (int inset = 0; inset < kMarkInsets; ++inset) {
                    uint32_t pixels[kMarkBlocks];
                    for (int i = 0; i < kMarkBlocks; ++i) pixels[i] = screen[MarkOffset(i, inset, tiled, 1920) / 4];
                    CHECK(ReadMark(pixels, order) == static_cast<int>(tick & 7));
                }
            }
        }
    }
    const uint32_t black[kMarkBlocks] = {}, white[kMarkBlocks] = {~0u, ~0u, ~0u, ~0u};
    CHECK(ReadMark(black, gpu::ChannelOrder::Bgra) == -1);
    CHECK(ReadMark(white, gpu::ChannelOrder::Bgra) == -1);
    CHECK(FullTick(5, 21) == 21);
    CHECK(FullTick(4, 21) == 20);
    CHECK(FullTick(6, 21) == 14);
}

void TestFlips() {
    using namespace gvr;
    FlipQueue queue;
    FlipStatus before = {};
    before.count = 50;
    before.argument = 7;
    before.pending = 2;
    queue.Clear();
    CHECK(queue.status().argument == -1 && queue.status().pending == 0);
    CHECK(queue.Push(GameFlip{}, 1));
    queue.ContinueFrom(before);
    CHECK(queue.status().count == 50 && queue.status().argument == 7 && queue.status().pending == 1);
    queue.Clear();
    queue.ContinueFrom(before);
    CHECK(queue.status().count == 50 && queue.status().pending == 0);
    CHECK(queue.Front() == nullptr && queue.DueUs(1) == 0);
    for (int i = 0; i < 16; ++i) {
        GameFlip flip;
        flip.number = static_cast<uint64_t>(i);
        flip.argument = 100 + i;
        flip.buffer = i % 3;
        flip.onGpu = true;
        CHECK(queue.Push(flip, 1));
    }
    CHECK(queue.Full() && !queue.Push(GameFlip{}, 1));
    CHECK(queue.status().pending == 16 && queue.status().gpuPending == 16);
    queue.Complete(1'000'000, 5);
    CHECK(queue.status().argument == 100 && queue.status().count == 51 && queue.status().pending == 15);
    CHECK(queue.Front() != nullptr && queue.Front()->argument == 101);
    CHECK(queue.DueUs(1) > 1'032'000 && queue.DueUs(1) < 1'033'400);
    CHECK(queue.DueUs(0) > 1'015'000 && queue.DueUs(0) < 1'016'700);
    for (int i = 0; i < 40; ++i) queue.Complete(2'000'000, 6);
    CHECK(queue.status().pending == 0 && queue.status().argument == 115 && queue.status().currentBuffer == 0);
}

// How the pretend game reacts to being told where to look.
struct PretendGame {
    bool obeysFunctions = true;
    bool invertedLook = false;
    float yaw = 40, pitch = 0, ped = 10;

    void Frame(const gvr::Steering& s, float stickX, float stickY) {
        if (s.look && obeysFunctions) {
            yaw = gvr::Wrap(ped + s.relativeHeading);
            pitch = s.relativePitch;
        }
        yaw = gvr::Wrap(yaw - stickX * 5);
        pitch = gvr::Clamp(pitch + (invertedLook ? stickY : -stickY) * 4, -80, 80);
        ped = gvr::Wrap(ped + gvr::Wrap(yaw - ped) * 0.3f);
    }
};

void TestLook(bool obeys, bool inverted) {
    using namespace gvr;
    PretendGame game;
    game.obeysFunctions = obeys;
    game.invertedLook = inverted;
    HeadLook look;
    float worstView = 0, worstPose = 0;
    for (int i = 0; i < 900; ++i) {
        const float seconds = static_cast<float>(i) / 30;
        const Angles head = {30 * sinf(seconds) + 5, 20 * sinf(seconds * 0.7f), 10 * sinf(seconds * 1.3f)};
        ScriptView view;
        view.playing = true;
        view.camera = {game.yaw, game.pitch, 0};
        view.fieldOfView = 50;
        view.pedHeading = game.ped;
        view.head = {true, 1000 + static_cast<uint64_t>(i), FromAngles(head)};
        view.seconds = 1.0f / 30;
        view.turn = i > 600 && i < 660 ? 1.0f : 0.0f;
        const Steering s = look.Tick(view);
        CHECK(s.look && s.tick == static_cast<uint32_t>(i + 1));
        game.Frame(s, s.stickX, s.stickY);

        FrameCamera shown;
        if (i < 2) continue;
        CHECK(look.Find(s.tick - 1, shown) && shown.look && shown.measured);
        CHECK(Near(shown.tangent, 0.4663f, 0.001f));
        if (i < 300) continue;  // time to learn
        if (!obeys && i > 600 && i < 690) continue;  // a full-speed turn outruns the game's own stick speed
        const Angles picture = ToAngles(shown.rotation);
        worstView = fmaxf(worstView, fabsf(Wrap(picture.yaw - head.yaw)));
        worstView = fmaxf(worstView, fabsf(picture.pitch - head.pitch));
        worstPose = fmaxf(worstPose, fabsf(picture.roll));
    }
    CHECK(look.usesStick() == !obeys);
    if (worstView > (obeys ? 3.0f : 12.0f)) printf("  view error %.1f (obeys %d inverted %d)\n", worstView, obeys, inverted);
    CHECK(worstView <= (obeys ? 3.0f : 12.0f));
    CHECK(worstPose < 0.1f);  // the game camera did not roll, so neither may the picture
}

void TestVehicle() {
    using namespace gvr;
    HeadLook look;
    Angles camera = {40, 0, 0};
    ScriptView view;
    view.playing = true;
    view.fieldOfView = 50;
    view.seconds = 1.0f / 30;
    const Angles head = {25, 0, 0};  // the player faces a bit to the left of the camera
    view.head = {true, 1, FromAngles(head)};
    for (int i = 0; i < 5; ++i) {
        view.camera = camera;
        (void)look.Tick(view);
    }
    // Gets into a car that points east and climbs: straight ahead becomes the car's front.
    view.inVehicle = true;
    view.vehicle = {-90, 15, 0};
    Steering s;
    for (int i = 0; i < 5; ++i) {
        view.camera = camera;
        s = look.Tick(view);
        camera = ToAngles(Multiply(FromAngles(view.vehicle), FromAngles({s.relativeHeading, s.relativePitch, 0})));
    }
    CHECK(Near(s.relativeHeading, 0, 0.1f) && Near(s.relativePitch, 0, 0.1f));
    FrameCamera shown;
    CHECK(look.Find(s.tick - 1, shown) && shown.measured);
    const Angles picture = ToAngles(shown.rotation);
    CHECK(Near(picture.yaw, 25, 0.2f) && Near(picture.pitch, 0, 0.2f) && Near(picture.roll, 0, 0.2f));

    // Losing the head pose or the player camera stops the steering, and old frames stay known.
    view.head.valid = false;
    s = look.Tick(view);
    CHECK(!s.look && look.Find(s.tick, shown) && !shown.look);
    CHECK(look.Find(s.tick - 2, shown) && shown.look);
    CHECK(!look.Find(s.tick + 1, shown) && !look.Find(0, shown));
}

}  // namespace

int main() {
    TestRotation();
    TestPackets();
    TestTexture();
    TestMark();
    TestFlips();
    TestLook(true, false);
    TestLook(false, false);
    TestLook(false, true);
    TestVehicle();
    if (g_failures == 0) printf("picture_tests: all passed\n");
    return g_failures == 0 ? 0 : 1;
}
