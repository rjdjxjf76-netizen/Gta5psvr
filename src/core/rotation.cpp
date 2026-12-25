#include "rotation.hpp"

namespace gvr {

namespace {

constexpr float kDegrees = 57.2957795f;

void SineCosine(float radians, float& sine, float& cosine) {
    long double s, c;
    __asm__("fsincos" : "=t"(c), "=u"(s) : "0"(static_cast<long double>(radians)));
    sine = static_cast<float>(s);
    cosine = static_cast<float>(c);
}

float ArcTangent2(float y, float x) {  // radians
    long double result;
    __asm__("fpatan" : "=t"(result) : "0"(static_cast<long double>(x)), "u"(static_cast<long double>(y)) : "st(1)");
    return static_cast<float>(result);
}

float SquareRoot(float value) {
    __asm__("sqrtss %0, %0" : "+x"(value));
    return value;
}

}  // namespace

float Tangent(float degrees) {
    float s, c;
    SineCosine(degrees / kDegrees, s, c);
    return s / c;
}

float ArcTangent(float value) { return ArcTangent2(value, 1.0f) * kDegrees; }

float Wrap(float degrees) {
    if (!(degrees > -100000.0f && degrees < 100000.0f)) return 0;  // also catches NaN
    while (degrees > 180.0f) degrees -= 360.0f;
    while (degrees < -180.0f) degrees += 360.0f;
    return degrees;
}

float Clamp(float value, float low, float high) { return value < low ? low : value > high ? high : value; }

Quat Multiply(const Quat& a, const Quat& b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

Quat Inverse(const Quat& q) { return {-q.x, -q.y, -q.z, q.w}; }

Quat FromAngles(const Angles& angles) {
    float sy, cy, sp, cp, sr, cr;
    SineCosine(angles.yaw / kDegrees / 2, sy, cy);
    SineCosine(angles.pitch / kDegrees / 2, sp, cp);
    SineCosine(-angles.roll / kDegrees / 2, sr, cr);  // about +Z, which points back at the viewer
    return Multiply(Multiply(Quat{0, sy, 0, cy}, Quat{sp, 0, 0, cp}), Quat{0, 0, sr, cr});
}

Angles ToAngles(const Quat& q) {
    const float up = Clamp(2 * (q.w * q.x - q.y * q.z), -1.0f, 1.0f);
    Angles angles;
    angles.pitch = ArcTangent2(up, SquareRoot(1 - up * up)) * kDegrees;
    angles.yaw = ArcTangent2(2 * (q.x * q.z + q.w * q.y), 1 - 2 * (q.x * q.x + q.y * q.y)) * kDegrees;
    angles.roll = -ArcTangent2(2 * (q.x * q.y + q.w * q.z), 1 - 2 * (q.x * q.x + q.z * q.z)) * kDegrees;
    return angles;
}

bool IsRotation(const Quat& q) {
    const float length = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
    return length > 0.8f && length < 1.2f;  // false for NaN too
}

}  // namespace gvr
