#include "ModelStudioWidget.hpp"
#include "ModelBaker.hpp"
#include "models/MeshSubdivider.hpp"
#include "models/ModelLoader.hpp"
#include "textures/Palette.hpp"
#include "textures/TextureAtlasPacker.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <sstream>
#include <unordered_set>

#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QMessageBox>
#include <QPixmap>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <nlohmann/json.hpp>

namespace dequake::app {

namespace {

std::string SanitizeIdentifier(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char c : raw) {
        if (std::isalnum(c) || c == '_') {
            out.push_back(static_cast<char>(std::tolower(c)));
        } else {
            out.push_back('_');
        }
    }
    if (out.empty() || std::isdigit(static_cast<unsigned char>(out.front()))) {
        out.insert(out.begin(), '_');
    }
    return out;
}

bool IsSyncedVWeapPath(std::string_view vpath) noexcept {
    const std::string stem = util::ToLowerAscii(util::FileStem(vpath));
    return stem.starts_with("w_") || stem == "weapon";
}

} // namespace

void ModelStudioWidget::SyncBakePanel(bool reset_recipe) {
    if (!bake_panel_) {
        return;
    }

    const auto primary = viewport_->SlotAsset(ModelSlot::Primary);
    const auto upper = viewport_->SlotAsset(ModelSlot::Upper);
    const auto weapon = viewport_->SlotAsset(ModelSlot::Weapon);

    BakeSceneStats stats;
    stats.has_primary = (primary != nullptr);
    stats.has_upper = (upper != nullptr);
    stats.has_weapon = (weapon != nullptr);

    // Используем фактические счётчики после активной тесселяции, чтобы бюджет MD2/MD5 был точным
    stats.body_vertices =
        viewport_->SlotDisplayedVertexCount(ModelSlot::Primary) +
        viewport_->SlotDisplayedVertexCount(ModelSlot::Upper) +
        viewport_->SlotDisplayedVertexCount(ModelSlot::Head);
    stats.body_triangles =
        viewport_->SlotDisplayedTriangleCount(ModelSlot::Primary) +
        viewport_->SlotDisplayedTriangleCount(ModelSlot::Upper) +
        viewport_->SlotDisplayedTriangleCount(ModelSlot::Head);

    if (weapon) {
        stats.weapon_vertices = viewport_->SlotDisplayedVertexCount(ModelSlot::Weapon);
        stats.weapon_triangles = viewport_->SlotDisplayedTriangleCount(ModelSlot::Weapon);
    }

    if (reset_recipe && primary) {
        models::ActorBakeRecipe rec;
        rec.actor_id = models::ActorBakeRecipe::SuggestActorId(primary->source_virtual_path);
        rec.display_name = rec.actor_id;
        rec.tessellation_level = viewport_->TessellationLevel();
        rec.AutoFillAnimations(*primary, upper.get());
        bake_panel_->UpdateSceneContext(primary.get(), upper.get(), stats, &rec);
    } else {
        bake_panel_->UpdateSceneContext(primary.get(), upper.get(), stats, nullptr);
    }
}

models::ActorBakeRecipe ModelStudioWidget::BuildRecipeFromCurrentScene() const {
    models::ActorBakeRecipe rec;

    if (const auto a = viewport_->SlotAsset(ModelSlot::Primary)) {
        rec.primary_path = a->source_virtual_path;
        rec.actor_id = models::ActorBakeRecipe::SuggestActorId(a->source_virtual_path);
        if (vfs_) {
            const auto ext_dirs =
                models::ModelLoader::ResolveExternalSearchDirs(*vfs_, a->source_virtual_path);
            rec.extra_skin_dirs = ext_dirs.skin_dirs;
            rec.extra_weapon_dirs = ext_dirs.weapon_dirs;
        }
    }
    if (const auto a = viewport_->SlotAsset(ModelSlot::Upper))  rec.upper_path  = a->source_virtual_path;
    if (const auto a = viewport_->SlotAsset(ModelSlot::Head))   rec.head_path   = a->source_virtual_path;
    if (const auto a = viewport_->SlotAsset(ModelSlot::Weapon)) rec.weapon_path = a->source_virtual_path;

    rec.primary_skin_path = CurrentSlotSkinPath(ModelSlot::Primary);
    rec.upper_skin_path   = CurrentSlotSkinPath(ModelSlot::Upper);
    rec.head_skin_path    = CurrentSlotSkinPath(ModelSlot::Head);
    rec.weapon_skin_path  = CurrentSlotSkinPath(ModelSlot::Weapon);

    const auto head_att = viewport_->SlotAttachmentOf(ModelSlot::Head);
    rec.head_joint = head_att.joint_name;
    rec.head_offset = head_att.local_offset;

    const auto wep_att = viewport_->SlotAttachmentOf(ModelSlot::Weapon);
    rec.weapon_joint = wep_att.joint_name;
    rec.weapon_offset = wep_att.local_offset;

    rec.scale = viewport_->ModelScale();
    rec.z_offset = viewport_->ModelZOffset();
    rec.yaw_offset_deg = viewport_->ModelYawOffset();
    rec.studio_floor_z = viewport_->FloorZ();
    rec.tessellation_level = viewport_->TessellationLevel();

    if (bake_panel_) {
        bake_panel_->FillRecipeFromUi(rec);
    }
    if (rec.actor_id.empty()) {
        rec.actor_id = "custom_actor";
    }
    return rec;
}

