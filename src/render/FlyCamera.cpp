#include "FlyCamera.hpp"

#include <algorithm>
#include <cmath>

#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/trigonometric.hpp>

namespace dequake::render {

void FlyCamera::SetYawPitch(float yaw_deg, float pitch_deg) noexcept {
    yaw_deg_ = std::fmod(yaw_deg, 360.0f);
    pitch_deg_ = std::clamp(pitch_deg, -89.0f, 89.0f);
}

void FlyCamera::SetAspectRatio(float aspect) noexcept {
    if (aspect > 0.01f) {
        aspect_ = aspect;
    }
}

void FlyCamera::Rotate(float delta_yaw_deg, float delta_pitch_deg) noexcept {
    SetYawPitch(yaw_deg_ + delta_yaw_deg, pitch_deg_ + delta_pitch_deg);
}

void FlyCamera::Move(float forward_input, float right_input, float up_input, float dt_sec, bool boost) noexcept {
    const float speed = move_speed_ * (boost ? 2.5f : 1.0f);
    glm::vec3 velocity = Forward() * forward_input + Right() * right_input + glm::vec3(0.0f, 0.0f, 1.0f) * up_input;
    const float len = glm::length(velocity);
    if (len > 1e-4f) {
        position_ += (velocity / len) * (speed * dt_sec);
    }
}

void FlyCamera::AdjustSpeed(float scroll_steps) noexcept {
    const float factor = std::pow(1.18f, scroll_steps);
    move_speed_ = std::clamp(move_speed_ * factor, 40.0f, 4000.0f);
}

glm::vec3 FlyCamera::Forward() const noexcept {
    const float yaw = glm::radians(yaw_deg_);
    const float pitch = glm::radians(pitch_deg_);
    const float cp = std::cos(pitch);
    return glm::normalize(glm::vec3(
        cp * std::cos(yaw),
        cp * std::sin(yaw),
        std::sin(pitch)
    ));
}

glm::vec3 FlyCamera::Right() const noexcept {
    return glm::normalize(glm::cross(Forward(), glm::vec3(0.0f, 0.0f, 1.0f)));
}

glm::vec3 FlyCamera::Up() const noexcept {
    return glm::normalize(glm::cross(Right(), Forward()));
}

glm::mat4 FlyCamera::ViewMatrix() const noexcept {
    return glm::lookAt(position_, position_ + Forward(), Up());
}

glm::mat4 FlyCamera::ProjectionMatrix() const noexcept {
    return glm::perspective(glm::radians(fov_y_deg_), aspect_, near_plane_, far_plane_);
}

} // namespace dequake::render