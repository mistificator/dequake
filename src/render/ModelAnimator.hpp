#pragma once

#include "models/ModelTypes.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <glm/mat4x4.hpp>

namespace dequake::render {

struct EvaluatedPose {
    // Трансформации всех узлов в пространстве модели (для рендера жёстких мешей и скелета)
    std::vector<glm::mat4> node_model_transforms;
    // Итоговые матрицы скиннинга для вершинного шейдера (размер = asset.bones.size())
    std::vector<glm::mat4> bone_matrices;
    // Интерполированные матрицы тегов стыковки (tag_torso, tag_head, tag_weapon и т.д.)
    std::unordered_map<std::string, glm::mat4> tag_transforms;

    // Параметры интерполяции вершинных кадров (MD2/MD3)
    std::uint32_t morph_frame0 = 0;
    std::uint32_t morph_frame1 = 0;
    float morph_blend = 0.0f;
    bool has_morph = false;

    std::optional<glm::mat4> FindTagTransform(std::string_view tag_name) const;
};

class ModelAnimator {
public:
    // Вычисляет исходную bind-позу (или кадр 0 для MD2/MD3)
    static EvaluatedPose EvaluateBindPose(const models::ModelAsset& asset);

    // Вычисляет позу для клипа clip_index в момент времени time_sec (если clip_index < 0 -> bind pose)
    static EvaluatedPose Evaluate(
        const models::ModelAsset& asset,
        int clip_index,
        double time_sec,
        bool loop = true);

    // Прямой доступ к произвольному дробному кадру MD2/MD3 (удобно для таймлайна)
    static EvaluatedPose EvaluateMorphFrame(
        const models::ModelAsset& asset,
        float frame_pos,
        bool wrap_end = false);

    // Интерполирует вершины одного сабмеша MD2/MD3 между frame0 и frame1
    static void InterpolateMorphSubMesh(
        const models::ModelSubMesh& sub,
        std::uint32_t frame0,
        std::uint32_t frame1,
        float blend,
        std::vector<models::ModelVertex>& out_vertices);
};

} // namespace dequake::render