#pragma once

#include "models/ActorBakeRecipe.hpp"
#include "models/ModelTypes.hpp"

#include <array>
#include <cstddef>
#include <string>
#include <vector>

#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QWidget>

namespace dequake::app {

struct BakeSceneStats {
    std::size_t body_vertices = 0;
    std::size_t body_triangles = 0;
    std::size_t weapon_vertices = 0;
    std::size_t weapon_triangles = 0;
    bool has_primary = false;
    bool has_upper = false;
    bool has_weapon = false;
};

class ActorBakePanel final : public QWidget {
    Q_OBJECT

public:
    explicit ActorBakePanel(QWidget* parent = nullptr);

    void UpdateSceneContext(
        const models::ModelAsset* primary,
        const models::ModelAsset* upper,
        const BakeSceneStats& stats,
        const models::ActorBakeRecipe* recipe_override = nullptr);

    void ApplyRecipeToUi(const models::ActorBakeRecipe& recipe);
    void FillRecipeFromUi(models::ActorBakeRecipe& in_out_recipe) const;

    void AddSkinVariant(models::ActorSkinVariant variant);
    std::string CurrentActorId() const;

    int TessellationLevel() const noexcept;
    void SetTessellationLevel(int level);

    models::BakedSlotMapping MappingForSlot(models::ActorAnimSlot slot) const;
    void SetAttackFireFrame(int relative_frame);

signals:
    void autoFitQ2BoxRequested();
    void autoFillClipsRequested();
    void previewSlotRequested(models::ActorAnimSlot slot);
    void useCurrentFrameForFireRequested();
    void captureCurrentSkinVariantRequested();
    void skinVariantPreviewRequested(int variant_index, const models::ActorSkinVariant& variant);
    void tessellationLevelChanged(int level);
    void loadRecipeRequested();
    void saveRecipeRequested();
    void renderPortraitRequested();
    void bakeMd2Requested();

private:
    struct RowUi {
        QComboBox* primary_clip = nullptr;
        QComboBox* upper_clip = nullptr;
        QSpinBox* frames_spin = nullptr;
        QSpinBox* fps_spin = nullptr;
        QPushButton* preview_btn = nullptr;
    };

    void BuildUi();
    void PopulateClipCombos(const models::ModelAsset* primary, const models::ModelAsset* upper);
    void RebuildSkinVariantsTable(int select_row = 0);
    void EmitPreviewForRow(int row);
    void OpenTintVariantDialog(int edit_variant_index = -1);
    void OnRemoveSelectedSkinVariant();
    void RefreshBudgetSummary();

    BakeSceneStats stats_;
    std::vector<std::string> primary_clip_names_;
    std::vector<std::string> upper_clip_names_;
    std::vector<models::ActorSkinVariant> skin_variants_;

    QLineEdit* actor_id_edit_ = nullptr;
    QLineEdit* display_name_edit_ = nullptr;

    QComboBox* weapon_mode_combo_ = nullptr;
    QComboBox* skin_format_combo_ = nullptr;
    QComboBox* atlas_size_combo_ = nullptr;
    QSpinBox* max_verts_spin_ = nullptr;
    QComboBox* tessellation_combo_ = nullptr;
    QCheckBox* export_md5_check_ = nullptr;
    QLabel* budget_label_ = nullptr;

    QPushButton* auto_fit_btn_ = nullptr;
    QPushButton* auto_fill_btn_ = nullptr;

    // Секция мультискинов (skinnum 0..N)
    QTableWidget* skin_variants_table_ = nullptr;
    QPushButton* add_current_skin_btn_ = nullptr;
    QPushButton* add_tint_skin_btn_ = nullptr;
    QPushButton* remove_skin_btn_ = nullptr;

    QTableWidget* anim_table_ = nullptr;
    std::array<RowUi, models::kActorAnimSlotCount> rows_{};

    QSpinBox* attack_fire_frame_spin_ = nullptr;
    QPushButton* use_current_frame_btn_ = nullptr;

    QPushButton* load_recipe_btn_ = nullptr;
    QPushButton* save_recipe_btn_ = nullptr;
    QPushButton* render_portrait_btn_ = nullptr;
    QPushButton* bake_md2_btn_ = nullptr;
};

} // namespace dequake::app
