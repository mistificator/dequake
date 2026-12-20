#pragma once

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

namespace dequake::render {

// Камера в нативной правосторонней Z-up системе координат Quake II (+X восток, +Y север, +Z вверх)
class FlyCamera {
public:
    void SetPosition(const glm::vec3& pos) noexcept { position_ = pos; }
    void SetYawPitch(float yaw_deg, float pitch_deg) noexcept;
    void SetAspectRatio(float aspect) noexcept;

    void Rotate(float delta_yaw_deg, float delta_pitch_deg) noexcept;
    void Move(float forward_input, float right_input, float up_input, float dt_sec, bool boost) noexcept;
    void AdjustSpeed(float scroll_steps) noexcept;

    glm::vec3 Position() const noexcept { return position_; }
    glm::vec3 Forward() const noexcept;
    glm::vec3 Right() const noexcept;
    glm::vec3 Up() const noexcept;
    float MoveSpeed() const noexcept { return move_speed_; }

    glm::mat4 ViewMatrix() const noexcept;
    glm::mat4 ProjectionMatrix() const noexcept;
    glm::mat4 ViewProjectionMatrix() const noexcept { return ProjectionMatrix() * ViewMatrix(); }

private:
    glm::vec3 position_{ 0.0f, 0.0f, 64.0f };
    float yaw_deg_ = 0.0f;      // 0 = +X, 90 = +Y (совпадает с полем "angle" в Quake II)
    float pitch_deg_ = 0.0f;    // [-89, +89]
    float fov_y_deg_ = 75.0f;
    float aspect_ = 16.0f / 9.0f;
    float near_plane_ = 4.0f;
    float far_plane_ = 16384.0f;
    float move_speed_ = 420.0f; // Юнитов/сек (~скорость бега в Quake II — 300)
};

} // namespace dequake::render