void ModelStudioWidget::OnAutoFitQ2Box() {
    glm::vec3 bmin(0.0f);
    glm::vec3 bmax(0.0f);
    if (!viewport_->ComputeAssembledLocalBounds(bmin, bmax)) {
        return;
    }

    const auto est = models::ActorBakeRecipe::EstimateQ2Calibration(bmin, bmax, viewport_->FloorZ());
    scale_spin_->setValue(est.scale);
    z_offset_spin_->setValue(est.z_offset);
    viewport_->FrameCameraToScene();

    emit statusMessageRequested(
        QString("Auto-Fit Q2 Box: scale=%1, z_offset=%2")
            .arg(est.scale, 0, 'f', 3)
            .arg(est.z_offset, 0, 'f', 1));
}

void ModelStudioWidget::OnAutoFillBakeClips() {
    auto primary = viewport_->SlotAsset(ModelSlot::Primary);
    if (!primary) {
        return;
    }
    const auto upper = viewport_->SlotAsset(ModelSlot::Upper);

    // Для Quake 4 (.md5mesh) автоматически находим и догружаем нужные внешние .md5anim
    int loaded_md5_count = 0;
    if (vfs_ && primary->format == models::ModelFormat::Md5) {
        const auto all_anims = models::ModelLoader::FindExternalMd5Animations(*vfs_, primary->source_virtual_path);
        if (!all_anims.empty()) {
            const std::string prefix = vfs_->FindMountPrefix(primary->source_virtual_path);
            std::vector<std::string> used_pain;
            std::vector<std::string> used_death;
            std::unordered_set<std::string> loaded_stems;
            for (const auto& c : primary->animations) {
                loaded_stems.insert(util::ToLowerAscii(c.name));
            }

            for (std::size_t i = 0; i < models::kActorAnimSlotCount; ++i) {
                const auto slot = static_cast<models::ActorAnimSlot>(i);
                const auto& avoid = (slot == models::ActorAnimSlot::Pain1 || slot == models::ActorAnimSlot::Pain2)
                                        ? used_pain
                                        : ((slot == models::ActorAnimSlot::Death1 || slot == models::ActorAnimSlot::Death2)
                                               ? used_death
                                               : std::vector<std::string>{});

                const std::string chosen =
                    models::ActorBakeRecipe::PickBestExternalMd5Anim(slot, all_anims, avoid);
                if (chosen.empty()) {
                    continue;
                }
                if (slot == models::ActorAnimSlot::Pain1 || slot == models::ActorAnimSlot::Pain2) {
                    used_pain.push_back(chosen);
                } else if (slot == models::ActorAnimSlot::Death1 || slot == models::ActorAnimSlot::Death2) {
                    used_death.push_back(chosen);
                }

                const std::string stem_lower = util::ToLowerAscii(util::FileStem(chosen));
                if (!loaded_stems.insert(stem_lower).second) {
                    continue;
                }

                try {
                    if (auto clip = models::ModelLoader::LoadExternalMd5Animation(
                            *vfs_, primary->source_virtual_path, chosen, prefix)) {
                        primary->animations.push_back(std::move(*clip));
                        ++loaded_md5_count;
                    }
                } catch (...) {}
            }

            if (loaded_md5_count > 0) {
                RefreshAnimationControls();
            }
        }
    }

    auto rec = BuildRecipeFromCurrentScene();
    rec.AutoFillAnimations(*primary, upper.get());
    SyncBakePanel(false);
    bake_panel_->ApplyRecipeToUi(rec);

    if (loaded_md5_count > 0) {
        emit statusMessageRequested(
            QString("Auto-filled 8 animation states (loaded %1 external .md5anim clip(s))").arg(loaded_md5_count));
    } else {
        emit statusMessageRequested("Auto-filled 8 animation states from loaded clips");
    }
}

void ModelStudioWidget::OnPreviewBakeSlot(models::ActorAnimSlot slot) {
    if (!bake_panel_) {
        return;
    }

    const auto primary = viewport_->SlotAsset(ModelSlot::Primary);
    if (!primary) {
        return;
    }

    const auto mapping = bake_panel_->MappingForSlot(slot);
    if (mapping.primary_clip.empty()) {
        emit statusMessageRequested(
            QString("No clip assigned for %1").arg(ToQString(models::ActorAnimSlotLabel(slot))));
        return;
    }

    const int p_idx = FindClipIndexByName(*primary, mapping.primary_clip);
    if (p_idx >= 0) {
        const int combo_idx = primary_clip_combo_->findData(p_idx);
        if (combo_idx >= 0) {
            QSignalBlocker b(primary_clip_combo_);
            primary_clip_combo_->setCurrentIndex(combo_idx);
        }
        viewport_->SetSlotClip(ModelSlot::Primary, p_idx);
    }

    if (const auto upper = viewport_->SlotAsset(ModelSlot::Upper); upper && !mapping.upper_clip.empty()) {
        const int u_idx = FindClipIndexByName(*upper, mapping.upper_clip);
        if (u_idx >= 0) {
            const int combo_idx = upper_clip_combo_->findData(u_idx);
            if (combo_idx >= 0) {
                QSignalBlocker b(upper_clip_combo_);
                upper_clip_combo_->setCurrentIndex(combo_idx);
            }
            viewport_->SetSlotClip(ModelSlot::Upper, u_idx);
        }
    }

    {
        QSignalBlocker bl(loop_check_);
        loop_check_->setChecked(mapping.loop);
    }
    viewport_->SetLooping(mapping.loop);
    viewport_->SetPlaying(true);

    emit statusMessageRequested(
        QString("Previewing %1: %2%3")
            .arg(ToQString(models::ActorAnimSlotLabel(slot)))
            .arg(QString::fromStdString(mapping.primary_clip))
            .arg(mapping.upper_clip.empty() ? QString{} : QString(" + " + QString::fromStdString(mapping.upper_clip))));
}

