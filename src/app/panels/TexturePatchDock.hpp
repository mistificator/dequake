#pragma once

#include "bsp/BspTypes.hpp"
#include "panels/ResourceBrowserWidget.hpp"
#include "patches/TexturePatchSet.hpp"
#include "textures/TextureLoader.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <QCheckBox>
#include <QComboBox>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPixmap>
#include <QPushButton>
#include <QTabWidget>

namespace dequake::app {

class TexturePatchDock final : public QDockWidget {
    Q_OBJECT

public:
    explicit TexturePatchDock(QWidget* parent = nullptr);

    void SetVfs(const vfs::VirtualFileSystem* vfs, std::filesystem::path workspace_output_dir = {});
    void RefreshVfsTextureCatalog();
    void RefreshLivePreview();

    void SetMapContext(
        const bsp::BspMap* map,
        std::shared_ptr<textures::TextureLoader> map_tex_loader,
        const patches::GlobalTextureRemapRules* global_rules,
        const patches::MapTextureOverridePatch* map_patch,
        bool read_only,
        bool prefer_hd);

    void RefreshPatchState(
        const patches::GlobalTextureRemapRules* global_rules,
        const patches::MapTextureOverridePatch* map_patch,
        bool read_only);

    void SelectFace(int face_index);
    void SetFacePickModeUi(bool enabled);
    void SetGlobalRemapEnabledUi(bool enabled);
    void Clear();

signals:
    void facePickModeToggled(bool enabled);
    void globalRemapEnabledToggled(bool enabled);
    void faceSelectedFromUi(int face_index);

    void faceOverrideApplied(int face_index, const patches::FaceTextureOverride& ov);
    void faceOverrideRemoved(int face_index);
    void mapRemapApplied(const QString& original_texture, const patches::TextureRemapRule& rule);
    void mapRemapRemoved(const QString& original_texture);
    void globalRemapApplied(const QString& original_texture, const patches::TextureRemapRule& rule);
    void globalRemapRemoved(const QString& original_texture);
    void clearMapTexturePatchRequested();

    void editTextureInStudioRequested(const QString& texture_name, const QString& map_prefix);
    void workspaceResourceDeleted(const QString& id_or_folder,
                                  const QString& deleted_disk_path,
                                  bool is_folder);

    void saveTexturePatchesRequested();
    void exportTexturesToModRequested();

private:
    struct VfsTextureItem {
        std::string key;       // Q2-имя ("e1u1/metal1_1") или полный VFS-путь ("q3/textures/...")
        std::string vfs_path;
        std::string source_id;
    };

    struct MapTextureEntry {
        std::string texture_name;
        int face_count = 0;
        int first_face_index = -1;
    };

    void BuildUi();
    void PopulateVfsTextureList();
    void PopulateMapTextureList();
    void PopulateOverridesList();
    void RefreshSelectedSurfaceUi();
    void RefreshPreviewPixmaps();
    void UpdateButtonsEnabled();
    void UpdateBrowserPreview(std::string_view tex_key);

    void OnPickTintColor();
    void OnResetGrade();
    void OnResetUv();
    void OnApplyToFace();
    void OnApplyToMap();
    void OnApplyGlobal();
    void OnRevertFace();
    void OnRevertMapRule();
    void OnRevertGlobalRule();
    void OnRemoveSelectedOverride();
    void OnEditInTextureStudio();

    std::filesystem::path WorkspaceRootDir() const;
    std::filesystem::path ResolveWorkspaceWorldTextureDiskPath(std::string_view texture_name) const;
    std::string CurrentOriginalTexture() const;
    ResourceModState DetectWorldTextureModState(std::string_view texture_name) const;
    patches::TextureRemapRule BuildRuleFromUi() const;
    patches::FaceTextureOverride BuildFaceOverrideFromUi() const;
    QPixmap RenderTexturePreview(
        std::string_view tex_key,
        int size_px,
        const glm::vec3& tint_rgb = glm::vec3(1.0f),
        float saturation = 1.0f);

    const vfs::VirtualFileSystem* vfs_ = nullptr;
    std::filesystem::path workspace_output_dir_;
    const bsp::BspMap* map_ = nullptr;
    std::shared_ptr<textures::TextureLoader> map_tex_loader_;
    std::unordered_map<std::string, std::shared_ptr<textures::TextureLoader>> ext_loader_cache_;

    const patches::GlobalTextureRemapRules* global_rules_ = nullptr;
    const patches::MapTextureOverridePatch* map_patch_ = nullptr;

    bool read_only_ = false;
    bool prefer_hd_ = true;
    int selected_face_index_ = -1;
    std::string selected_map_texture_; // Контекстная текстура при выборе из вкладки Map Textures
    std::vector<std::string> last_live_keys_;

    std::vector<VfsTextureItem> vfs_textures_;
    std::vector<MapTextureEntry> map_textures_;
    std::unordered_map<std::string, int> map_tex_first_face_;

    // Верхняя строка режима
    QPushButton* pick_face_btn_ = nullptr;
    QCheckBox* enable_global_check_ = nullptr;
    QLabel* readonly_banner_ = nullptr;

    // Инспектор выбранной поверхности
    QLabel* surface_info_label_ = nullptr;
    QLabel* orig_preview_label_ = nullptr;
    QLabel* target_preview_label_ = nullptr;
    QLineEdit* target_tex_edit_ = nullptr;
    QPushButton* clear_target_btn_ = nullptr;

    QDoubleSpinBox* tint_r_spin_ = nullptr;
    QDoubleSpinBox* tint_g_spin_ = nullptr;
    QDoubleSpinBox* tint_b_spin_ = nullptr;
    QDoubleSpinBox* sat_spin_ = nullptr;
    QPushButton* pick_color_btn_ = nullptr;
    QPushButton* reset_grade_btn_ = nullptr;

    QDoubleSpinBox* shift_s_spin_ = nullptr;
    QDoubleSpinBox* shift_t_spin_ = nullptr;
    QDoubleSpinBox* scale_s_spin_ = nullptr;
    QDoubleSpinBox* scale_t_spin_ = nullptr;
    QPushButton* reset_uv_btn_ = nullptr;

    QPushButton* apply_face_btn_ = nullptr;
    QPushButton* apply_map_btn_ = nullptr;
    QPushButton* apply_global_btn_ = nullptr;
    QPushButton* revert_face_btn_ = nullptr;
    QPushButton* revert_map_btn_ = nullptr;
    QPushButton* revert_global_btn_ = nullptr;
    QPushButton* edit_in_studio_btn_ = nullptr;

    // Нижние вкладки
    QTabWidget* tabs_ = nullptr;

    // Вкладка 1: VFS Texture Browser (общий ResourceBrowserWidget)
    QComboBox* vfs_source_combo_ = nullptr;
    ResourceBrowserWidget* vfs_tex_browser_ = nullptr;
    QLabel* browser_preview_label_ = nullptr;
    QPushButton* use_selected_tex_btn_ = nullptr;

    // Вкладка 2: Map Textures (общий ResourceBrowserWidget)
    ResourceBrowserWidget* map_tex_browser_ = nullptr;

    // Вкладка 3: Active Overrides
    QLabel* overrides_summary_label_ = nullptr;
    QListWidget* overrides_list_ = nullptr;
    QPushButton* remove_override_btn_ = nullptr;
    QPushButton* clear_map_patch_btn_ = nullptr;

    // Футер: сохранение и экспорт
    QPushButton* save_json_btn_ = nullptr;
    QPushButton* export_mod_btn_ = nullptr;
};

} // namespace dequake::app
