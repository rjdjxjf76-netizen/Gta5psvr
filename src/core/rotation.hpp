// Angles and quaternions, with no dependency on a maths library (a missing import would stop the plugin loading).
//
// Head space: PSVR tracker space. Right-handed, +X right, +Y up, looking along -Z. Yaw is counter-clockwise seen from
// above, pitch is up, both in degrees.
// GTA V camera angles (rotation order 2, degrees): yaw is counter-clockwise from north, pitch is up, roll leans the
// top of the picture to the right. With "forward" mapped to -Z, yaw and pitch mean the same in both.
#pragma once

namespace gvr {

struct Angles {
    float yaw = 0;
    float pitch = 0;
    float roll = 0;
};

struct Quat {
    float x = 0, y = 0, z = 0, w = 1;
};

[[nodiscard]] float Tangent(float degrees);
[[nodiscard]] float ArcTangent(float value);  // degrees

// To the range -180..180.
[[nodiscard]] float Wrap(float degrees);
[[nodiscard]] float Clamp(float value, float low, float high);

[[nodiscard]] Quat Multiply(const Quat& a, const Quat& b);
[[nodiscard]] Quat Inverse(const Quat& q);
[[nodiscard]] Quat FromAngles(const Angles& angles);
[[nodiscard]] Angles ToAngles(const Quat& q);

// Finite and close to unit length.
[[nodiscard]] bool IsRotation(const Quat& q);

}  // namespace gvr