void ModelStudioWidget::OnUseCurrentFrameForFire() {
    if (!bake_panel_) {
        return;
    }
    const auto info = viewport_->CurrentPlaybackInfo();
    const auto atk = bake_panel_->MappingForSlot(models::ActorAnimSlot::Attack);
    if (info.clip_frame_count <= 1 || atk.target_frames <= 1) {
        bake_panel_->SetAttackFireFrame(0);
        return;
    }

    const int local = std::max(0, info.current_frame - info.clip_start_frame);
    const double t = static_cast<double>(local) / static_cast<double>(info.clip_frame_count - 1);
    const int mapped = static_cast<int>(std::lround(t * static_cast<double>(atk.target_frames - 1)));
    bake_panel_->SetAttackFireFrame(mapped);

    emit statusMessageRequested(QString("Set Attack fire frame to %1 / %2").arg(mapped).arg(atk.target_frames - 1));
}

void ModelStudioWidget::OnSaveBakeRecipe() {
    if (!viewport_->SlotAsset(ModelSlot::Primary)) {
        return;
    }

    const auto recipe = BuildRecipeFromCurrentScene();
    const std::filesystem::path base_dir = workspace_output_dir_.empty()
                                               ? (std::filesystem::current_path() / "recipes")
                                               : (workspace_output_dir_ / "recipes");
    std::error_code ec;
    std::filesystem::create_directories(base_dir, ec);

    const auto suggested = base_dir / (recipe.actor_id + ".dqrecipe.json");
    const QString chosen = QFileDialog::getSaveFileName(
        this,
        "Save Actor Bake Recipe",
        PathToQString(suggested),
        "Dequake Actor Recipe (*.dqrecipe.json *.json)");
    if (chosen.isEmpty()) {
        return;
    }

    try {
        recipe.SaveToFile(std::filesystem::path(chosen.toStdU16String()));
        emit statusMessageRequested("Saved bake recipe: " + chosen, 5000);
    } catch (const std::exception& ex) {
        QMessageBox::warning(this, "Save Recipe Failed", QString::fromUtf8(ex.what()));
    }
}

void ModelStudioWidget::OnLoadBakeRecipe() {
    if (!vfs_) {
        return;
    }

    const std::filesystem::path start_dir = workspace_output_dir_.empty()
                                                ? (std::filesystem::current_path() / "recipes")
                                                : (workspace_output_dir_ / "recipes");
    const QString chosen = QFileDialog::getOpenFileName(
        this,
        "Load Actor Bake Recipe",
        std::filesystem::exists(start_dir) ? PathToQString(start_dir) : QString{},
        "Dequake Actor Recipe (*.dqrecipe.json *.json);;All Files (*.*)");
    if (chosen.isEmpty()) {
        return;
    }

    try {
        const auto recipe = models::ActorBakeRecipe::LoadFromFile(std::filesystem::path(chosen.toStdU16String()));
        if (recipe.primary_path.empty()) {
            QMessageBox::warning(this, "Invalid Recipe", "Recipe has no primary model path.");
            return;
        }

        ClearHeadVariantCombo();
        ClearWeaponVariantCombo();
        markers_.clear();
        RebuildMarkersTable();

        viewport_->SetTessellationLevel(0);
        viewport_->BeginBatchUpdate();
        viewport_->ClearAllSlots();

        const bool ok = LoadModelIntoSlot(ModelSlot::Primary, recipe.primary_path, false, {}, true);
        if (ok) {
            if (!recipe.upper_path.empty() && vfs_->Exists(recipe.upper_path)) {
                LoadModelIntoSlot(ModelSlot::Upper, recipe.upper_path, false, {}, true);
            }
            if (!recipe.head_path.empty() && vfs_->Exists(recipe.head_path)) {
                LoadModelIntoSlot(ModelSlot::Head, recipe.head_path, false,
                                  SlotAttachment{ recipe.head_joint, recipe.head_offset, false }, true);
            }
            if (!recipe.weapon_path.empty() && vfs_->Exists(recipe.weapon_path)) {
                const bool sync_wep = recipe.weapon_joint.empty() && IsSyncedVWeapPath(recipe.weapon_path);
                LoadModelIntoSlot(ModelSlot::Weapon, recipe.weapon_path, false,
                                  SlotAttachment{ recipe.weapon_joint, recipe.weapon_offset, sync_wep }, true);
            }

            if (auto primary = viewport_->SlotAsset(ModelSlot::Primary);
                primary && primary->format == models::ModelFormat::Md5) {
                const auto all_anims = models::ModelLoader::FindExternalMd5Animations(*vfs_, primary->source_virtual_path);
                const std::string prefix = vfs_->FindMountPrefix(primary->source_virtual_path);
                for (const auto& m : recipe.anims) {
                    if (m.primary_clip.empty() || FindClipIndexByName(*primary, m.primary_clip) >= 0) {
                        continue;
                    }
                    for (const auto& ap : all_anims) {
                        if (util::EqualsIgnoreCase(util::FileStem(ap), m.primary_clip)) {
                            try {
                                if (auto clip = models::ModelLoader::LoadExternalMd5Animation(
                                        *vfs_, primary->source_virtual_path, ap, prefix)) {
                                    primary->animations.push_back(std::move(*clip));
                                }
                            } catch (...) {}
                            break;
                        }
                    }
                }
            }
        }

        viewport_->EndBatchUpdate(true);

        if (ok) {
            RefreshWeaponVariantList(false, false);

            SelectSlotSkinByPath(ModelSlot::Primary, recipe.primary_skin_path);
            SelectSlotSkinByPath(ModelSlot::Upper, recipe.upper_skin_path);
            SelectSlotSkinByPath(ModelSlot::Head, recipe.head_skin_path);
            SelectSlotSkinByPath(ModelSlot::Weapon, recipe.weapon_skin_path);

            scale_spin_->setValue(recipe.scale);
            z_offset_spin_->setValue(recipe.z_offset);
            yaw_spin_->setValue(recipe.yaw_offset_deg);

            OnTessellationLevelChanged(recipe.tessellation_level);
            RefreshSlotInfoUi();
            RefreshAnimationControls();
            RefreshExternalMd5List();
            SyncBakePanel(false);
            bake_panel_->ApplyRecipeToUi(recipe);
            OnPreviewBakeSlot(models::ActorAnimSlot::Stand);

            emit statusMessageRequested("Loaded bake recipe: " + chosen, 5000);
        }
    } catch (const std::exception& ex) {
        QMessageBox::warning(this, "Load Recipe Failed", QString::fromUtf8(ex.what()));
    }
}

