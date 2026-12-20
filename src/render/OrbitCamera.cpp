#include "OrbitCamera.hpp"

#include <algorithm>
#include <cmath>

#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/trigonometric.hpp>

namespace dequake::render {

void OrbitCamera::SetAspectRatio(float aspect) noexcept {
    if (aspect > 0.01f) {
        aspect_ = aspect;
    }
}

void OrbitCamera::SetDistance(float distance) noexcept {
    distance_ = std::clamp(distance, 8.0f, 4096.0f);
}

void OrbitCamera::SetYawPitch(float yaw_deg, float pitch_deg) noexcept {
    yaw_deg_ = std::fmod(yaw_deg, 360.0f);
    pitch_deg_ = std::clamp(pitch_deg, -85.0f, 85.0f);
}

void OrbitCamera::FrameBounds(const glm::vec3& bounds_min, const glm::vec3& bounds_max) noexcept {
    target_ = (bounds_min + bounds_max) * 0.5f;
    const glm::vec3 size = bounds_max - bounds_min;
    const float radius = std::max(glm::length(size) * 0.5f, 12.0f);
    const float half_fov = glm::radians(fov_y_deg_ * 0.5f);
    const float fit_dist = (radius / std::sin(half_fov)) * 1.15f;

    SetDistance(fit_dist);
    SetYawPitch(-35.0f, 16.0f);
}

void OrbitCamera::Orbit(float delta_yaw_deg, float delta_pitch_deg) noexcept {
    SetYawPitch(yaw_deg_ + delta_yaw_deg, pitch_deg_ + delta_pitch_deg);
}

void OrbitCamera::Pan(float delta_x_px, float delta_y_px, float viewport_height) noexcept {
    const float vh = std::max(viewport_height, 1.0f);
    const glm::vec3 pos = Position();
    const glm::vec3 forward = glm::normalize(target_ - pos);
    const glm::vec3 right = glm::normalize(glm::cross(forward, glm::vec3(0.0f, 0.0f, 1.0f)));
    const glm::vec3 up = glm::normalize(glm::cross(right, forward));

    const float world_height = 2.0f * distance_ * std::tan(glm::radians(fov_y_deg_ * 0.5f));
    const float units_per_px = world_height / vh;

    target_ += (-right * delta_x_px + up * delta_y_px) * units_per_px;
}

void OrbitCamera::Zoom(float scroll_steps) noexcept {
    const float factor = std::pow(0.88f, scroll_steps);
    SetDistance(distance_ * factor);
}

glm::vec3 OrbitCamera::Position() const noexcept {
    const float yaw = glm::radians(yaw_deg_);
    const float pitch = glm::radians(pitch_deg_);
    const float cp = std::cos(pitch);
    const glm::vec3 offset(
        cp * std::cos(yaw),
        cp * std::sin(yaw),
        std::sin(pitch)
    );
    return target_ + offset * distance_;
}

glm::mat4 OrbitCamera::ViewMatrix() const noexcept {
    return glm::lookAt(Position(), target_, glm::vec3(0.0f, 0.0f, 1.0f));
}

glm::mat4 OrbitCamera::ProjectionMatrix() const noexcept {
    return glm::perspective(glm::radians(fov_y_deg_), aspect_, near_plane_, far_plane_);
}

} // namespace dequake::render