#pragma once

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

namespace dequake::render {

// Орбитальная камера в нативной Z-up системе Quake (+X фронт модели, +Z вверх)
class OrbitCamera {
public:
    void SetAspectRatio(float aspect) noexcept;
    void SetTarget(const glm::vec3& target) noexcept { target_ = target; }
    void SetDistance(float distance) noexcept;
    void SetYawPitch(float yaw_deg, float pitch_deg) noexcept;

    // Автоматически наводит камеру на границы модели в ракурсе 3/4 спереди (+X)
    void FrameBounds(const glm::vec3& bounds_min, const glm::vec3& bounds_max) noexcept;

    void Orbit(float delta_yaw_deg, float delta_pitch_deg) noexcept;
    void Pan(float delta_x_px, float delta_y_px, float viewport_height) noexcept;
    void Zoom(float scroll_steps) noexcept;

    glm::vec3 Target() const noexcept { return target_; }
    glm::vec3 Position() const noexcept;
    float Distance() const noexcept { return distance_; }
    float YawDeg() const noexcept { return yaw_deg_; }
    float PitchDeg() const noexcept { return pitch_deg_; }

    glm::mat4 ViewMatrix() const noexcept;
    glm::mat4 ProjectionMatrix() const noexcept;
    glm::mat4 ViewProjectionMatrix() const noexcept { return ProjectionMatrix() * ViewMatrix(); }

private:
    glm::vec3 target_{ 0.0f, 0.0f, 4.0f };
    float distance_ = 110.0f;
    float yaw_deg_ = -35.0f;   // 0 = строго перед лицом (+X), -35 = классический ракурс 3/4
    float pitch_deg_ = 16.0f;  // [-85, +85]
    float fov_y_deg_ = 45.0f;
    float aspect_ = 16.0f / 9.0f;
    float near_plane_ = 1.0f;
    float far_plane_ = 8192.0f;
};

} // namespace dequake::render