void ModelStudioWidget::OnBakeMd2() {
    if (!vfs_ || !viewport_->SlotAsset(ModelSlot::Primary)) {
        return;
    }

    auto recipe = BuildRecipeFromCurrentScene();
    const std::filesystem::path default_root = workspace_output_dir_.empty()
                                                   ? (std::filesystem::current_path() / "overrides")
                                                   : workspace_output_dir_;
    std::error_code ec;
    std::filesystem::create_directories(default_root, ec);

    const QString chosen_dir = QFileDialog::getExistingDirectory(
        this,
        "Select Mod / Overrides Output Directory (models/dequake/<actor_id> will be created inside)",
        PathToQString(default_root));
    if (chosen_dir.isEmpty()) {
        return;
    }

    render::BakePreloadedScene preloaded;
    preloaded.primary = viewport_->SlotAsset(ModelSlot::Primary);
    preloaded.upper   = viewport_->SlotAsset(ModelSlot::Upper);
    preloaded.head    = viewport_->SlotAsset(ModelSlot::Head);
    preloaded.weapon  = viewport_->SlotAsset(ModelSlot::Weapon);

    auto loader_for = [&](const std::shared_ptr<const models::ModelAsset>& a)
        -> std::shared_ptr<textures::TextureLoader> {
        return a ? GetOrCreateTextureLoader(vfs_->FindMountPrefix(a->source_virtual_path)) : nullptr;
    };
    preloaded.primary_tex_loader = loader_for(preloaded.primary);
    preloaded.upper_tex_loader   = loader_for(preloaded.upper);
    preloaded.head_tex_loader    = loader_for(preloaded.head);
    preloaded.weapon_tex_loader  = loader_for(preloaded.weapon);

    QApplication::setOverrideCursor(Qt::WaitCursor);
    try {
        const auto res = render::ModelBaker::BakeActor(
            *vfs_,
            recipe,
            std::filesystem::path(chosen_dir.toStdU16String()),
            &preloaded,
            prefer_hd_textures_);
        QApplication::restoreOverrideCursor();

        const QString skin_ext_label = (recipe.skin_format == models::ActorSkinFormat::TgaRle)
                                           ? "skin.tga + skin.pcx"
                                           : "skin.png + skin.pcx";

        QStringList skin_list;
        for (std::size_t i = 0; i < res.skin_names.size(); ++i) {
            skin_list.push_back(QString("%1:%2").arg(i).arg(QString::fromStdString(res.skin_names[i])));
        }

        QString summary =
            QString("Baked actor <b>%1</b> successfully!<br><br>"
                    "<b>Output folder:</b> %2<br>"
                    "<b>Body MD2:</b> %3 verts, %4 tris, %5 frames (%6 KB)%7<br>"
                    "<b>Skins (%8):</b> %9 (%10, %11 x %11)<br>"
                    "<b>Manifest:</b> actor.dqmodel.json")
                .arg(QString::fromStdString(res.actor_id))
                .arg(PathToQString(res.output_dir).toHtmlEscaped())
                .arg(res.body_stats.final_xyz_vertices)
                .arg(res.body_stats.final_triangles)
                .arg(res.body_stats.final_frames)
                .arg(res.body_stats.file_size_bytes / 1024)
                .arg(res.body_stats.decimated
                         ? (res.body_stats.used_meshoptimizer
                                ? " <i>(decimated via meshoptimizer)</i>"
                                : " <i>(decimated via clustering)</i>")
                         : "")
                .arg(res.body_stats.final_skins)
                .arg(skin_list.join(", ").toHtmlEscaped())
                .arg(skin_ext_label)
                .arg(recipe.atlas_size);

        if (recipe.tessellation_level > 0) {
            const int mult = models::MeshSubdivider::TriangleMultiplier(
                models::MeshSubdivider::ClampLevel(recipe.tessellation_level));
            summary += QString("<br><b>Tessellation:</b> Curved PN-Triangles %1x (%2x tris)")
                           .arg(recipe.tessellation_level)
                           .arg(mult);
        }

        if (res.has_separate_weapon) {
            summary += QString("<br><b>Weapon VWeap MD2:</b> %1 verts, %2 tris (%3 KB)")
            .arg(res.weapon_stats.final_xyz_vertices)
                .arg(res.weapon_stats.final_triangles)
                .arg(res.weapon_stats.file_size_bytes / 1024);
        }

        if (res.has_md5) {
            summary += QString("<br><b>Body MD5:</b> %1 verts, %2 tris, %3 joints, %4 frames (%5 + %6 KB)")
            .arg(res.body_md5_stats.vertex_count)
                .arg(res.body_md5_stats.triangle_count)
                .arg(res.body_md5_stats.joint_count)
                .arg(res.body_md5_stats.frame_count)
                .arg(res.body_md5_stats.mesh_file_bytes / 1024)
                .arg(res.body_md5_stats.anim_file_bytes / 1024);
        }
        if (res.has_weapon_md5) {
            summary += QString("<br><b>Weapon MD5:</b> %1 verts, %2 tris (%3 + %4 KB)")
            .arg(res.weapon_md5_stats.vertex_count)
                .arg(res.weapon_md5_stats.triangle_count)
                .arg(res.weapon_md5_stats.mesh_file_bytes / 1024)
                .arg(res.weapon_md5_stats.anim_file_bytes / 1024);
        }

        if (!res.warnings.empty()) {
            summary += QString("<br><br><span style='color:#ffb84d;'><b>Notes / Warnings (%1):</b></span><br>")
            .arg(res.warnings.size());
            const std::size_t show_n = std::min<std::size_t>(res.warnings.size(), 6U);
            for (std::size_t i = 0; i < show_n; ++i) {
                summary += "• " + QString::fromStdString(res.warnings[i]).toHtmlEscaped() + "<br>";
            }
        }

        const QString baked_vpath = QString("models/dequake/%1/tris.md2").arg(QString::fromStdString(res.actor_id));
        emit actorBaked(chosen_dir, QString::fromStdString(res.actor_id), baked_vpath);

        QMessageBox box(this);
        box.setIcon(QMessageBox::Information);
        box.setWindowTitle("Bake Complete");
        box.setTextFormat(Qt::RichText);
        box.setText(summary);
        QPushButton* open_baked_btn = box.addButton("Open Baked MD2", QMessageBox::AcceptRole);
        QPushButton* open_md5_btn = res.has_md5
                                        ? box.addButton("Open Baked MD5", QMessageBox::ActionRole)
                                        : nullptr;
        box.addButton(QMessageBox::Ok);
        box.exec();

        if (box.clickedButton() == open_baked_btn) {
            OpenModel(baked_vpath.toStdString());
            viewport_->RefreshSlotMaterials(ModelSlot::Primary, prefer_hd_textures_);
        } else if (open_md5_btn && box.clickedButton() == open_md5_btn) {
            const std::string md5_vpath = "models/dequake/" + res.actor_id + "/md5/tris.md5mesh";
            OpenModel(md5_vpath);
            viewport_->RefreshSlotMaterials(ModelSlot::Primary, prefer_hd_textures_);
        }

        emit statusMessageRequested(
            "Baked actor 'misc_actor_" + QString::fromStdString(res.actor_id) +
                "' -> " + PathToQString(res.body_md2_path),
            6000);
    } catch (const std::exception& ex) {
        QApplication::restoreOverrideCursor();
        QMessageBox::critical(this, "Bake Failed", QString::fromUtf8(ex.what()));
    }
}

