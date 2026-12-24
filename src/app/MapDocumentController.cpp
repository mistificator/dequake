#include "MapDocumentController.hpp"
#include "bsp/BspMeshBuilder.hpp"
#include "bsp/BspParser.hpp"
#include "bsp/EntityLogicGraph.hpp"
#include "panels/GlobalRemapDialog.hpp"
#include "patches/BspTextureExporter.hpp"
#include "patches/PatchKeys.h"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <locale>
#include <sstream>
#include <unordered_map>

#include <QApplication>
#include <QFileDialog>
#include <QInputDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QStringList>

#include <nlohmann/json.hpp>

namespace dequake::app {

namespace {

std::filesystem::path FindEntityDefsPath(const std::filesystem::path& config_hint) {
    if (!config_hint.empty() && config_hint.has_parent_path()) {
        const auto sibling = config_hint.parent_path() / "q2_entities.json";
        if (std::filesystem::exists(sibling)) {
            return sibling;
        }
    }

    std::filesystem::path probe = std::filesystem::current_path();
    for (int depth = 0; depth < 5; ++depth) {
        const auto candidate = probe / "config" / "q2_entities.json";
        if (std::filesystem::exists(candidate)) {
            return candidate;
        }
        if (!probe.has_parent_path() || probe.parent_path() == probe) {
            break;
        }
        probe = probe.parent_path();
    }
    return {};
}

std::string FormatQuakeOrigin(const glm::vec3& p) {
    return std::to_string(std::lround(p.x)) + " " +
           std::to_string(std::lround(p.y)) + " " +
           std::to_string(std::lround(p.z));
}

std::string FormatQuakeYaw(float yaw_deg) {
    long yaw = std::lround(yaw_deg) % 360L;
    if (yaw < 0) {
        yaw += 360L;
    }
    return std::to_string(yaw);
}

QString PathToQString(const std::filesystem::path& p) {
    return QString::fromStdU16String(p.u16string());
}

bool IsTrueString(std::string_view sv) noexcept {
    std::string lower(sv.size(), '\0');
    std::transform(sv.begin(), sv.end(), lower.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return lower == "1" || lower == "true" || lower == "yes";
}

std::string SanitizeSlug(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    bool prev_us = false;
    for (unsigned char c : raw) {
        if (std::isalnum(c)) {
            out.push_back(static_cast<char>(std::tolower(c)));
            prev_us = false;
        } else if (!out.empty() && !prev_us) {
            out.push_back('_');
            prev_us = true;
        }
    }
    while (!out.empty() && out.back() == '_') {
        out.pop_back();
    }
    return out;
}

std::vector<std::string> DiscoverDialoguesInVfs(const vfs::VirtualFileSystem& vfs) {
    std::vector<std::string> ids;
    for (const auto& entry : vfs.FindByExtension(".json")) {
        const std::string& p = entry.virtual_path;
        std::string_view rel = p;
        const std::string pref = vfs.FindMountPrefix(p);
        if (!pref.empty() && rel.starts_with(pref)) {
            rel.remove_prefix(pref.size());
        }
        if (!rel.starts_with("dialogues/")) {
            continue;
        }
        rel.remove_prefix(10U);
        if (rel.ends_with(".dlg.json")) {
            rel.remove_suffix(9U);
        } else if (rel.ends_with(".json")) {
            rel.remove_suffix(5U);
        }
        if (!rel.empty()) {
            ids.emplace_back(rel);
        }
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

std::unordered_map<std::string, std::vector<std::string>> DiscoverBakedActorSkinsInVfs(
    const vfs::VirtualFileSystem& vfs) {
    std::unordered_map<std::string, std::vector<std::string>> out;

    for (const auto& entry : vfs.FindByExtension(".json")) {
        if (!entry.virtual_path.ends_with("/actor.dqmodel.json")) {
            continue;
        }
        const auto text = vfs.ReadText(entry.virtual_path);
        if (!text) {
            continue;
        }
        const auto j = nlohmann::json::parse(*text, nullptr, false);
        if (j.is_discarded() || !j.is_object() || !j.contains("skins") || !j["skins"].is_array()) {
            continue;
        }

        std::vector<std::string> names;
        for (const auto& item : j["skins"]) {
            if (!item.is_object()) continue;
            names.push_back(item.value("name", "skin_" + std::to_string(names.size())));
        }
        if (names.empty()) {
            continue;
        }

        const std::string cls = util::ToLowerTrimmed(j.value("classname", std::string{}));
        const std::string model = util::NormalizeVirtualPath(j.value("model", std::string{}));
        if (!cls.empty()) {
            out[cls] = names;
        }
        if (!model.empty()) {
            out[model] = names;
        }
    }

    return out;
}

render::SkyboxConfig ExtractSkyboxConfig(const std::vector<bsp::Entity>& entities) {
    render::SkyboxConfig cfg;
    for (const auto& ent : entities) {
        if (!util::EqualsIgnoreCase(ent.classname, "worldspawn")) {
            continue;
        }
        if (const auto sky = ent.FindProperty("sky"); sky && !sky->empty()) {
            cfg.name = std::string(*sky);
        }
        if (const auto rot = ent.FindProperty("skyrotate"); rot && !rot->empty()) {
            std::istringstream iss{ std::string(*rot) };
            iss.imbue(std::locale::classic());
            float val = 0.0f;
            if (iss >> val) {
                cfg.rotate_deg = val;
                int inline_auto = 1;
                if (iss >> inline_auto) {
                    cfg.autorotate = (inline_auto != 0);
                }
            }
        }
        if (const auto autorot = ent.FindProperty("skyautorotate"); autorot && !autorot->empty()) {
            std::istringstream iss{ std::string(*autorot) };
            iss.imbue(std::locale::classic());
            int flag = 1;
            if (iss >> flag) {
                cfg.autorotate = (flag != 0);
            } else {
                cfg.autorotate = IsTrueString(*autorot);
            }
        }
        if (const auto axis = ent.FindProperty("skyaxis"); axis && !axis->empty()) {
            std::istringstream iss{ std::string(*axis) };
            iss.imbue(std::locale::classic());
            glm::vec3 v(0.0f, 0.0f, 1.0f);
            if (iss >> v.x >> v.y >> v.z) {
                cfg.axis = v;
            }
        }
        break;
    }
    return cfg;
}

} // namespace

MapDocumentController::MapDocumentController(
    vfs::VirtualFileSystem* vfs,
    ViewportWidget* viewport,
    EntityInspectorDock* inspector_dock,
    HistoryDock* history_dock,
    WorldStateSimDock* world_sim_dock,
    TexturePatchDock* texture_dock,
    QWidget* dialog_parent,
    QObject* parent)
    : QObject(parent)
    , vfs_(vfs)
    , viewport_(viewport)
    , inspector_dock_(inspector_dock)
    , history_dock_(history_dock)
    , world_sim_dock_(world_sim_dock)
    , texture_dock_(texture_dock)
    , dialog_parent_(dialog_parent) {}

void MapDocumentController::SetWorkspaceOutputDir(const std::filesystem::path& output_dir) {
    workspace_output_dir_ = output_dir;
    LoadGlobalRemapRules();
    LoadGlobalTextureRules();
}

void MapDocumentController::SetPreferHdTextures(bool prefer_hd) {
    prefer_hd_textures_ = prefer_hd;
    if (viewport_) {
        viewport_->ReloadTextures(prefer_hd_textures_);
    }
    if (texture_dock_ && current_map_) {
        texture_dock_->SetMapContext(
            &(*current_map_), current_tex_loader_,
            ActiveGlobalTexRules(), &current_tex_patch_,
            preview_original_, prefer_hd_textures_);
    }
}

void MapDocumentController::SetGlobalRemapEnabled(bool enabled) {
    if (global_remap_enabled_ == enabled) {
        return;
    }
    global_remap_enabled_ = enabled;
    emit globalRemapEnabledChanged(enabled);
    if (current_map_ && !preview_original_) {
        RebuildActiveEntities(true);
    }
}

void MapDocumentController::SetGlobalTextureRemapEnabled(bool enabled) {
    if (global_tex_remap_enabled_ == enabled) {
        return;
    }
    global_tex_remap_enabled_ = enabled;
    if (texture_dock_) {
        texture_dock_->SetGlobalRemapEnabledUi(enabled);
    }
    if (current_map_ && !preview_original_) {
        RebuildWorldGeometry(true);
        if (texture_dock_) {
            texture_dock_->RefreshPatchState(ActiveGlobalTexRules(), &current_tex_patch_, preview_original_);
        }
    }
}

void MapDocumentController::SetPreviewOriginalMode(bool original) {
    if (preview_original_ == original) {
        return;
    }
    preview_original_ = original;
    emit previewOriginalModeChanged(preview_original_);

    if (current_map_) {
        RebuildWorldGeometry(true);
        RebuildActiveEntities(true);
        if (texture_dock_) {
            texture_dock_->RefreshPatchState(ActiveGlobalTexRules(), &current_tex_patch_, preview_original_);
        }
        emit statusMessageRequested(
            preview_original_
                ? "Viewing ORIGINAL BSP entities & textures (read-only)"
                : "Viewing PATCHED entities & textures (editable)",
            3500);
    }
}

MapPatchUiState MapDocumentController::PatchUiState() const noexcept {
    const bool has_map = current_map_.has_value();
    const bool editable = has_map && !preview_original_;
    return MapPatchUiState{
        has_map,
        editable,
        editable && patch_history_.CanUndo(),
        editable && patch_history_.CanRedo(),
        current_patch_.HasChanges(),
        current_tex_patch_.HasChanges()
    };
}

QString MapDocumentController::BuildWindowTitle() const {
    if (!current_map_) {
        return "Dequake Studio";
    }
    QString title = QString("Dequake Studio — %1").arg(QString::fromStdString(current_map_path_));
    if (preview_original_) {
        title += " [ORIGINAL]";
    } else {
        if (world_sim_dock_ && world_sim_dock_->IsSimulationActive()) {
            title += " [SIM]";
        }
        if (current_applied_.remapped_count > 0) {
            title += QString(" [Remap: %1]").arg(current_applied_.remapped_count);
        }
        if (current_patch_.HasChanges()) {
            title += QString(" [Patch: +%1 ~%2 -%3]")
                         .arg(current_patch_.AddedCount())
                         .arg(current_patch_.ModifiedCount())
                         .arg(current_patch_.DeletedCount());
        }
        if (current_tex_patch_.HasChanges()) {
            title += QString(" [Tex: %1m/%2f]")
                         .arg(current_tex_patch_.MapRemaps().size())
                         .arg(current_tex_patch_.FaceOverrides().size());
        }
    }
    if (patch_dirty_ || tex_patch_dirty_) {
        title += " *";
    }
    return title;
}

void MapDocumentController::EmitUiNotifications() {
    emit windowTitleUpdated(BuildWindowTitle());
    emit patchUiStateChanged(PatchUiState());
}

void MapDocumentController::LoadEntityDefinitions(const std::filesystem::path& config_hint) {
    const auto path = FindEntityDefsPath(config_hint);
    if (path.empty()) {
        base_entity_defs_ = config::EntityDefRegistry{};
        entity_defs_ = base_entity_defs_;
        return;
    }

    try {
        base_entity_defs_ = config::EntityDefRegistry::LoadFromFile(path);
        entity_defs_ = base_entity_defs_;
    } catch (const std::exception& ex) {
        base_entity_defs_ = config::EntityDefRegistry{};
        entity_defs_ = base_entity_defs_;
        emit statusMessageRequested(
            QString("Using built-in entity defs (%1)").arg(QString::fromUtf8(ex.what())), 5000);
    }
}

bool MapDocumentController::LoadEntityDefinitionsFile(const std::filesystem::path& file_path) {
    try {
        base_entity_defs_ = config::EntityDefRegistry::LoadFromFile(file_path);
        RefreshVfsCatalogs();
        if (current_map_) {
            RebuildActiveEntities(true);
        }
        return true;
    } catch (const std::exception& ex) {
        QMessageBox::warning(dialog_parent_, "Entity Definitions Error", QString::fromUtf8(ex.what()));
        return false;
    }
}

std::size_t MapDocumentController::RefreshVfsCatalogs(std::vector<std::string>* out_dialogues) {
    if (!vfs_) {
        return 0;
    }
    player_catalog_ = models::PlayerModelCatalog::BuildFromVfs(*vfs_);
    entity_defs_ = base_entity_defs_;
    const std::size_t discovered = entity_defs_.DiscoverFromVfs(*vfs_, player_catalog_);
    auto dialogues = DiscoverDialoguesInVfs(*vfs_);

    if (inspector_dock_) {
        inspector_dock_->SetPlayerModelCatalog(player_catalog_);
        inspector_dock_->SetAvailableDialogues(dialogues);
        inspector_dock_->SetBakedActorSkins(DiscoverBakedActorSkinsInVfs(*vfs_));
    }
    if (out_dialogues) {
        *out_dialogues = std::move(dialogues);
    }
    return discovered;
}

void MapDocumentController::ResetForNewConfig() {
    if (viewport_) viewport_->ClearEntityScene();
    if (inspector_dock_) inspector_dock_->Clear();
    if (history_dock_) history_dock_->Clear();
    if (texture_dock_) texture_dock_->Clear();

    current_map_.reset();
    current_map_bytes_.clear();
    current_tex_loader_.reset();
    current_map_path_.clear();
    current_patch_.ClearChanges();
    current_patch_path_.clear();
    current_tex_patch_.Clear();
    current_tex_patch_path_.clear();
    spawn_points_.clear();
    patch_dirty_ = false;
    tex_patch_dirty_ = false;
    emit spawnPointsUpdated({});
    EmitUiNotifications();
}

std::filesystem::path MapDocumentController::DefaultRemapRulesPath() const {
    if (!workspace_output_dir_.empty()) {
        return workspace_output_dir_ / DEQ_REMAP_RULES_FILENAME;
    }
    return std::filesystem::current_path() / "overrides" / DEQ_REMAP_RULES_FILENAME;
}

std::filesystem::path MapDocumentController::DefaultPatchPathForMap(std::string_view virtual_path) const {
    const std::string stem = patches::MapOverridePatch::ExtractMapStem(virtual_path);
    const std::string filename = (stem.empty() ? std::string("map") : stem) + DEQ_OVERRIDE_FILE_SUFFIX;
    if (!workspace_output_dir_.empty()) {
        return workspace_output_dir_ / "maps" / filename;
    }
    return std::filesystem::current_path() / "overrides" / "maps" / filename;
}

std::filesystem::path MapDocumentController::DefaultTexRemapRulesPath() const {
    if (!workspace_output_dir_.empty()) {
        return workspace_output_dir_ / DEQ_TEX_REMAP_FILENAME;
    }
    return std::filesystem::current_path() / "overrides" / DEQ_TEX_REMAP_FILENAME;
}

std::filesystem::path MapDocumentController::DefaultTexPatchPathForMap(std::string_view virtual_path) const {
    const std::string stem = patches::MapOverridePatch::ExtractMapStem(virtual_path);
    const std::string filename = (stem.empty() ? std::string("map") : stem) + DEQ_TEX_OVERRIDE_SUFFIX;
    if (!workspace_output_dir_.empty()) {
        return workspace_output_dir_ / "maps" / filename;
    }
    return std::filesystem::current_path() / "overrides" / "maps" / filename;
}

const patches::GlobalRemapRules* MapDocumentController::ActiveGlobalRemapRules() const noexcept {
    if (!global_remap_enabled_ || !global_remap_rules_.HasActiveRules()) {
        return nullptr;
    }
    return &global_remap_rules_;
}

const patches::GlobalTextureRemapRules* MapDocumentController::ActiveGlobalTexRules() const noexcept {
    if (!global_tex_remap_enabled_ || !global_tex_rules_.HasRules()) {
        return nullptr;
    }
    return &global_tex_rules_;
}

void MapDocumentController::LoadGlobalRemapRules() {
    global_remap_rules_.Clear();
    const auto path = DefaultRemapRulesPath();
    if (!std::filesystem::exists(path)) {
        return;
    }
    try {
        global_remap_rules_ = patches::GlobalRemapRules::LoadFromFile(path);
        emit statusMessageRequested(
            QString("Loaded %1 global remap rule(s) from %2")
                .arg(global_remap_rules_.Rules().size())
                .arg(PathToQString(path)),
            5000);
    } catch (const std::exception& ex) {
        emit statusMessageRequested(
            QString("Failed to load remap_rules.json: %1").arg(QString::fromUtf8(ex.what())), 5000);
    }
}

void MapDocumentController::LoadGlobalTextureRules() {
    global_tex_rules_.Clear();
    const auto path = DefaultTexRemapRulesPath();
    if (!std::filesystem::exists(path)) {
        return;
    }
    try {
        global_tex_rules_ = patches::GlobalTextureRemapRules::LoadFromFile(path);
    } catch (const std::exception& ex) {
        emit statusMessageRequested(
            QString("Failed to load texture_remap.json: %1").arg(QString::fromUtf8(ex.what())), 5000);
    }
}

void MapDocumentController::OpenGlobalRemapDialog() {
    const auto saved_backup = global_remap_rules_;
    const auto save_path = DefaultRemapRulesPath();
    const std::vector<bsp::Entity> empty_ents;
    const auto& base_ents = current_map_ ? current_map_->entities : empty_ents;
    const std::string stem = current_map_ ? current_patch_.map_name : std::string{};

    GlobalRemapDialog dlg(
        global_remap_rules_,
        base_ents,
        entity_defs_.KnownClassnames(),
        stem,
        save_path,
        dialog_parent_);

    bool preview_applied = false;
    connect(&dlg, &GlobalRemapDialog::applyPreviewRequested, this,
            [this, &preview_applied](const patches::GlobalRemapRules& preview_rules) {
                global_remap_rules_ = preview_rules;
                preview_applied = true;
                if (preview_original_) {
                    SetPreviewOriginalMode(false);
                } else if (current_map_) {
                    RebuildActiveEntities(true);
                }
            });

    if (dlg.exec() == QDialog::Accepted) {
        global_remap_rules_ = dlg.Rules();
        try {
            global_remap_rules_.SaveToFile(save_path);
            if (!global_remap_enabled_) {
                global_remap_enabled_ = true;
                emit globalRemapEnabledChanged(true);
            }
            if (preview_original_) {
                SetPreviewOriginalMode(false);
            } else if (current_map_) {
                RebuildActiveEntities(true);
            }
            emit hotReloadRequested("Saved remap_rules.json");
            emit statusMessageRequested("Saved global remap rules: " + PathToQString(save_path), 5000);
        } catch (const std::exception& ex) {
            QMessageBox::warning(dialog_parent_, "Save Remap Rules Failed", QString::fromUtf8(ex.what()));
        }
    } else if (preview_applied) {
        global_remap_rules_ = saved_backup;
        if (current_map_) {
            RebuildActiveEntities(true);
        }
    }
}

bool MapDocumentController::MaybeSaveDirty() {
    if ((!patch_dirty_ && !tex_patch_dirty_) || !current_map_) {
        return true;
    }

    const auto reply = QMessageBox::question(
        dialog_parent_,
        "Unsaved Map Patch Changes",
        QString("Save entity / texture patch changes for '%1' before continuing?")
            .arg(QString::fromStdString(current_patch_.map_name)),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
        QMessageBox::Save);

    if (reply == QMessageBox::Cancel) {
        return false;
    }
    if (reply == QMessageBox::Save) {
        bool ok = true;
        if (patch_dirty_) {
            const auto target = current_patch_path_.empty()
                ? DefaultPatchPathForMap(current_map_path_)
                : current_patch_path_;
            ok = SavePatchToPath(target);
        }
        if (ok && tex_patch_dirty_) {
            ok = SaveTexturePatches();
        }
        return ok;
    }
    return true;
}

bool MapDocumentController::SavePatchToPath(const std::filesystem::path& path) {
    if (!current_map_ || path.empty()) {
        return false;
    }
    try {
        current_patch_.SaveToFile(path);
        current_patch_path_ = path;
        patch_history_.MarkSaved();
        patch_dirty_ = patch_history_.IsDirty();
        if (history_dock_) {
            history_dock_->SyncFromHistory(patch_history_);
        }
        if (tex_patch_dirty_) {
            SaveTexturePatches();
        }
        EmitUiNotifications();
        emit hotReloadRequested("Saved " + PathToQString(path.filename()));
        emit statusMessageRequested("Saved override patch: " + PathToQString(path), 5000);
        return true;
    } catch (const std::exception& ex) {
        QMessageBox::warning(dialog_parent_, "Save Patch Failed", QString::fromUtf8(ex.what()));
        return false;
    }
}

void MapDocumentController::SaveCurrentPatch() {
    if (!current_map_) {
        return;
    }
    const auto target = current_patch_path_.empty()
        ? DefaultPatchPathForMap(current_map_path_)
        : current_patch_path_;
    SavePatchToPath(target);
}

void MapDocumentController::SaveCurrentPatchAs() {
    if (!current_map_) {
        return;
    }
    const auto suggested = current_patch_path_.empty()
        ? DefaultPatchPathForMap(current_map_path_)
        : current_patch_path_;
    if (suggested.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(suggested.parent_path(), ec);
    }

    const QString chosen = QFileDialog::getSaveFileName(
        dialog_parent_, "Save Override Patch", PathToQString(suggested),
        "Override Patch (*.override.json *.json)");
    if (!chosen.isEmpty()) {
        SavePatchToPath(std::filesystem::path(chosen.toStdU16String()));
    }
}

void MapDocumentController::LoadPatchFromDialog() {
    if (!current_map_ || !MaybeSaveDirty()) {
        return;
    }

    const auto start_dir = DefaultPatchPathForMap(current_map_path_).parent_path();
    const QString chosen = QFileDialog::getOpenFileName(
        dialog_parent_, "Load Override Patch",
        std::filesystem::exists(start_dir) ? PathToQString(start_dir) : QString{},
        "Override Patch (*.override.json *.json);;All Files (*.*)");
    if (chosen.isEmpty()) {
        return;
    }

    try {
        const std::filesystem::path p(chosen.toStdU16String());
        auto loaded = patches::MapOverridePatch::LoadFromFile(p);
        if (loaded.map_name.empty()) {
            loaded.map_name = patches::MapOverridePatch::ExtractMapStem(current_map_path_);
        }
        if (loaded.source_virtual_path.empty()) {
            loaded.source_virtual_path = current_map_path_;
        }

        std::vector<std::string> rebind_notes;
        const std::size_t rebound = loaded.RebindAnchorsToEntities(current_map_->entities, &rebind_notes);

        current_patch_ = std::move(loaded);
        current_patch_path_ = p;
        patch_history_.Reset(current_patch_, "Loaded patch: " + QString::fromStdString(p.filename().string()));
        patch_dirty_ = (rebound > 0);
        if (preview_original_) {
            preview_original_ = false;
            emit previewOriginalModeChanged(false);
            RebuildWorldGeometry(true);
        }

        if (history_dock_) {
            history_dock_->SyncFromHistory(patch_history_);
        }
        RebuildActiveEntities(false);

        if (rebound > 0) {
            emit statusMessageRequested(
                QString("Loaded patch & rebound %1 anchor(s) by (classname, origin) — Ctrl+S to update")
                    .arg(rebound),
                6000);
        } else {
            emit statusMessageRequested("Loaded override patch: " + chosen, 5000);
        }
    } catch (const std::exception& ex) {
        QMessageBox::warning(dialog_parent_, "Load Patch Failed", QString::fromUtf8(ex.what()));
    }
}

void MapDocumentController::ExportCurrentEntFile() {
    if (!current_map_) {
        return;
    }
    const std::string stem = patches::MapOverridePatch::ExtractMapStem(current_map_path_);
    const auto dir = DefaultPatchPathForMap(current_map_path_).parent_path();
    const auto suggested = dir / ((stem.empty() ? std::string("map") : stem) + ".ent");
    if (suggested.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(suggested.parent_path(), ec);
    }

    const QString chosen = QFileDialog::getSaveFileName(
        dialog_parent_, "Export Quake II Entity Lump (.ent)", PathToQString(suggested),
        "Entity File (*.ent);;All Files (*.*)");
    if (chosen.isEmpty()) {
        return;
    }

    try {
        const auto patched = current_patch_.ApplyTo(*current_map_, ActiveGlobalRemapRules());
        patches::MapOverridePatch::SaveEntFile(
            std::filesystem::path(chosen.toStdU16String()), patched.active_entities);
        emit statusMessageRequested("Exported .ent file: " + chosen, 5000);
    } catch (const std::exception& ex) {
        QMessageBox::warning(dialog_parent_, "Export .ent Failed", QString::fromUtf8(ex.what()));
    }
}

void MapDocumentController::ClearCurrentPatch() {
    if (!current_map_ || !current_patch_.HasChanges()) {
        return;
    }

    const auto reply = QMessageBox::question(
        dialog_parent_,
        "Clear Patch Changes",
        "Discard all modified, added and deleted entity overrides for this map?",
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (reply != QMessageBox::Yes) {
        return;
    }

    current_patch_.ClearChanges();
    CommitPatchEdit("Clear all map overrides", false);
    emit statusMessageRequested("Cleared all patch overrides (Ctrl+Z to undo, Ctrl+S to save)", 4000);
}

void MapDocumentController::CommitPatchEdit(
    const QString& history_label,
    bool preserve_selection,
    int force_select_entity) {
    const int sel = (force_select_entity >= 0)
        ? force_select_entity
        : (viewport_ ? viewport_->SelectedEntity() : -1);
    patch_history_.Push(history_label, current_patch_, sel);
    patch_dirty_ = patch_history_.IsDirty();
    RebuildActiveEntities(preserve_selection, force_select_entity);
    if (history_dock_) {
        history_dock_->SyncFromHistory(patch_history_);
    }
}

void MapDocumentController::ApplyHistoryEntry(const PatchHistory::Entry* entry) {
    if (!entry || !current_map_) {
        return;
    }
    current_patch_ = entry->patch;
    patch_dirty_ = patch_history_.IsDirty();
    RebuildActiveEntities(entry->selected_entity >= 0, entry->selected_entity);
    if (history_dock_) {
        history_dock_->SyncFromHistory(patch_history_);
    }
    emit statusMessageRequested("History: " + entry->label, 2500);
}

void MapDocumentController::UndoPatch() {
    if (!preview_original_) {
        ApplyHistoryEntry(patch_history_.Undo());
    }
}

void MapDocumentController::RedoPatch() {
    if (!preview_original_) {
        ApplyHistoryEntry(patch_history_.Redo());
    }
}

void MapDocumentController::JumpToHistoryStep(int index) {
    if (!preview_original_) {
        ApplyHistoryEntry(patch_history_.JumpTo(index));
    }
}

void MapDocumentController::OpenMap(const std::string& virtual_path) {
    if (!vfs_ || !MaybeSaveDirty()) {
        return;
    }

    try {
        const auto bytes = vfs_->ReadBytes(virtual_path);
        if (!bytes) {
            QMessageBox::warning(dialog_parent_, "VFS Error",
                                 QString("Could not read map: %1").arg(QString::fromStdString(virtual_path)));
            return;
        }

        auto parsed = bsp::BspParser::Parse(*bytes);
        const std::string map_prefix = vfs_->FindMountPrefix(virtual_path);
        auto tex_loader = std::make_shared<textures::TextureLoader>(*vfs_, map_prefix);

        current_map_path_ = virtual_path;
        current_map_bytes_ = *bytes;
        current_tex_loader_ = std::move(tex_loader);
        current_map_ = std::move(parsed);

        // Загрузка патча сущностей
        current_patch_ = patches::MapOverridePatch{};
        current_patch_.map_name = patches::MapOverridePatch::ExtractMapStem(virtual_path);
        current_patch_.source_virtual_path = virtual_path;
        current_patch_path_ = DefaultPatchPathForMap(virtual_path);
        patch_dirty_ = false;
        preview_original_ = false;
        emit previewOriginalModeChanged(false);

        bool auto_loaded_patch = false;
        std::size_t rebound = 0;
        if (std::filesystem::exists(current_patch_path_)) {
            try {
                auto loaded = patches::MapOverridePatch::LoadFromFile(current_patch_path_);
                if (loaded.map_name.empty()) loaded.map_name = current_patch_.map_name;
                if (loaded.source_virtual_path.empty()) loaded.source_virtual_path = virtual_path;
                std::vector<std::string> rebind_notes;
                rebound = loaded.RebindAnchorsToEntities(current_map_->entities, &rebind_notes);
                current_patch_ = std::move(loaded);
                auto_loaded_patch = true;
            } catch (const std::exception& ex) {
                emit statusMessageRequested(
                    QString("Failed to auto-load override patch: %1").arg(QString::fromUtf8(ex.what())), 5000);
            }
        }

        // Загрузка патча текстур карты
        current_tex_patch_ = patches::MapTextureOverridePatch{};
        current_tex_patch_.map_name = current_patch_.map_name;
        current_tex_patch_.source_virtual_path = virtual_path;
        current_tex_patch_path_ = DefaultTexPatchPathForMap(virtual_path);
        tex_patch_dirty_ = false;
        if (std::filesystem::exists(current_tex_patch_path_)) {
            try {
                auto loaded_tex = patches::MapTextureOverridePatch::LoadFromFile(current_tex_patch_path_);
                if (loaded_tex.map_name.empty()) loaded_tex.map_name = current_patch_.map_name;
                if (loaded_tex.source_virtual_path.empty()) loaded_tex.source_virtual_path = virtual_path;
                current_tex_patch_ = std::move(loaded_tex);
            } catch (const std::exception& ex) {
                emit statusMessageRequested(
                    QString("Failed to auto-load texture patch: %1").arg(QString::fromUtf8(ex.what())), 5000);
            }
        }

        patch_history_.Reset(
            current_patch_,
            auto_loaded_patch ? "Loaded map + patch" : "Initial map");
        if (rebound > 0) {
            patch_dirty_ = true;
        }
        if (history_dock_) {
            history_dock_->SyncFromHistory(patch_history_);
        }

        RebuildWorldGeometry(false);
        RebuildActiveEntities(false);
        ResetCameraToStart();

        if (texture_dock_) {
            texture_dock_->SetMapContext(
                &(*current_map_), current_tex_loader_,
                ActiveGlobalTexRules(), &current_tex_patch_,
                preview_original_, prefer_hd_textures_);
        }

        if (rebound > 0) {
            emit statusMessageRequested(
                QString("Auto-loaded patch & rebound %1 anchor(s) by (classname, origin) — Ctrl+S to update")
                    .arg(rebound),
                6000);
        } else if (auto_loaded_patch) {
            emit statusMessageRequested(
                "Auto-loaded override patch: " + PathToQString(current_patch_path_), 5000);
        }
    } catch (const std::exception& ex) {
        QMessageBox::warning(dialog_parent_, "BSP Load Failed", QString::fromUtf8(ex.what()));
    }
}

void MapDocumentController::RebuildWorldGeometry(bool preserve_face_selection) {
    if (!current_map_ || !current_tex_loader_ || !viewport_) {
        return;
    }

    auto geom = bsp::BspMeshBuilder::Build(
        *current_map_,
        bsp::MeshBuildOptions{},
        [loader = current_tex_loader_](std::string_view tex_name) {
            return loader->ResolveBaseSize(tex_name);
        },
        preview_original_ ? nullptr : &current_tex_patch_,
        preview_original_ ? nullptr : ActiveGlobalTexRules());

    current_bounds_min_ = geom.bounds_min;
    current_bounds_max_ = geom.bounds_max;
    current_map_tris_ = geom.indices.size() / 3;
    current_map_batches_ = geom.batches.size();

    viewport_->SetWorldGeometry(
        std::move(geom), current_tex_loader_, prefer_hd_textures_, preserve_face_selection);
}

void MapDocumentController::RebuildActiveEntities(bool preserve_selection, int force_select_entity) {
    if (!current_map_ || !vfs_ || !viewport_) {
        return;
    }

    if (preview_original_) {
        patches::AppliedEntitySet orig;
        orig.active_entities = current_map_->entities;
        for (const auto& e : orig.active_entities) {
            orig.status_by_index[e.index] = patches::EntityPatchStatus::Unchanged;
        }
        current_applied_ = std::move(orig);
    } else {
        current_applied_ = current_patch_.ApplyTo(*current_map_, ActiveGlobalRemapRules());
    }

    std::size_t conditional_total = 0;
    std::size_t hidden_by_sim = 0;
    if (world_sim_dock_) {
        world_sim_dock_->InspectMapEntities(current_applied_.active_entities);
        for (const auto& ent : current_applied_.active_entities) {
            if (const auto cond = ent.FindProperty(DEQ_KEY_SPAWN_IF); cond && !cond->empty()) {
                ++conditional_total;
            }
        }
    }

    std::vector<bsp::Entity> displayed_entities;
    if (!preview_original_ && world_sim_dock_ && world_sim_dock_->IsSimulationActive()) {
        const auto& sim_state = world_sim_dock_->State();
        displayed_entities.reserve(current_applied_.active_entities.size());
        for (const auto& ent : current_applied_.active_entities) {
            bool keep = true;
            if (const auto cond = ent.FindProperty(DEQ_KEY_SPAWN_IF); cond && !cond->empty()) {
                if (!sim_state.EvaluateCondition(*cond)) {
                    keep = false;
                }
            }
            if (keep) {
                if (const auto nid = ent.FindProperty(DEQ_KEY_NPC_ID); nid && !nid->empty()) {
                    if (const auto* st = sim_state.FindNpc(*nid); st && st->dead) {
                        keep = false;
                    }
                }
            }
            if (keep) {
                displayed_entities.push_back(ent);
            } else {
                ++hidden_by_sim;
            }
        }
    } else {
        displayed_entities = current_applied_.active_entities;
    }

    if (world_sim_dock_) {
        world_sim_dock_->SetHiddenCountInfo(hidden_by_sim, conditional_total);
    }

    viewport_->SetSkybox(ExtractSkyboxConfig(displayed_entities));

    auto graph = bsp::EntityLogicGraph::Build(*current_map_, displayed_entities);
    current_links_count_ = graph.links.size();
    current_broken_links_count_ = graph.broken_links.size();

    auto boxes = entity_defs_.BuildEntityBoxes(*current_map_, displayed_entities);
    const std::string map_prefix = vfs_->FindMountPrefix(current_map_path_);

    const bool keep_sel = preserve_selection || (force_select_entity >= 0);
    if (inspector_dock_) {
        inspector_dock_->SetSceneState(
            current_applied_, graph, entity_defs_, preview_original_, keep_sel);
    }
    viewport_->SetLogicGraph(std::move(graph));
    viewport_->SetEntityScene(
        vfs_, map_prefix, std::move(boxes), current_applied_.status_by_index, keep_sel);

    if (force_select_entity >= 0) {
        viewport_->SetSelectedEntity(force_select_entity);
        if (inspector_dock_) {
            inspector_dock_->SelectEntity(force_select_entity);
        }
    }

    RebuildSpawnPoints();
    EmitUiNotifications();
}

void MapDocumentController::HandleEntityModelsUpdated(
    const std::vector<config::EntityBox>& boxes,
    const render::MapEntityLoadSummary& summary) {
    if (inspector_dock_) {
        inspector_dock_->UpdateEntityBoxes(boxes);
    }
    if (!current_map_) {
        return;
    }

    const QString mode_tag = preview_original_
        ? "[ORIGINAL]"
        : ((world_sim_dock_ && world_sim_dock_->IsSimulationActive()) ? "[SIM]" : "[PATCHED]");
    QString stats =
        QString("%1 %2 | %3 tris | Entities: %4 (%5 models, %6 missing) | Links: %7 (%8 broken)")
            .arg(mode_tag)
            .arg(QString::fromStdString(current_map_path_))
            .arg(current_map_tris_)
            .arg(current_applied_.active_entities.size())
            .arg(summary.loaded_entities)
            .arg(summary.missing_entities)
            .arg(current_links_count_)
            .arg(current_broken_links_count_);
    if (!preview_original_ && current_applied_.remapped_count > 0) {
        stats += QString(" | Remapped: %1").arg(current_applied_.remapped_count);
    }
    emit mapStatsUpdated(stats);
}

void MapDocumentController::RebuildSpawnPoints() {
    spawn_points_.clear();
    QStringList labels;
    if (!current_map_) {
        emit spawnPointsUpdated(labels);
        return;
    }

    auto make_spawn = [](QString label, const bsp::Entity& ent) {
        const float yaw = ent.angles ? ent.angles->y : 0.0f;
        return MapSpawnPoint{
            std::move(label),
            *ent.origin + glm::vec3(0.0f, 0.0f, 22.0f),
            yaw
        };
    };

    const auto& ents = current_applied_.active_entities;

    for (const auto& ent : ents) {
        if (ent.classname == "info_player_start" && ent.origin && !ent.FindProperty(DEQ_KEY_TARGETNAME)) {
            const QString id = patches::MapOverridePatch::IsAddedEntityIndex(ent.index)
                ? QString("+%1").arg(ent.index - patches::kAddedEntityIndexBase)
                : QString("#%1").arg(ent.index);
            spawn_points_.push_back(make_spawn(QString("Start (initial) %1").arg(id), ent));
        }
    }

    for (const auto& ent : ents) {
        if (ent.classname == "info_player_start" && ent.origin) {
            if (const auto tn = ent.FindProperty(DEQ_KEY_TARGETNAME)) {
                spawn_points_.push_back(make_spawn(
                    QString("Return: %1 (#%2)")
                        .arg(QString::fromUtf8(tn->data(), static_cast<qsizetype>(tn->size())))
                        .arg(ent.index),
                    ent));
            }
        }
    }

    int dm_num = 1;
    for (const auto& ent : ents) {
        if ((ent.classname == "info_player_coop" || ent.classname == "info_player_deathmatch") && ent.origin) {
            spawn_points_.push_back(make_spawn(
                QString("%1 #%2").arg(QString::fromStdString(ent.classname)).arg(dm_num++), ent));
        }
    }

    labels.reserve(static_cast<qsizetype>(spawn_points_.size()));
    for (const auto& sp : spawn_points_) {
        labels.push_back(sp.label);
    }
    emit spawnPointsUpdated(labels);
}

void MapDocumentController::JumpToSpawnIndex(int index) {
    if (!viewport_ || index < 0 || static_cast<std::size_t>(index) >= spawn_points_.size()) {
        return;
    }
    const auto& sp = spawn_points_[static_cast<std::size_t>(index)];
    viewport_->SetCameraPose(sp.eye_position, sp.yaw_deg, 0.0f);
}

void MapDocumentController::ResetCameraToStart() {
    if (!viewport_) {
        return;
    }
    if (!spawn_points_.empty()) {
        JumpToSpawnIndex(0);
        return;
    }
    const glm::vec3 center = (current_bounds_min_ + current_bounds_max_) * 0.5f;
    viewport_->SetCameraPose(center, 0.0f, -15.0f);
}

const bsp::Entity* MapDocumentController::FindBaseEntity(int entity_index) const noexcept {
    if (!current_map_ || entity_index < 0 || patches::MapOverridePatch::IsAddedEntityIndex(entity_index)) {
        return nullptr;
    }
    for (const auto& e : current_map_->entities) {
        if (e.index == entity_index) {
            return &e;
        }
    }
    return nullptr;
}

const bsp::Entity* MapDocumentController::FindActiveEntity(int entity_index) const noexcept {
    if (entity_index < 0) {
        return nullptr;
    }
    for (const auto& e : current_applied_.active_entities) {
        if (e.index == entity_index) {
            return &e;
        }
    }
    return nullptr;
}

glm::vec3 MapDocumentController::ComputePlacementOriginForClass(
    std::string_view classname,
    bool& out_snapped_to_floor) const {
    const auto def = entity_defs_.Resolve(classname, false);
    return viewport_->ComputePlacementOrigin(def.mins, def.maxs, out_snapped_to_floor);
}

// --- Обработчики правок сущностей ---

void MapDocumentController::OnPropertySetRequested(int entity_index, const QString& key, const QString& value) {
    if (!current_map_ || preview_original_) {
        return;
    }

    const bsp::Entity* base = FindBaseEntity(entity_index);
    bool keep_identical = false;
    if (base && key.compare(QLatin1String(DEQ_KEY_CLASSNAME), Qt::CaseInsensitive) == 0 && ActiveGlobalRemapRules()) {
        if (const auto* rule = ActiveGlobalRemapRules()->FindRule(base->classname, current_patch_.map_name)) {
            keep_identical = (rule->action == patches::RemapAction::Replace && !rule->to_classname.empty());
        }
    }

    current_patch_.SetProperty(
        entity_index, base, key.toStdString(), value.toStdString(), keep_identical);
    CommitPatchEdit(
        QString("Set %1=\"%2\" (#%3)").arg(key, value).arg(entity_index),
        true, entity_index);
}

void MapDocumentController::OnPropertyRemoveRequested(int entity_index, const QString& key) {
    if (!current_map_ || preview_original_) {
        return;
    }
    current_patch_.RemoveProperty(entity_index, FindBaseEntity(entity_index), key.toStdString());
    CommitPatchEdit(
        QString("Remove %1 (#%2)").arg(key).arg(entity_index),
        true, entity_index);
}

void MapDocumentController::OnNpcDispositionChanged(int entity_index, const QString& disposition) {
    if (!current_map_ || preview_original_ || entity_index <= 0) {
        return;
    }

    const bsp::Entity* base = FindBaseEntity(entity_index);
    const std::string disp_str = disposition.trimmed().toLower().toStdString();

    bool global_sets_disposition = false;
    if (base && ActiveGlobalRemapRules()) {
        if (const auto* rule = ActiveGlobalRemapRules()->FindRule(base->classname, current_patch_.map_name)) {
            global_sets_disposition =
                (rule->action == patches::RemapAction::Replace) &&
                (rule->disposition != patches::NpcDisposition::Default);
        }
    }

    if (disp_str.empty() || disp_str == "default") {
        if (global_sets_disposition) {
            current_patch_.SetProperty(entity_index, base, DEQ_KEY_DISPOSITION, "default");
        } else {
            current_patch_.RemoveProperty(entity_index, base, DEQ_KEY_DISPOSITION);
        }
    } else {
        current_patch_.SetProperty(entity_index, base, DEQ_KEY_DISPOSITION, disp_str);
    }

    CommitPatchEdit(
        QString("NPC disposition=%1 (#%2)").arg(disposition).arg(entity_index),
        true, entity_index);
}

void MapDocumentController::OnNpcImmortalChanged(int entity_index, bool immortal) {
    if (!current_map_ || preview_original_ || entity_index <= 0) {
        return;
    }

    const bsp::Entity* base = FindBaseEntity(entity_index);
    bool global_sets_immortal = false;
    if (base && ActiveGlobalRemapRules()) {
        if (const auto* rule = ActiveGlobalRemapRules()->FindRule(base->classname, current_patch_.map_name)) {
            if (rule->action == patches::RemapAction::Replace) {
                if (const auto it = rule->set_properties.find(DEQ_KEY_IMMORTAL);
                    it != rule->set_properties.end()) {
                    global_sets_immortal = IsTrueString(it->second);
                }
            }
        }
    }

    if (immortal) {
        current_patch_.SetProperty(entity_index, base, DEQ_KEY_IMMORTAL, "1");
    } else if (global_sets_immortal) {
        current_patch_.SetProperty(entity_index, base, DEQ_KEY_IMMORTAL, "0");
    } else {
        current_patch_.RemoveProperty(entity_index, base, DEQ_KEY_IMMORTAL);
    }

    CommitPatchEdit(
        QString("NPC immortal=%1 (#%2)").arg(immortal ? "1" : "0").arg(entity_index),
        true, entity_index);
}

void MapDocumentController::OnCreateDialogueTemplateRequested(int entity_index, const QString& suggested_id) {
    if (!current_map_ || !vfs_ || preview_original_ || entity_index <= 0) {
        return;
    }

    std::string default_id = SanitizeSlug(suggested_id.toStdString());
    if (default_id.empty()) {
        const std::string stem = current_patch_.map_name.empty() ? std::string("map") : current_patch_.map_name;
        default_id = SanitizeSlug(stem + "_npc_" + std::to_string(entity_index));
    }

    bool ok = false;
    const QString input = QInputDialog::getText(
        dialog_parent_,
        "Create / Open Dialogue",
        "Dialogue ID (dialogues/<id>.dlg.json):",
        QLineEdit::Normal,
        QString::fromStdString(default_id),
        &ok);
    if (!ok) {
        return;
    }

    const std::string dlg_id = SanitizeSlug(input.toStdString());
    if (dlg_id.empty()) {
        return;
    }

    const std::filesystem::path out_root = workspace_output_dir_.empty()
        ? (std::filesystem::current_path() / "overrides")
        : workspace_output_dir_;
    const std::filesystem::path dlg_path = out_root / "dialogues" / (dlg_id + ".dlg.json");

    bool created_new = false;
    if (!std::filesystem::exists(dlg_path)) {
        try {
            std::filesystem::create_directories(dlg_path.parent_path());

            nlohmann::json tpl = {
                { "id", dlg_id },
                { "speaker", dlg_id },
                { "start_node", "start" },
                { "nodes", {
                    { "start", {
                        { "text", "Stay sharp, marine. What do you need?" },
                        { "choices", nlohmann::json::array({
                            {
                                { "text", "Join my squad." },
                                { "condition", "!flag:" + dlg_id + "_joined" },
                                { "next", "joined" },
                                { "actions", nlohmann::json::array({
                                    { { "type", "set_flag" }, { "key", dlg_id + "_joined" }, { "value", true } },
                                    { { "type", "set_disposition" }, { "target", "self" }, { "value", "friendly" } },
                                    { { "type", "set_node" }, { "target", "self" }, { "value", "ally" } },
                                    { { "type", "print" }, { "text", dlg_id + " joined your squad." } }
                                }) }
                            },
                            {
                                { "text", "Got spare shells?" },
                                { "condition", "!flag:" + dlg_id + "_ammo" },
                                { "next", "start" },
                                { "actions", nlohmann::json::array({
                                    { { "type", "set_flag" }, { "key", dlg_id + "_ammo" }, { "value", true } },
                                    { { "type", "give_q2_item" }, { "item", "ammo_shells" }, { "count", 10 } },
                                    { { "type", "print" }, { "text", "Received 10 shells." } }
                                }) }
                            },
                            {
                                { "text", "Nothing right now. [Leave]" },
                                { "next", "exit" }
                            }
                        }) }
                    } },
                    { "joined", {
                        { "text", "Right behind you. Lead the way!" },
                        { "choices", nlohmann::json::array({
                            { { "text", "Move out." }, { "next", "exit" } }
                        }) }
                    } },
                    { "ally", {
                        { "text", "Ready for orders, marine." },
                        { "choices", nlohmann::json::array({
                            { { "text", "Stay close." }, { "next", "exit" } }
                        }) }
                    } }
                } }
            };

            std::ofstream out(dlg_path);
            if (!out.is_open()) {
                throw std::runtime_error("Could not write dialogue file: " + dlg_path.string());
            }
            out << tpl.dump(2) << "\n";
            created_new = true;
        } catch (const std::exception& ex) {
            QMessageBox::warning(dialog_parent_, "Create Dialogue Failed", QString::fromUtf8(ex.what()));
            return;
        }
    }

    vfs_->MountOrRefreshDirectory("workspace", out_root, "");
    emit vfsWorkspaceRefreshed();

    const bsp::Entity* base = FindBaseEntity(entity_index);
    const bsp::Entity* active = FindActiveEntity(entity_index);
    current_patch_.SetProperty(entity_index, base, DEQ_KEY_DIALOGUE, dlg_id);
    if (!active || !active->FindProperty(DEQ_KEY_NPC_ID)) {
        current_patch_.SetProperty(entity_index, base, DEQ_KEY_NPC_ID, dlg_id);
    }
    CommitPatchEdit(
        QString("Assign dialogue '%1' (#%2)").arg(QString::fromStdString(dlg_id)).arg(entity_index),
        true, entity_index);

    emit openDialogueInEditorRequested(QString::fromStdString(dlg_id));
    emit statusMessageRequested(
        QString(created_new ? "Created & opened dialogue in Dialogue Editor: %1"
                            : "Assigned & opened dialogue in Dialogue Editor: %1")
            .arg(PathToQString(dlg_path)),
        6000);
}

void MapDocumentController::OnMoveToCameraRequested(int entity_index) {
    if (!current_map_ || !viewport_ || preview_original_ || entity_index <= 0) {
        return;
    }
    const bsp::Entity* active = FindActiveEntity(entity_index);
    const bsp::Entity* base = FindBaseEntity(entity_index);
    const std::string cls = active ? active->classname : std::string{};

    bool snapped = false;
    const glm::vec3 pos = ComputePlacementOriginForClass(cls, snapped);
    const std::string origin_str = FormatQuakeOrigin(pos);
    const std::string yaw_str = FormatQuakeYaw(viewport_->CameraYawDeg());

    current_patch_.SetProperty(entity_index, base, DEQ_KEY_ORIGIN, origin_str);
    current_patch_.SetProperty(entity_index, base, DEQ_KEY_ANGLE, yaw_str);
    current_patch_.RemoveProperty(entity_index, base, DEQ_KEY_ANGLES);
    CommitPatchEdit(
        QString("Move %1 (#%2)").arg(QString::fromStdString(cls)).arg(entity_index),
        true, entity_index);

    emit statusMessageRequested(
        QString(snapped ? "Moved entity onto floor (%1), yaw %2°"
                        : "Moved entity in front of camera (%1, no floor hit), yaw %2°")
            .arg(QString::fromStdString(origin_str))
            .arg(QString::fromStdString(yaw_str)),
        3500);
}

void MapDocumentController::OnSnapToFloorRequested(int entity_index) {
    if (!current_map_ || !viewport_ || preview_original_ || entity_index <= 0) {
        return;
    }
    const bsp::Entity* active = FindActiveEntity(entity_index);
    if (!active || !active->origin) {
        return;
    }
    if (active->brush_model_index.has_value() && *active->brush_model_index > 0) {
        return;
    }

    const std::string cls = active->classname;
    const auto def = entity_defs_.Resolve(cls, false);
    const auto snapped = viewport_->SnapPositionToFloor(*active->origin, def.mins.z, def.maxs.z);
    if (!snapped) {
        emit statusMessageRequested("No BSP floor found directly below this entity", 3500);
        return;
    }

    const bsp::Entity* base = FindBaseEntity(entity_index);
    const std::string origin_str = FormatQuakeOrigin(*snapped);
    current_patch_.SetProperty(entity_index, base, DEQ_KEY_ORIGIN, origin_str);
    CommitPatchEdit(
        QString("Snap %1 to floor (#%2)").arg(QString::fromStdString(cls)).arg(entity_index),
        true, entity_index);

    emit statusMessageRequested(
        QString("Snapped %1 to floor (%2)")
            .arg(QString::fromStdString(cls))
            .arg(QString::fromStdString(origin_str)),
        3500);
}

void MapDocumentController::OnDuplicateEntityRequested(int entity_index) {
    if (!current_map_ || !viewport_ || preview_original_ || entity_index <= 0) {
        return;
    }
    const bsp::Entity* src = FindActiveEntity(entity_index);
    if (!src) {
        return;
    }

    const std::string cls = src->classname;
    bool snapped = false;
    const glm::vec3 pos = ComputePlacementOriginForClass(cls, snapped);
    const std::string origin_str = FormatQuakeOrigin(pos);

    auto props = src->properties;
    bool has_origin = false;
    for (auto& [k, v] : props) {
        if (k == DEQ_KEY_ORIGIN) {
            v = origin_str;
            has_origin = true;
        }
    }
    if (!has_origin) {
        props.emplace_back(DEQ_KEY_ORIGIN, origin_str);
    }

    const int new_idx = current_patch_.AddEntity(std::move(props));
    CommitPatchEdit(
        QString("Duplicate %1 -> +%2")
            .arg(QString::fromStdString(cls))
            .arg(new_idx - patches::kAddedEntityIndexBase),
        true, new_idx);

    emit statusMessageRequested(
        QString(snapped ? "Duplicated %1 onto floor (%2)"
                        : "Duplicated %1 in air (%2, no floor hit)")
            .arg(QString::fromStdString(cls))
            .arg(QString::fromStdString(origin_str)),
        3500);
}

void MapDocumentController::OnDeleteEntityRequested(int entity_index) {
    if (!current_map_ || preview_original_ || entity_index <= 0) {
        return;
    }
    const bsp::Entity* base = FindBaseEntity(entity_index);
    const bsp::Entity* active = FindActiveEntity(entity_index);
    const std::string cls = base ? base->classname : (active ? active->classname : std::string{});
    const std::optional<glm::vec3> orig = base ? base->origin : std::nullopt;
    std::string tn;
    if (base) {
        if (const auto t = base->FindProperty(DEQ_KEY_TARGETNAME); t) {
            tn.assign(*t);
        }
    }

    current_patch_.DeleteEntity(entity_index, cls, orig, tn);
    CommitPatchEdit(
        QString("Delete %1 (#%2)").arg(QString::fromStdString(cls)).arg(entity_index),
        false);
}

void MapDocumentController::OnRevertEntityRequested(int entity_index) {
    if (!current_map_ || preview_original_ || entity_index < 0) {
        return;
    }
    const bool was_added = patches::MapOverridePatch::IsAddedEntityIndex(entity_index);
    current_patch_.RevertEntity(entity_index);
    CommitPatchEdit(
        QString("Revert #%1").arg(entity_index),
        !was_added,
        was_added ? -1 : entity_index);
}

void MapDocumentController::OnRestoreDeletedEntityRequested(int entity_index) {
    if (!current_map_ || preview_original_ || entity_index < 0) {
        return;
    }
    current_patch_.RestoreDeletedEntity(entity_index);
    CommitPatchEdit(
        QString("Restore deleted #%1").arg(entity_index),
        true, entity_index);
}

void MapDocumentController::OnAddEntityAtCameraRequested(const QString& classname) {
    if (!current_map_ || !viewport_ || preview_original_) {
        return;
    }
    const std::string cls = classname.toStdString();
    bool snapped = false;
    const glm::vec3 pos = ComputePlacementOriginForClass(cls, snapped);
    const std::string origin_str = FormatQuakeOrigin(pos);

    std::vector<std::pair<std::string, std::string>> props = {
        { DEQ_KEY_CLASSNAME, cls },
        { DEQ_KEY_ORIGIN,    origin_str },
        { DEQ_KEY_ANGLE,     FormatQuakeYaw(viewport_->CameraYawDeg()) }
    };
    const int new_idx = current_patch_.AddEntity(std::move(props));
    CommitPatchEdit(
        QString("Add %1 (+%2)")
            .arg(classname)
            .arg(new_idx - patches::kAddedEntityIndexBase),
        true, new_idx);

    emit statusMessageRequested(
        QString(snapped ? "Added %1 onto floor (%2)"
                        : "Added %1 in front of camera (%2, no floor hit)")
            .arg(classname)
            .arg(QString::fromStdString(origin_str)),
        3500);
}

// --- Двухслойный патчинг текстур (Слой 1 + Слой 2 + Экспорт в мод) ---

bool MapDocumentController::SaveTexturePatches() {
    if (!current_map_) {
        return false;
    }
    try {
        const auto global_path = DefaultTexRemapRulesPath();
        if (global_tex_rules_.HasRules() || std::filesystem::exists(global_path)) {
            global_tex_rules_.SaveToFile(global_path);
        }
        const auto map_path = current_tex_patch_path_.empty()
            ? DefaultTexPatchPathForMap(current_map_path_)
            : current_tex_patch_path_;
        if (current_tex_patch_.HasChanges() || std::filesystem::exists(map_path)) {
            current_tex_patch_.SaveToFile(map_path);
            current_tex_patch_path_ = map_path;
        }
        tex_patch_dirty_ = false;
        EmitUiNotifications();
        emit statusMessageRequested("Saved texture patches (JSON)", 4000);
        return true;
    } catch (const std::exception& ex) {
        QMessageBox::warning(dialog_parent_, "Save Texture Patch Failed", QString::fromUtf8(ex.what()));
        return false;
    }
}

void MapDocumentController::ExportTexturesToMod() {
    if (!current_map_ || !vfs_ || !current_tex_loader_) {
        return;
    }

    SaveTexturePatches();

    const std::filesystem::path out_root = workspace_output_dir_.empty()
        ? (std::filesystem::current_path() / "overrides")
        : workspace_output_dir_;

    QApplication::setOverrideCursor(Qt::WaitCursor);
    try {
        const auto rep = patches::BspTextureExporter::ExportToMod(
            *vfs_,
            *current_tex_loader_,
            out_root,
            ActiveGlobalTexRules(),
            &current_tex_patch_,
            current_map_bytes_,
            current_patch_.map_name,
            prefer_hd_textures_);
        QApplication::restoreOverrideCursor();

        vfs_->MountOrRefreshDirectory("workspace", out_root, "");
        emit vfsWorkspaceRefreshed();
        emit hotReloadRequested("Exported patched textures & BSP");

        QString msg = QString(
            "Texture export complete!<br><br>"
            "<b>Output mod folder:</b> %1<br>"
            "<b>Global overrides exported:</b> %2 (.png + .wal)<br>"
            "<b>Map/Face aliases exported:</b> %3 (.png + .wal)<br>"
            "<b>Patched texinfos / faces:</b> %4 / %5")
            .arg(PathToQString(out_root).toHtmlEscaped())
            .arg(rep.global_textures_exported)
            .arg(rep.map_aliases_exported)
            .arg(rep.patched_texinfos)
            .arg(rep.patched_faces);

        if (rep.bsp_written) {
            msg += QString("<br><b>Patched BSP:</b> %1")
                       .arg(PathToQString(rep.output_bsp_path).toHtmlEscaped());
        }
        if (!rep.warnings.empty()) {
            msg += QString("<br><br><b>Warnings (%1):</b><br>").arg(rep.warnings.size());
            const std::size_t n = std::min<std::size_t>(rep.warnings.size(), 6U);
            for (std::size_t i = 0; i < n; ++i) {
                msg += "• " + QString::fromStdString(rep.warnings[i]).toHtmlEscaped() + "<br>";
            }
        }
        QMessageBox::information(dialog_parent_, "Export Textures to Mod", msg);
        emit statusMessageRequested("Exported textures to mod: " + PathToQString(out_root), 5500);
    } catch (const std::exception& ex) {
        QApplication::restoreOverrideCursor();
        QMessageBox::critical(dialog_parent_, "Export Textures Failed", QString::fromUtf8(ex.what()));
    }
}

void MapDocumentController::OnFaceOverrideApplied(int face_index, const patches::FaceTextureOverride& ov) {
    if (!current_map_ || preview_original_ || face_index < 0) return;
    current_tex_patch_.SetFaceOverride(face_index, ov);
    tex_patch_dirty_ = true;
    RebuildWorldGeometry(true);
    if (texture_dock_) {
        texture_dock_->RefreshPatchState(ActiveGlobalTexRules(), &current_tex_patch_, preview_original_);
    }
    EmitUiNotifications();
}

void MapDocumentController::OnFaceOverrideRemoved(int face_index) {
    if (!current_map_ || preview_original_ || face_index < 0) return;
    current_tex_patch_.RemoveFaceOverride(face_index);
    tex_patch_dirty_ = true;
    RebuildWorldGeometry(true);
    if (texture_dock_) {
        texture_dock_->RefreshPatchState(ActiveGlobalTexRules(), &current_tex_patch_, preview_original_);
    }
    EmitUiNotifications();
}

void MapDocumentController::OnMapTexRemapApplied(
    const QString& original_texture,
    const patches::TextureRemapRule& rule) {
    if (!current_map_ || preview_original_) return;
    current_tex_patch_.SetMapRemap(original_texture.toStdString(), rule);
    tex_patch_dirty_ = true;
    RebuildWorldGeometry(true);
    if (texture_dock_) {
        texture_dock_->RefreshPatchState(ActiveGlobalTexRules(), &current_tex_patch_, preview_original_);
    }
    EmitUiNotifications();
}

void MapDocumentController::OnMapTexRemapRemoved(const QString& original_texture) {
    if (!current_map_ || preview_original_) return;
    current_tex_patch_.RemoveMapRemap(original_texture.toStdString());
    tex_patch_dirty_ = true;
    RebuildWorldGeometry(true);
    if (texture_dock_) {
        texture_dock_->RefreshPatchState(ActiveGlobalTexRules(), &current_tex_patch_, preview_original_);
    }
    EmitUiNotifications();
}

void MapDocumentController::OnGlobalTexRemapApplied(
    const QString& original_texture,
    const patches::TextureRemapRule& rule) {
    if (!current_map_ || preview_original_) return;
    global_tex_rules_.SetRule(original_texture.toStdString(), rule);
    tex_patch_dirty_ = true;
    if (!global_tex_remap_enabled_) {
        global_tex_remap_enabled_ = true;
        if (texture_dock_) texture_dock_->SetGlobalRemapEnabledUi(true);
    }
    RebuildWorldGeometry(true);
    if (texture_dock_) {
        texture_dock_->RefreshPatchState(ActiveGlobalTexRules(), &current_tex_patch_, preview_original_);
    }
    EmitUiNotifications();
}

void MapDocumentController::OnGlobalTexRemapRemoved(const QString& original_texture) {
    if (!current_map_ || preview_original_) return;
    global_tex_rules_.RemoveRule(original_texture.toStdString());
    tex_patch_dirty_ = true;
    RebuildWorldGeometry(true);
    if (texture_dock_) {
        texture_dock_->RefreshPatchState(ActiveGlobalTexRules(), &current_tex_patch_, preview_original_);
    }
    EmitUiNotifications();
}

void MapDocumentController::OnClearMapTexturePatch() {
    if (!current_map_ || preview_original_ || !current_tex_patch_.HasChanges()) return;
    const auto reply = QMessageBox::question(
        dialog_parent_,
        "Clear Map Texture Overrides",
        "Discard all map-level and face-level texture overrides for this map?",
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (reply != QMessageBox::Yes) {
        return;
    }
    current_tex_patch_.Clear();
    tex_patch_dirty_ = true;
    RebuildWorldGeometry(true);
    if (texture_dock_) {
        texture_dock_->RefreshPatchState(ActiveGlobalTexRules(), &current_tex_patch_, preview_original_);
    }
    EmitUiNotifications();
}

} // namespace dequake::app