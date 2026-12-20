#pragma once

#include "bsp/EntityLogicGraph.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <QOpenGLFunctions_4_5_Core>
#include <QOpenGLShaderProgram>
#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

namespace dequake::render {

enum class LogicGraphMode : std::uint8_t {
    SelectedOnly = 0, // Показывать связи только для выбранной сущности
    AllLinks          // Показывать все связи карты
};

struct LogicGraphSettings {
    bool enabled = true;
    LogicGraphMode mode = LogicGraphMode::SelectedOnly;
    bool show_team_links = true;
    bool show_broken_links = true;
    bool xray_through_walls = true;

    bool operator==(const LogicGraphSettings&) const noexcept = default;
};

class LogicGraphRenderer : protected QOpenGLFunctions_4_5_Core {
public:
    LogicGraphRenderer() = default;
    ~LogicGraphRenderer() = default;

    LogicGraphRenderer(const LogicGraphRenderer&) = delete;
    LogicGraphRenderer& operator=(const LogicGraphRenderer&) = delete;

    bool Initialize();
    void Destroy();

    void SetGraph(bsp::EntityLogicGraph graph);
    void Clear();

    const bsp::EntityLogicGraph& Graph() const noexcept { return graph_; }

    void Render(const glm::mat4& view_proj,
                const LogicGraphSettings& settings,
                int selected_entity_index);

    const std::string& LastError() const noexcept { return last_error_; }

private:
    struct LineVertex {
        glm::vec3 position{ 0.0f };
        glm::vec4 color{ 1.0f };
    };

    void RebuildGpuBuffers(const LogicGraphSettings& settings, int selected_entity_index);
    static glm::vec4 ColorForLinkKind(bsp::LogicLinkKind kind, bool emphasized) noexcept;

    bool initialized_ = false;
    std::unique_ptr<QOpenGLShaderProgram> line_shader_;
    GLuint vao_ = 0;
    GLuint vbo_ = 0;

    bsp::EntityLogicGraph graph_;
    std::size_t main_vertex_count_ = 0;
    std::size_t xray_vertex_offset_ = 0;
    std::size_t xray_vertex_count_ = 0;

    bool buffers_dirty_ = true;
    LogicGraphSettings cached_settings_{};
    int cached_selected_index_ = -1;
    std::string last_error_;
};

} // namespace dequake::render