void ModelStudioWidget::OnCaptureCurrentSkinVariant() {
    if (!vfs_ || !viewport_->SlotAsset(ModelSlot::Primary)) {
        return;
    }

    const auto cur = BuildRecipeFromCurrentScene();
    const bool has_any_skin =
        !cur.primary_skin_path.empty() ||
        !cur.upper_skin_path.empty() ||
        !cur.head_skin_path.empty() ||
        !cur.weapon_skin_path.empty();

    if (!has_any_skin) {
        QMessageBox::information(
            this,
            "No Active Skin Selected",
            "Select a skin on the Assembly tab before capturing,\n"
            "or use '+ Tint...' to add a color-graded variant for any model.");
        return;
    }

    std::string suggested = "variant";
    if (!cur.primary_skin_path.empty()) {
        suggested = util::FileStem(cur.primary_skin_path);
        for (const std::string_view pref : { std::string_view("lower_"), std::string_view("body_") }) {
            if (suggested.starts_with(pref) && suggested.size() > pref.size()) {
                suggested = suggested.substr(pref.size());
                break;
            }
        }
    }

    bool ok = false;
    const QString label = QInputDialog::getText(
        this,
        "Capture Current .skin Variant",
        "Variant name (for actor.dqmodel.json & Entity Inspector):",
        QLineEdit::Normal,
        QString::fromStdString(suggested),
        &ok);
    if (!ok) {
        return;
    }

    models::ActorSkinVariant var;
    var.name = label.trimmed().toStdString();
    var.primary_skin_path = cur.primary_skin_path;
    var.upper_skin_path   = cur.upper_skin_path;
    var.head_skin_path    = cur.head_skin_path;
    var.weapon_skin_path  = cur.weapon_skin_path;

    bake_panel_->AddSkinVariant(std::move(var));
    emit statusMessageRequested("Added .skin variant to Multi-Skin list", 3500);
}

void ModelStudioWidget::OnPreviewSkinVariant(
    int variant_index,
    const models::ActorSkinVariant& variant) {
    if (!vfs_) {
        return;
    }

    const std::array<std::string, kModelSlotCount> var_skins = {
        variant.primary_skin_path,
        variant.upper_skin_path,
        variant.head_skin_path,
        variant.weapon_skin_path
    };

    for (std::size_t i = 0; i < kModelSlotCount; ++i) {
        const auto slot = static_cast<ModelSlot>(i);
        auto asset = viewport_->SlotAsset(slot);
        if (!asset) {
            continue;
        }

        std::string target_skin;
        if (variant_index > 0 && !var_skins[i].empty()) {
            target_skin = var_skins[i];
        } else {
            const auto& ui = slot_ui_[i];
            const int cur_idx = ui.skin_combo ? ui.skin_combo->currentIndex() : -1;
            if (cur_idx >= 0 && static_cast<std::size_t>(cur_idx) < ui.skin_options.size()) {
                target_skin = ui.skin_options[static_cast<std::size_t>(cur_idx)].virtual_path;
            }
        }

        if (!target_skin.empty() &&
            models::ModelLoader::ApplySkinOption(*vfs_, *asset, target_skin)) {
            viewport_->RefreshSlotMaterials(slot, prefer_hd_textures_);
        }
    }

    if (variant_index <= 0) {
        viewport_->ResetPreviewColorGrade();
    } else {
        viewport_->SetPreviewColorGrade(variant.tint_rgb, variant.saturation);
    }
}

