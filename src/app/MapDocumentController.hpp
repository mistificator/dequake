#pragma once

#include "PatchHistory.hpp"
#include "ViewportWidget.hpp"
#include "bsp/BspTypes.hpp"
#include "config/EntityDefRegistry.hpp"
#include "models/PlayerModelCatalog.hpp"
#include "panels/EntityInspectorDock.hpp"
#include "panels/HistoryDock.hpp"
#include "panels/TexturePatchDock.hpp"
#include "panels/WorldStateSimDock.hpp"
#include "patches/GlobalRemapRules.hpp"
#include "patches/MapOverridePatch.hpp"
#include "patches/TexturePatchSet.hpp"
#include "textures/TextureLoader.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <QObject>
#include <QString>
#include <QWidget>

#include <glm/vec3.hpp>

namespace dequake::app {

struct MapSpawnPoint {
    QString label;
    glm::vec3 eye_position{ 0.0f };
    float yaw_deg = 0.0f;
};

struct MapPatchUiState {
    bool has_map = false;
    bool editable = false;
    bool can_undo = false;
    bool can_redo = false;
    bool has_entity_changes = false;
    bool has_texture_changes = false;
};

// Контроллер документа текущей карты: управляет BSP, каталогами сущностей,
// патчами сущностей (Layer 1 + Layer 2 + Undo/Redo) и патчами текстур (Layer 1 + Layer 2 + BSP export).
class MapDocumentController final : public QObject {
    Q_OBJECT

public:
    MapDocumentController(
        vfs::VirtualFileSystem* vfs,
        ViewportWidget* viewport,
        EntityInspectorDock* inspector_dock,
        HistoryDock* history_dock,
        WorldStateSimDock* world_sim_dock,
        TexturePatchDock* texture_dock,
        QWidget* dialog_parent,
        QObject* parent = nullptr);

    void SetWorkspaceOutputDir(const std::filesystem::path& output_dir);
    void SetPreferHdTextures(bool prefer_hd);
    void SetGlobalRemapEnabled(bool enabled);
    void SetGlobalTextureRemapEnabled(bool enabled);
    void SetPreviewOriginalMode(bool original);

    bool PreferHdTextures() const noexcept { return prefer_hd_textures_; }
    bool GlobalRemapEnabled() const noexcept { return global_remap_enabled_; }
    bool GlobalTextureRemapEnabled() const noexcept { return global_tex_remap_enabled_; }
    bool PreviewOriginalMode() const noexcept { return preview_original_; }
    bool HasMap() const noexcept { return current_map_.has_value(); }
    const std::string& CurrentMapPath() const noexcept { return current_map_path_; }
    const std::vector<MapSpawnPoint>& SpawnPoints() const noexcept { return spawn_points_; }
    MapPatchUiState PatchUiState() const noexcept;
    QString BuildWindowTitle() const;

    // Каталоги сущностей и VFS
    void LoadEntityDefinitions(const std::filesystem::path& config_hint = {});
    bool LoadEntityDefinitionsFile(const std::filesystem::path& file_path);
    std::size_t RefreshVfsCatalogs(std::vector<std::string>* out_dialogues = nullptr);
    void ResetForNewConfig();

    // Открытие и пересборка карты
    void OpenMap(const std::string& virtual_path);
    void RebuildWorldGeometry(bool preserve_face_selection);
    void RebuildActiveEntities(bool preserve_selection, int force_select_entity = -1);
    void HandleEntityModelsUpdated(
        const std::vector<config::EntityBox>& boxes,
        const render::MapEntityLoadSummary& summary);

    // Спавны и камера
    void JumpToSpawnIndex(int index);
    void ResetCameraToStart();

    // Глобальные правила и дельта-патчи сущностей
    void LoadGlobalRemapRules();
    void OpenGlobalRemapDialog();
    bool MaybeSaveDirty();
    bool SavePatchToPath(const std::filesystem::path& path);
    void SaveCurrentPatch();
    void SaveCurrentPatchAs();
    void LoadPatchFromDialog();
    void ExportCurrentEntFile();
    void ClearCurrentPatch();

    // История Undo / Redo
    void UndoPatch();
    void RedoPatch();
    void JumpToHistoryStep(int index);

    // Правки сущностей (вызываются сигналами EntityInspectorDock и SoundBrowserDock)
    void OnPropertySetRequested(int entity_index, const QString& key, const QString& value);
    void OnPropertyRemoveRequested(int entity_index, const QString& key);
    void OnNpcDispositionChanged(int entity_index, const QString& disposition);
    void OnNpcImmortalChanged(int entity_index, bool immortal);
    void OnCreateDialogueTemplateRequested(int entity_index, const QString& suggested_id);
    void OnMoveToCameraRequested(int entity_index);
    void OnSnapToFloorRequested(int entity_index);
    void OnDuplicateEntityRequested(int entity_index);
    void OnDeleteEntityRequested(int entity_index);
    void OnRevertEntityRequested(int entity_index);
    void OnRestoreDeletedEntityRequested(int entity_index);
    void OnAddEntityAtCameraRequested(const QString& classname);

