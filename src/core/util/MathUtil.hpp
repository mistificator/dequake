#pragma once

#include <algorithm>
#include <cmath>

namespace dequake::util {

inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kDegToRad = kPi / 180.0f;
inline constexpr float kRadToDeg = 180.0f / kPi;

inline float Length2D(float x, float y) noexcept {
    return std::hypot(x, y);
}

inline float Length3D(float x, float y, float z) noexcept {
    return std::sqrt(x * x + y * y + z * z);
}

inline float Dist2D(const float a[3], const float b[3]) noexcept {
    return std::hypot(a[0] - b[0], a[1] - b[1]);
}

inline float Dist3DSq(const float a[3], const float b[3]) noexcept {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

inline float Dist3D(const float a[3], const float b[3]) noexcept {
    return std::sqrt(Dist3DSq(a, b));
}

inline bool Normalize3D(float v[3], float eps = 1e-4f) noexcept {
    const float len = Length3D(v[0], v[1], v[2]);
    if (len <= eps) {
        return false;
    }
    const float inv = 1.0f / len;
    v[0] *= inv;
    v[1] *= inv;
    v[2] *= inv;
    return true;
}

inline float WrapAngle360(float deg) noexcept {
    float r = std::fmod(deg, 360.0f);
    if (r < 0.0f) {
        r += 360.0f;
    }
    return r;
}

inline float AngleDiffDeg(float from_deg, float to_deg) noexcept {
    float diff = WrapAngle360(to_deg) - WrapAngle360(from_deg);
    if (diff > 180.0f) {
        diff -= 360.0f;
    }
    if (diff < -180.0f) {
        diff += 360.0f;
    }
    return diff;
}

inline float StepAngleTowardsDeg(float cur_deg, float target_deg, float max_step_deg) noexcept {
    const float cur = WrapAngle360(cur_deg);
    const float target = WrapAngle360(target_deg);
    float diff = AngleDiffDeg(cur, target);
    if (max_step_deg > 0.0f) {
        diff = std::clamp(diff, -max_step_deg, max_step_deg);
    }
    return WrapAngle360(cur + diff);
}

inline float YawToPoint(const float from[3], const float to[3]) noexcept {
    return WrapAngle360(std::atan2(to[1] - from[1], to[0] - from[0]) * kRadToDeg);
}

// Горизонтальный базис в плоскости XY по углу yaw (forward и боковой перпендикуляр)
inline void YawToBasis2D(
    float yaw_deg,
    float& out_fwd_x,
    float& out_fwd_y,
    float& out_side_x,
    float& out_side_y) noexcept {
    const float rad = yaw_deg * kDegToRad;
    out_fwd_x = std::cos(rad);
    out_fwd_y = std::sin(rad);
    out_side_x = -out_fwd_y;
    out_side_y = out_fwd_x;
}

// Единичный вектор взгляда Quake II по углам (pitch_deg, yaw_deg)
inline void AnglesToForward(float pitch_deg, float yaw_deg, float out_fwd[3]) noexcept {
    const float pitch = pitch_deg * kDegToRad;
    const float yaw = yaw_deg * kDegToRad;
    const float cp = std::cos(pitch);
    out_fwd[0] = cp * std::cos(yaw);
    out_fwd[1] = cp * std::sin(yaw);
    out_fwd[2] = -std::sin(pitch);
}

} // namespace dequake::util