void ModelStudioWidget::OnRenderPortrait() {
    if (!vfs_ || !viewport_->SlotAsset(ModelSlot::Primary)) {
        return;
    }

    std::string default_id = bake_panel_->CurrentActorId();
    if (default_id.empty()) {
        default_id = models::ActorBakeRecipe::SuggestActorId(
            viewport_->SlotAsset(ModelSlot::Primary)->source_virtual_path);
    }

    const std::filesystem::path default_root = workspace_output_dir_.empty()
                                                   ? (std::filesystem::current_path() / "overrides")
                                                   : workspace_output_dir_;

    QDialog dlg(this);
    dlg.setWindowTitle("Render Dialogue Portrait (pics/dequake/portraits/)");
    auto* main_layout = new QVBoxLayout(&dlg);

    auto* hint = new QLabel(
        "Frame the character's head/bust in the 3D viewport before saving.\n"
        "Grid, axes, skeleton and Q2 hitbox are hidden automatically during capture.",
        &dlg);
    hint->setWordWrap(true);
    main_layout->addWidget(hint);

    auto* preview_label = new QLabel(&dlg);
    preview_label->setFixedSize(128, 128);
    preview_label->setAlignment(Qt::AlignCenter);
    preview_label->setStyleSheet("QLabel { background: #101318; border: 1px solid #444; }");

    const QImage base_preview = viewport_->CapturePortraitImage(128);

    auto* preview_row = new QHBoxLayout();
    preview_row->addStretch(1);
    preview_row->addWidget(preview_label);
    preview_row->addStretch(1);
    main_layout->addLayout(preview_row);

    auto* form = new QFormLayout();
    auto* id_edit = new QLineEdit(QString::fromStdString(default_id), &dlg);
    form->addRow("Portrait ID:", id_edit);

    auto* size_combo = new QComboBox(&dlg);
    size_combo->addItem("64 x 64 (Standard RPG — recommended)", 64);
    size_combo->addItem("80 x 80 (Large RPG portrait)", 80);
    size_combo->addItem("96 x 96 (XL portrait)", 96);
    form->addRow("Resolution:", size_combo);

    auto* frame_check = new QCheckBox("Add Quake II metallic frame", &dlg);
    frame_check->setChecked(true);
    form->addRow("Border:", frame_check);

    auto* dir_row = new QHBoxLayout();
    auto* dir_edit = new QLineEdit(PathToQString(default_root), &dlg);
    auto* browse_btn = new QPushButton("...", &dlg);
    browse_btn->setFixedWidth(30);
    dir_row->addWidget(dir_edit, 1);
    dir_row->addWidget(browse_btn);
    form->addRow("Mod / Overrides Dir:", dir_row);
    main_layout->addLayout(form);

    auto qimage_to_rgba = [](const QImage& img) -> textures::RgbaImage {
        textures::RgbaImage rgba;
        rgba.width = static_cast<std::uint32_t>(img.width());
        rgba.height = static_cast<std::uint32_t>(img.height());
        rgba.pixels.resize(static_cast<std::size_t>(rgba.width) * rgba.height * 4U);
        for (int y = 0; y < img.height(); ++y) {
            std::memcpy(
                rgba.pixels.data() + static_cast<std::size_t>(y) * rgba.width * 4U,
                img.constScanLine(y),
                static_cast<std::size_t>(rgba.width) * 4U);
        }
        return rgba;
    };

    auto update_preview = [&]() {
        if (base_preview.isNull()) return;
        const int target_sz = size_combo->currentData().toInt();
        const QImage scaled = base_preview
                                  .scaled(target_sz, target_sz, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                                  .convertToFormat(QImage::Format_RGBA8888);
        textures::RgbaImage rgba = qimage_to_rgba(scaled);
        if (frame_check->isChecked()) {
            const int border = (target_sz >= 80) ? 4 : 3;
            textures::TextureAtlasPacker::ApplyQuake2PortraitFrame(rgba, border);
        }
        QImage out_img(rgba.pixels.data(),
                       static_cast<int>(rgba.width),
                       static_cast<int>(rgba.height),
                       static_cast<int>(rgba.width * 4U),
                       QImage::Format_RGBA8888);
        preview_label->setPixmap(QPixmap::fromImage(
            out_img.copy().scaled(128, 128, Qt::KeepAspectRatio, Qt::FastTransformation)));
    };

    connect(frame_check, &QCheckBox::toggled, &dlg, [&](bool) { update_preview(); });
    connect(size_combo, &QComboBox::currentIndexChanged, &dlg, [&](int) { update_preview(); });
    update_preview();

    connect(browse_btn, &QPushButton::clicked, &dlg, [&]() {
        const QString chosen = QFileDialog::getExistingDirectory(
            &dlg, "Select Mod / Overrides Output Directory", dir_edit->text());
        if (!chosen.isEmpty()) {
            dir_edit->setText(chosen);
        }
    });

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    main_layout->addWidget(buttons);

    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    std::string slug;
    for (unsigned char c : id_edit->text().trimmed().toStdString()) {
        if (std::isalnum(c)) {
            slug.push_back(static_cast<char>(std::tolower(c)));
        } else if (!slug.empty() && slug.back() != '_') {
            slug.push_back('_');
        }
    }
    while (!slug.empty() && slug.back() == '_') {
        slug.pop_back();
    }
    if (slug.empty()) {
        slug = "npc_portrait";
    }

    const int size_px = size_combo->currentData().toInt();
    const QImage shot = viewport_->CapturePortraitImage(size_px);
    if (shot.isNull() || shot.width() <= 0 || shot.height() <= 0) {
        QMessageBox::warning(this, "Render Portrait Failed", "Failed to capture OpenGL framebuffer.");
        return;
    }

    textures::RgbaImage rgba = qimage_to_rgba(shot);
    if (frame_check->isChecked()) {
        const int border = (size_px >= 80) ? 4 : 3;
        textures::TextureAtlasPacker::ApplyQuake2PortraitFrame(rgba, border);
    }

    textures::Palette q2_palette;
    bool loaded_pal = false;
    if (const auto bytes = vfs_->ReadBytes("pics/colormap.pcx")) {
        if (const auto pal = textures::Palette::LoadFromPcx(*bytes)) {
            q2_palette = *pal;
            loaded_pal = true;
        }
    }
    if (!loaded_pal) {
        for (const auto& entry : vfs_->FindByExtension(".pcx")) {
            if (entry.virtual_path == "pics/colormap.pcx" ||
                entry.virtual_path.ends_with("/pics/colormap.pcx")) {
                if (const auto bytes = vfs_->ReadBytes(entry.virtual_path)) {
                    if (const auto pal = textures::Palette::LoadFromPcx(*bytes)) {
                        q2_palette = *pal;
                        loaded_pal = true;
                        break;
                    }
                }
            }
        }
    }
    if (!loaded_pal) {
        textures::TextureLoader fallback_loader(*vfs_, {});
        q2_palette = fallback_loader.DefaultPalette();
    }

    const std::filesystem::path out_root(dir_edit->text().toStdU16String());
    const std::filesystem::path png_path = out_root / "pics" / "dequake" / "portraits" / (slug + ".png");
    const std::filesystem::path pcx_path = out_root / "pics" / "dequake" / "portraits" / (slug + ".pcx");

    try {
        textures::TextureAtlasPacker::SavePng(png_path, rgba);
        textures::TextureAtlasPacker::SavePcx8(pcx_path, rgba, q2_palette);
        textures::TextureAtlasPacker::EnsureDialoguePanelFiles(out_root, q2_palette);
    } catch (const std::exception& ex) {
        QMessageBox::critical(this, "Render Portrait Failed", QString::fromUtf8(ex.what()));
        return;
    }

    const QString picn_path = QString("dequake/portraits/%1").arg(QString::fromStdString(slug));
    const QString json_line = QString("\"portrait\": \"%1\"").arg(picn_path);

    QMessageBox done_box(this);
    done_box.setIcon(QMessageBox::Information);
    done_box.setWindowTitle("Portrait Saved");
    done_box.setTextFormat(Qt::RichText);
    done_box.setText(
        QString("Saved dialogue portrait (%1x%1%2):<br>"
                "<b>PNG:</b> %3<br>"
                "<b>PCX:</b> %4<br>"
                "<b>RPG Panel:</b> pics/dequake/dlg_panel.png + .pcx (ensured)<br><br>"
                "Use in <code>dialogues/*.dlg.json</code>:<br>"
                "<code>%5</code>")
            .arg(size_px)
            .arg(frame_check->isChecked() ? ", framed" : "")
            .arg(PathToQString(png_path).toHtmlEscaped())
            .arg(PathToQString(pcx_path).toHtmlEscaped())
            .arg(json_line.toHtmlEscaped()));
    QPushButton* copy_btn = done_box.addButton("Copy JSON Line", QMessageBox::ActionRole);
    done_box.addButton(QMessageBox::Ok);
    done_box.exec();

    if (done_box.clickedButton() == copy_btn) {
        if (auto* cb = QApplication::clipboard()) {
            cb->setText(json_line);
        }
    }

    emit statusMessageRequested("Saved portrait: " + PathToQString(png_path), 5000);
}

void ModelStudioWidget::OnAddFrameMarker() {
    const auto primary = viewport_->SlotAsset(ModelSlot::Primary);
    if (!primary) {
        return;
    }
    const QString ev = event_name_combo_->currentText().trimmed();
    if (ev.isEmpty()) {
        return;
    }

    const auto info = viewport_->CurrentPlaybackInfo();
    const int clip_idx = primary_clip_combo_->currentData().toInt();
    std::string clip_name = "bind_pose";
    if (clip_idx >= 0 && static_cast<std::size_t>(clip_idx) < primary->animations.size()) {
        clip_name = primary->animations[static_cast<std::size_t>(clip_idx)].name;
    }

    markers_.push_back(FrameEventMarker{ clip_name, info.current_frame, ev.toStdString() });
    std::sort(markers_.begin(), markers_.end(), [](const FrameEventMarker& a, const FrameEventMarker& b) {
        if (a.clip_name != b.clip_name) return a.clip_name < b.clip_name;
        if (a.frame != b.frame) return a.frame < b.frame;
        return a.event_name < b.event_name;
    });
    RebuildMarkersTable();
}

void ModelStudioWidget::OnRemoveSelectedMarker() {
    const int row = markers_table_->currentRow();
    if (row < 0 || static_cast<std::size_t>(row) >= markers_.size()) {
        return;
    }
    markers_.erase(markers_.begin() + row);
    RebuildMarkersTable();
}

void ModelStudioWidget::RebuildMarkersTable() {
    markers_table_->setRowCount(static_cast<int>(markers_.size()));
    for (std::size_t i = 0; i < markers_.size(); ++i) {
        const auto& m = markers_[i];
        const int r = static_cast<int>(i);
        markers_table_->setItem(r, 0, new QTableWidgetItem(QString::fromStdString(m.clip_name)));
        markers_table_->setItem(r, 1, new QTableWidgetItem(QString::number(m.frame)));
        markers_table_->setItem(r, 2, new QTableWidgetItem(QString::fromStdString(m.event_name)));
    }
}

void ModelStudioWidget::ExportMarkersJson() {
    const auto primary = viewport_->SlotAsset(ModelSlot::Primary);
    if (!primary) {
        return;
    }

    const QString default_dir = workspace_output_dir_.empty()
                                    ? QString{}
                                    : PathToQString(workspace_output_dir_);
    const QString path = QFileDialog::getSaveFileName(
        this, "Export Animation Table (JSON)", default_dir, "JSON Files (*.json)");
    if (path.isEmpty()) {
        return;
    }

    nlohmann::json root;
    root["model"] = primary->source_virtual_path;
    root["format"] = FormatDisplayName(primary->format);
    root["calibration"] = {
        { "scale", viewport_->ModelScale() },
        { "z_offset", viewport_->ModelZOffset() },
        { "yaw_offset_deg", viewport_->ModelYawOffset() }
    };

    nlohmann::json clips_arr = nlohmann::json::array();
    for (const auto& c : primary->animations) {
        clips_arr.push_back({
            { "name", c.name },
            { "kind", c.kind == models::AnimationKind::VertexMorph ? "morph" : "skeletal" },
            { "start_frame", c.start_frame },
            { "frame_count", c.frame_count },
            { "looping_frames", c.looping_frames },
            { "fps", c.ticks_per_second },
            { "move_speed", c.move_speed }
        });
    }
    root["clips"] = std::move(clips_arr);

    nlohmann::json events_arr = nlohmann::json::array();
    for (const auto& m : markers_) {
        events_arr.push_back({
            { "clip", m.clip_name },
            { "frame", m.frame },
            { "event", m.event_name }
        });
    }
    root["events"] = std::move(events_arr);

    std::ofstream out(std::filesystem::path(path.toStdU16String()));
    if (!out.is_open()) {
        QMessageBox::warning(this, "Export Failed", "Could not write file: " + path);
        return;
    }
    out << root.dump(2) << "\n";
    emit statusMessageRequested("Exported animation JSON to " + path);
}

void ModelStudioWidget::ExportMarkersCppHeader() {
    const auto primary = viewport_->SlotAsset(ModelSlot::Primary);
    if (!primary) {
        return;
    }

    const QString default_dir = workspace_output_dir_.empty()
                                    ? QString{}
                                    : PathToQString(workspace_output_dir_);
    const QString path = QFileDialog::getSaveFileName(
        this, "Export Quake II C++ Animation Header", default_dir, "C++ Headers (*.hpp *.h)");
    if (path.isEmpty()) {
        return;
    }

    const std::string prefix = SanitizeIdentifier(util::FileName(primary->source_virtual_path));

    std::ostringstream ss;
    ss << "// Generated by Dequake Studio\n"
       << "// Source model: " << primary->source_virtual_path << "\n"
       << "// Calibration: scale=" << viewport_->ModelScale()
       << ", z_offset=" << viewport_->ModelZOffset()
       << ", yaw=" << viewport_->ModelYawOffset() << "\n\n"
       << "#pragma once\n\n";

    for (const auto& c : primary->animations) {
        if (c.kind != models::AnimationKind::VertexMorph || c.frame_count == 0) {
            continue;
        }
        const std::string cname = SanitizeIdentifier(c.name);
        const std::uint32_t last_frame = c.start_frame + c.frame_count - 1U;

        ss << "// Clip: " << c.name << " (" << c.start_frame << ".." << last_frame
           << ", " << c.ticks_per_second << " fps)\n"
           << "inline constexpr int k_" << prefix << "_" << cname << "_first = " << c.start_frame << ";\n"
           << "inline constexpr int k_" << prefix << "_" << cname << "_last  = " << last_frame << ";\n"
           << "/*\n"
           << "static mframe_t " << prefix << "_frames_" << cname << "[] = {\n";

        for (std::uint32_t f = c.start_frame; f <= last_frame; ++f) {
            std::string callback = "nullptr";
            for (const auto& m : markers_) {
                if (m.clip_name == c.name && m.frame == static_cast<int>(f)) {
                    callback = prefix + "_on_" + SanitizeIdentifier(m.event_name);
                    break;
                }
            }
            ss << "    { ai_stand, 0.0f, " << callback << " }, // frame " << f << "\n";
        }
        ss << "};\n"
           << "MMOVE_T(" << prefix << "_move_" << cname << ") = { "
           << "k_" << prefix << "_" << cname << "_first, "
           << "k_" << prefix << "_" << cname << "_last, "
           << prefix << "_frames_" << cname << ", nullptr };\n"
           << "*/\n\n";
    }

    std::ofstream out(std::filesystem::path(path.toStdU16String()));
    if (!out.is_open()) {
        QMessageBox::warning(this, "Export Failed", "Could not write file: " + path);
        return;
    }
    out << ss.str();
    emit statusMessageRequested("Exported C++ header to " + path);
}

} // namespace dequake::app