    // Двухслойный патчинг текстур (Слой 1: texture_remap.json, Слой 2: maps/<map>.texoverride.json)
    void LoadGlobalTextureRules();
    bool SaveTexturePatches();
    void ExportTexturesToMod();
    void OnFaceOverrideApplied(int face_index, const patches::FaceTextureOverride& ov);
    void OnFaceOverrideRemoved(int face_index);
    void OnMapTexRemapApplied(const QString& original_texture, const patches::TextureRemapRule& rule);
    void OnMapTexRemapRemoved(const QString& original_texture);
    void OnGlobalTexRemapApplied(const QString& original_texture, const patches::TextureRemapRule& rule);
    void OnGlobalTexRemapRemoved(const QString& original_texture);
    void OnClearMapTexturePatch();

signals:
    void statusMessageRequested(const QString& message, int timeout_ms = 4000);
    void windowTitleUpdated(const QString& title);
    void patchUiStateChanged(const MapPatchUiState& state);
    void mapStatsUpdated(const QString& stats_text);
    void spawnPointsUpdated(const QStringList& labels);
    void previewOriginalModeChanged(bool original);
    void globalRemapEnabledChanged(bool enabled);
    void hotReloadRequested(const QString& reason);
    void openDialogueInEditorRequested(const QString& dialogue_id);
    void vfsWorkspaceRefreshed();

private:
    std::filesystem::path DefaultRemapRulesPath() const;
    std::filesystem::path DefaultPatchPathForMap(std::string_view virtual_path) const;
    std::filesystem::path DefaultTexRemapRulesPath() const;
    std::filesystem::path DefaultTexPatchPathForMap(std::string_view virtual_path) const;

    const patches::GlobalRemapRules* ActiveGlobalRemapRules() const noexcept;
    const patches::GlobalTextureRemapRules* ActiveGlobalTexRules() const noexcept;

    const bsp::Entity* FindBaseEntity(int entity_index) const noexcept;
    const bsp::Entity* FindActiveEntity(int entity_index) const noexcept;
    glm::vec3 ComputePlacementOriginForClass(std::string_view classname,
                                             bool& out_snapped_to_floor) const;

    void CommitPatchEdit(const QString& history_label,
                         bool preserve_selection,
                         int force_select_entity = -1);
    void ApplyHistoryEntry(const PatchHistory::Entry* entry);
    void RebuildSpawnPoints();
    void EmitUiNotifications();

    vfs::VirtualFileSystem* vfs_ = nullptr;
    ViewportWidget* viewport_ = nullptr;
    EntityInspectorDock* inspector_dock_ = nullptr;
    HistoryDock* history_dock_ = nullptr;
    WorldStateSimDock* world_sim_dock_ = nullptr;
    TexturePatchDock* texture_dock_ = nullptr;
    QWidget* dialog_parent_ = nullptr;

    std::filesystem::path workspace_output_dir_;
    config::EntityDefRegistry base_entity_defs_;
    config::EntityDefRegistry entity_defs_;
    models::PlayerModelCatalog player_catalog_;

    std::optional<bsp::BspMap> current_map_;
    std::vector<std::byte> current_map_bytes_;
    std::shared_ptr<textures::TextureLoader> current_tex_loader_;
    glm::vec3 current_bounds_min_{ 0.0f };
    glm::vec3 current_bounds_max_{ 0.0f };
    std::string current_map_path_;
    std::size_t current_map_tris_ = 0;
    std::size_t current_map_batches_ = 0;
    std::size_t current_links_count_ = 0;
    std::size_t current_broken_links_count_ = 0;
    std::vector<MapSpawnPoint> spawn_points_;
    bool prefer_hd_textures_ = true;

    // Сущности: Layer 1 + Layer 2 + History
    patches::GlobalRemapRules global_remap_rules_;
    bool global_remap_enabled_ = true;
    patches::MapOverridePatch current_patch_;
    patches::AppliedEntitySet current_applied_;
    PatchHistory patch_history_;
    std::filesystem::path current_patch_path_;
    bool patch_dirty_ = false;
    bool preview_original_ = false;

    // Текстуры: Layer 1 + Layer 2
    patches::GlobalTextureRemapRules global_tex_rules_;
    bool global_tex_remap_enabled_ = true;
    patches::MapTextureOverridePatch current_tex_patch_;
    std::filesystem::path current_tex_patch_path_;
    bool tex_patch_dirty_ = false;
};

} // namespace dequake::app