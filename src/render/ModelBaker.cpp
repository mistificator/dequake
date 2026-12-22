#include "ModelBaker.hpp"
#include "ModelAnimator.hpp"
#include "models/ModelLoader.hpp"
#include "models/Q3SkinParser.hpp"
#include "textures/Palette.hpp"
#include "textures/Q4MaterialTable.hpp"
#include "textures/TextureAtlasPacker.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/mat3x3.hpp>
#include <glm/mat4x4.hpp>
#include <glm/trigonometric.hpp>
#include <nlohmann/json.hpp>

namespace dequake::render {

namespace {

enum class BakeSlotKind : std::size_t {
    Primary = 0,
    Upper,
    Head,
    Weapon,
    Count
};

struct LoadedSlot {
    std::shared_ptr<const models::ModelAsset> asset;
    std::shared_ptr<textures::TextureLoader> tex_loader;
    std::string asset_dir;
    bool has_node_mesh_refs = false;
    std::vector<int> mesh_owner_node;
};

struct BakedMeshPart {
    BakeSlotKind slot = BakeSlotKind::Primary;
    std::size_t submesh_index = 0;
    std::size_t atlas_tile_index = 0;
    std::uint32_t vertex_offset = 0;
};

struct BuiltTopology {
    std::vector<BakedMeshPart> parts;
    std::vector<glm::vec2> uvs;
    std::vector<std::uint32_t> indices;
    textures::PackedAtlas atlas;
    std::uint32_t total_vertices = 0;
};

struct ResolvedSlotSet {
    std::array<LoadedSlot, static_cast<std::size_t>(BakeSlotKind::Count)> slots;
};

std::string SanitizeActorDirName(std::string_view raw) {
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
    return out.empty() ? std::string("custom_actor") : out;
}

int FindClipIndexIgnoreCase(const models::ModelAsset& asset, std::string_view name) noexcept {
    if (name.empty()) {
        return -1;
    }
    for (std::size_t i = 0; i < asset.animations.size(); ++i) {
        if (util::EqualsIgnoreCase(asset.animations[i].name, name)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

double ClipDurationSec(const models::ModelAsset& asset, int clip_index) noexcept {
    if (clip_index < 0 || static_cast<std::size_t>(clip_index) >= asset.animations.size()) {
        return 0.0;
    }
    const auto& clip = asset.animations[static_cast<std::size_t>(clip_index)];
    const double tps = (clip.ticks_per_second > 1e-4) ? clip.ticks_per_second : 24.0;
    if (clip.kind == models::AnimationKind::VertexMorph) {
        return static_cast<double>(clip.frame_count) / tps;
    }
    return clip.duration_ticks / tps;
}

std::optional<glm::mat4> FindAttachmentMatrix(
    const models::ModelAsset& parent_asset,
    const EvaluatedPose& parent_pose,
    std::string_view joint_or_tag_name) {
    if (joint_or_tag_name.empty()) {
        return std::nullopt;
    }

    if (auto exact = parent_pose.FindTagTransform(joint_or_tag_name)) {
        return exact;
    }
    for (const auto& [tname, mat] : parent_pose.tag_transforms) {
        if (util::EqualsIgnoreCase(tname, joint_or_tag_name)) {
            return mat;
        }
    }

    const auto& nodes = parent_asset.nodes;
    const auto& xforms = parent_pose.node_model_transforms;
    if (nodes.size() == xforms.size()) {
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            if (util::EqualsIgnoreCase(nodes[i].name, joint_or_tag_name)) {
                return xforms[i];
            }
        }
    }
    return std::nullopt;
}

textures::RgbaImage MakeSolidColorTile(const glm::vec4& rgba) {
    textures::RgbaImage img;
    img.width = 16;
    img.height = 16;
    img.pixels.resize(16U * 16U * 4U);
    const auto r = static_cast<std::uint8_t>(std::clamp(std::lround(rgba.r * 255.0f), 0L, 255L));
    const auto g = static_cast<std::uint8_t>(std::clamp(std::lround(rgba.g * 255.0f), 0L, 255L));
    const auto b = static_cast<std::uint8_t>(std::clamp(std::lround(rgba.b * 255.0f), 0L, 255L));
    for (std::size_t i = 0; i < 16U * 16U; ++i) {
        img.pixels[i * 4U + 0] = r;
        img.pixels[i * 4U + 1] = g;
        img.pixels[i * 4U + 2] = b;
        img.pixels[i * 4U + 3] = 255;
    }
    return img;
}

textures::Palette ResolveQuake2Palette(const vfs::VirtualFileSystem& vfs) {
    if (const auto bytes = vfs.ReadBytes("pics/colormap.pcx")) {
        if (const auto pal = textures::Palette::LoadFromPcx(*bytes)) {
            return *pal;
        }
    }
    for (const auto& entry : vfs.FindByExtension(".pcx")) {
        if (entry.virtual_path == "pics/colormap.pcx" ||
            entry.virtual_path.ends_with("/pics/colormap.pcx")) {
            if (const auto bytes = vfs.ReadBytes(entry.virtual_path)) {
                if (const auto pal = textures::Palette::LoadFromPcx(*bytes)) {
                    return *pal;
                }
            }
        }
    }
    textures::TextureLoader fallback_loader(vfs, {});
    return fallback_loader.DefaultPalette();
}

void FinalizeLoadedSlotMeta(LoadedSlot& slot) {
    if (!slot.asset) {
        return;
    }
    slot.asset_dir = util::ParentDir(slot.asset->source_virtual_path);
    slot.mesh_owner_node.assign(slot.asset->meshes.size(), -1);
    slot.has_node_mesh_refs = false;

    for (std::size_t n = 0; n < slot.asset->nodes.size(); ++n) {
        for (std::uint32_t m_idx : slot.asset->nodes[n].mesh_indices) {
            if (m_idx < slot.mesh_owner_node.size()) {
                if (slot.mesh_owner_node[m_idx] < 0) {
                    slot.mesh_owner_node[m_idx] = static_cast<int>(n);
                }
                slot.has_node_mesh_refs = true;
            }
        }
    }
}

bool IsSubmeshNonVisual(
    const LoadedSlot& slot,
    const models::ModelMaterial& mat) {
    const std::string_view tex = mat.diffuse_texture_path.empty()
    ? std::string_view(mat.name)
    : std::string_view(mat.diffuse_texture_path);
    if (tex.empty()) {
        return false;
    }
    if (slot.tex_loader && slot.tex_loader->IsNonVisualMaterial(tex)) {
        return true;
    }
    const std::string lower = util::ToLowerAscii(tex);
    return textures::Q4MaterialTable::IsKnownInvisibleName(lower);
}

BuiltTopology BuildTopologyAndAtlas(
    const ResolvedSlotSet& resolved,
    const std::vector<BakeSlotKind>& active_slots,
    std::uint32_t atlas_size,
    bool prefer_hd,
    std::vector<std::string>& out_warnings) {
    BuiltTopology topo;
    std::vector<textures::AtlasTileInput> tiles;
    std::unordered_map<std::string, std::size_t> tile_by_key;

    struct RawPartInfo {
        BakeSlotKind slot = BakeSlotKind::Primary;
        std::size_t submesh_index = 0;
        std::size_t tile_index = 0;
    };
    std::vector<RawPartInfo> raw_parts;

    for (const auto kind : active_slots) {
        const auto& sl = resolved.slots[static_cast<std::size_t>(kind)];
        if (!sl.asset) {
            continue;
        }

        for (std::size_t m = 0; m < sl.asset->meshes.size(); ++m) {
            const auto& sub = sl.asset->meshes[m];
            if (sub.vertices.empty() || sub.indices.size() < 3) {
                continue;
            }

            models::ModelMaterial mat;
            if (sub.material_index < sl.asset->materials.size()) {
                mat = sl.asset->materials[sub.material_index];
            }
            if (IsSubmeshNonVisual(sl, mat)) {
                continue;
            }

            const std::string prefix = sl.tex_loader ? sl.tex_loader->Prefix() : std::string{};
            std::string tile_key;
            if (!mat.diffuse_texture_path.empty()) {
                tile_key = prefix + "|" + sl.asset_dir + "|" + mat.diffuse_texture_path;
            } else {
                char col_buf[64]{};
                std::snprintf(col_buf, sizeof(col_buf), "color|%.2f,%.2f,%.2f",
                              mat.diffuse_color.r, mat.diffuse_color.g, mat.diffuse_color.b);
                tile_key = col_buf;
            }

            std::size_t tile_idx = 0;
            if (const auto it = tile_by_key.find(tile_key); it != tile_by_key.end()) {
                tile_idx = it->second;
            } else {
                textures::AtlasTileInput tile;
                tile.key = tile_key;

                if (!mat.diffuse_texture_path.empty() && sl.tex_loader) {
                    if (auto img = sl.tex_loader->LoadAssetTexture(
                            mat.diffuse_texture_path, sl.asset_dir, prefer_hd)) {
                        tile.image = std::move(*img);
                    } else {
                        out_warnings.push_back("Missing texture during bake: " + mat.diffuse_texture_path);
                        tile.image = MakeSolidColorTile(mat.diffuse_color);
                    }
                } else {
                    tile.image = MakeSolidColorTile(mat.diffuse_color);
                }

                tile_idx = tiles.size();
                tile_by_key.emplace(tile_key, tile_idx);
                tiles.push_back(std::move(tile));
            }

            raw_parts.push_back(RawPartInfo{ kind, m, tile_idx });
        }
    }

    if (raw_parts.empty()) {
        throw std::runtime_error("ModelBaker: no visual submeshes found to bake");
    }

    topo.atlas = textures::TextureAtlasPacker::Pack(tiles, atlas_size, 2U);

    std::uint32_t v_cursor = 0;
    topo.parts.reserve(raw_parts.size());

    for (const auto& rp : raw_parts) {
        const auto& sl = resolved.slots[static_cast<std::size_t>(rp.slot)];
        const auto& sub = sl.asset->meshes[rp.submesh_index];
        const auto& reg = topo.atlas.regions[rp.tile_index];

        topo.parts.push_back(BakedMeshPart{ rp.slot, rp.submesh_index, rp.tile_index, v_cursor });

        topo.uvs.reserve(topo.uvs.size() + sub.vertices.size());
        for (const auto& v : sub.vertices) {
            topo.uvs.push_back(reg.RemapUv(v.uv));
        }

        topo.indices.reserve(topo.indices.size() + sub.indices.size());
        for (std::uint32_t idx : sub.indices) {
            topo.indices.push_back(v_cursor + idx);
        }

        v_cursor += static_cast<std::uint32_t>(sub.vertices.size());
    }

    topo.total_vertices = v_cursor;
    return topo;
}

void ComputeSlotWorldTransforms(
    const ResolvedSlotSet& resolved,
    const models::ActorBakeRecipe& recipe,
    const std::array<EvaluatedPose, 4>& poses,
    std::array<glm::mat4, 4>& out_world) {
    const float q2_z = recipe.z_offset + (-24.0f - recipe.studio_floor_z);
    const glm::mat4 root =
        glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, q2_z)) *
        glm::rotate(glm::mat4(1.0f), glm::radians(recipe.yaw_offset_deg), glm::vec3(0.0f, 0.0f, 1.0f)) *
        glm::scale(glm::mat4(1.0f), glm::vec3(recipe.scale));

    constexpr auto kP = static_cast<std::size_t>(BakeSlotKind::Primary);
    constexpr auto kU = static_cast<std::size_t>(BakeSlotKind::Upper);
    constexpr auto kH = static_cast<std::size_t>(BakeSlotKind::Head);
    constexpr auto kW = static_cast<std::size_t>(BakeSlotKind::Weapon);

    out_world[kP] = root;

    if (resolved.slots[kU].asset) {
        if (resolved.slots[kP].asset) {
            const auto attach = FindAttachmentMatrix(*resolved.slots[kP].asset, poses[kP], "tag_torso");
            out_world[kU] = attach ? (out_world[kP] * (*attach)) : out_world[kP];
        } else {
            out_world[kU] = root;
        }
    }

    if (resolved.slots[kH].asset) {
        const std::size_t parent_idx = resolved.slots[kU].asset ? kU : kP;
        const auto& head_asset = *resolved.slots[kH].asset;
        if (!resolved.slots[parent_idx].asset) {
            out_world[kH] = root;
        } else if (head_asset.format == models::ModelFormat::Md5 && head_asset.bounds_min.z > 25.0f) {
            out_world[kH] = out_world[parent_idx];
        } else {
            std::optional<glm::mat4> attach;
            if (!recipe.head_joint.empty()) {
                attach = FindAttachmentMatrix(*resolved.slots[parent_idx].asset, poses[parent_idx], recipe.head_joint);
            }
            if (!attach) {
                static constexpr std::array<std::string_view, 6> kHeadFallbacks = {
                    "tag_head", "Shoulders", "neckcontrol", "Neck", "Head", "head"
                };
                for (const auto cand : kHeadFallbacks) {
                    if ((attach = FindAttachmentMatrix(*resolved.slots[parent_idx].asset, poses[parent_idx], cand))) {
                        break;
                    }
                }
            }
            const glm::mat4 off = glm::translate(glm::mat4(1.0f), recipe.head_offset);
            out_world[kH] = attach ? (out_world[parent_idx] * (*attach) * off)
                                   : (out_world[parent_idx] * off);
        }
    }

    if (resolved.slots[kW].asset) {
        const std::size_t parent_idx = resolved.slots[kU].asset ? kU : kP;
        if (!resolved.slots[parent_idx].asset) {
            out_world[kW] = root;
        } else {
            const std::string_view target = recipe.weapon_joint.empty()
            ? std::string_view("tag_weapon")
            : std::string_view(recipe.weapon_joint);
            const auto attach = FindAttachmentMatrix(*resolved.slots[parent_idx].asset, poses[parent_idx], target);
            const glm::mat4 off = glm::translate(glm::mat4(1.0f), recipe.weapon_offset);
            out_world[kW] = attach ? (out_world[parent_idx] * (*attach) * off)
                                   : (out_world[parent_idx] * off);
        }
    }
}

void EvaluateTopologyFrame(
    const ResolvedSlotSet& resolved,
    const BuiltTopology& topo,
    const std::array<EvaluatedPose, 4>& poses,
    const std::array<glm::mat4, 4>& worlds,
    std::string frame_name,
    models::Md2BakeFrameInput& out_frame,
    std::vector<models::ModelVertex>& morph_scratch) {
    out_frame.name = std::move(frame_name);
    out_frame.positions.resize(topo.total_vertices);
    out_frame.normals.resize(topo.total_vertices);

    for (const auto& part : topo.parts) {
        const auto s_idx = static_cast<std::size_t>(part.slot);
        const auto& sl = resolved.slots[s_idx];
        const auto& asset = *sl.asset;
        const auto& sub = asset.meshes[part.submesh_index];
        const auto& pose = poses[s_idx];
        const glm::mat4& slot_world = worlds[s_idx];

        const bool use_skinning = asset.HasSkeleton() && !pose.bone_matrices.empty();
        const bool use_morph = pose.has_morph && !sub.morph_frames.empty();

        glm::mat4 rigid_world = slot_world;
        if (!use_skinning && sl.has_node_mesh_refs &&
            part.submesh_index < sl.mesh_owner_node.size()) {
            const int owner = sl.mesh_owner_node[part.submesh_index];
            if (owner >= 0 && static_cast<std::size_t>(owner) < pose.node_model_transforms.size()) {
                rigid_world = slot_world * pose.node_model_transforms[static_cast<std::size_t>(owner)];
            }
        }

        if (use_morph) {
            ModelAnimator::InterpolateMorphSubMesh(
                sub, pose.morph_frame0, pose.morph_frame1, pose.morph_blend, morph_scratch);
            const glm::mat3 nmat(rigid_world);
            for (std::size_t v = 0; v < morph_scratch.size(); ++v) {
                const std::size_t dst = part.vertex_offset + v;
                out_frame.positions[dst] = glm::vec3(rigid_world * glm::vec4(morph_scratch[v].position, 1.0f));
                const glm::vec3 n = nmat * morph_scratch[v].normal;
                const float nlen = glm::length(n);
                out_frame.normals[dst] = (nlen > 1e-6f) ? (n / nlen) : glm::vec3(0.0f, 0.0f, 1.0f);
            }
        } else if (use_skinning) {
            for (std::size_t v = 0; v < sub.vertices.size(); ++v) {
                const auto& sv = sub.vertices[v];
                glm::mat4 skin(0.0f);
                float wsum = 0.0f;
                for (std::size_t k = 0; k < models::kMaxBoneInfluences; ++k) {
                    const std::int32_t bid = sv.bone_ids[k];
                    const float w = sv.bone_weights[k];
                    if (bid >= 0 && w > 0.0f && static_cast<std::size_t>(bid) < pose.bone_matrices.size()) {
                        skin += pose.bone_matrices[static_cast<std::size_t>(bid)] * w;
                        wsum += w;
                    }
                }
                const glm::mat4 full = (wsum > 1e-5f) ? (slot_world * skin) : slot_world;
                const std::size_t dst = part.vertex_offset + v;
                out_frame.positions[dst] = glm::vec3(full * glm::vec4(sv.position, 1.0f));
                const glm::vec3 n = glm::mat3(full) * sv.normal;
                const float nlen = glm::length(n);
                out_frame.normals[dst] = (nlen > 1e-6f) ? (n / nlen) : glm::vec3(0.0f, 0.0f, 1.0f);
            }
        } else {
            const glm::mat3 nmat(rigid_world);
            for (std::size_t v = 0; v < sub.vertices.size(); ++v) {
                const auto& sv = sub.vertices[v];
                const std::size_t dst = part.vertex_offset + v;
                out_frame.positions[dst] = glm::vec3(rigid_world * glm::vec4(sv.position, 1.0f));
                const glm::vec3 n = nmat * sv.normal;
                const float nlen = glm::length(n);
                out_frame.normals[dst] = (nlen > 1e-6f) ? (n / nlen) : glm::vec3(0.0f, 0.0f, 1.0f);
            }
        }
    }
}

std::string FormatMd2FrameName(models::ActorAnimSlot slot, int index_1based) {
    char buf[16]{};
    const std::string_view key = models::ActorAnimSlotKey(slot);
    if (key == "pain1")       std::snprintf(buf, sizeof(buf), "paina%02d", index_1based);
    else if (key == "pain2")  std::snprintf(buf, sizeof(buf), "painb%02d", index_1based);
    else if (key == "death1") std::snprintf(buf, sizeof(buf), "deatha%02d", index_1based);
    else if (key == "death2") std::snprintf(buf, sizeof(buf), "deathb%02d", index_1based);
    else                      std::snprintf(buf, sizeof(buf), "%.*s%02d",
                      static_cast<int>(std::min<std::size_t>(key.size(), 10U)),
                      key.data(), index_1based);
    return std::string(buf);
}

} // namespace

ModelBakeResult ModelBaker::BakeActor(
    const vfs::VirtualFileSystem& vfs,
    const models::ActorBakeRecipe& recipe,
    const std::filesystem::path& output_root_dir,
    const BakePreloadedScene* preloaded,
    bool prefer_hd_textures) {
    ModelBakeResult result;
    result.actor_id = SanitizeActorDirName(
        recipe.actor_id.empty() ? models::ActorBakeRecipe::SuggestActorId(recipe.primary_path) : recipe.actor_id);

    // 1. Загружаем или подхватываем предзагруженные слоты сцены
    ResolvedSlotSet resolved;
    std::unordered_map<std::string, std::shared_ptr<textures::TextureLoader>> loader_cache;

    auto get_loader = [&](const std::string& pref) -> std::shared_ptr<textures::TextureLoader> {
        if (const auto it = loader_cache.find(pref); it != loader_cache.end()) {
            return it->second;
        }
        auto l = std::make_shared<textures::TextureLoader>(vfs, pref);
        loader_cache.emplace(pref, l);
        return l;
    };

    auto prepare_slot = [&](BakeSlotKind kind,
                            const std::string& vpath,
                            const std::string& skin_path,
                            std::shared_ptr<const models::ModelAsset> pre_asset,
                            std::shared_ptr<textures::TextureLoader> pre_loader) {
        auto& dst = resolved.slots[static_cast<std::size_t>(kind)];
        if (pre_asset) {
            dst.asset = std::move(pre_asset);
            dst.tex_loader = pre_loader
                                 ? std::move(pre_loader)
                                 : get_loader(vfs.FindMountPrefix(dst.asset->source_virtual_path));
            FinalizeLoadedSlotMeta(dst);
            return;
        }
        if (vpath.empty()) {
            return;
        }

        const std::string prefix = vfs.FindMountPrefix(vpath);
        models::ModelLoadOptions opts;
        opts.base_prefix = prefix;
        opts.calc_tangents = false;

        auto loaded = std::make_shared<models::ModelAsset>(
            models::ModelLoader::LoadFromVfs(vfs, vpath, opts));

        if (!skin_path.empty()) {
            if (const auto smap = models::Q3SkinParser::LoadFromVfs(vfs, skin_path)) {
                models::ModelLoader::ApplyQ3Skin(*loaded, *smap);
            }
        }

        if (kind == BakeSlotKind::Primary && loaded->format == models::ModelFormat::Md5) {
            const auto all_anims = models::ModelLoader::FindExternalMd5Animations(vfs, loaded->source_virtual_path);
            for (const auto& m : recipe.anims) {
                if (m.primary_clip.empty() || FindClipIndexIgnoreCase(*loaded, m.primary_clip) >= 0) {
                    continue;
                }
                for (const auto& ap : all_anims) {
                    if (util::EqualsIgnoreCase(util::FileStem(ap), m.primary_clip)) {
                        try {
                            if (auto clip = models::ModelLoader::LoadExternalMd5Animation(
                                    vfs, loaded->source_virtual_path, ap, prefix)) {
                                loaded->animations.push_back(std::move(*clip));
                            }
                        } catch (...) {}
                        break;
                    }
                }
            }
        }

        dst.asset = std::move(loaded);
        dst.tex_loader = pre_loader ? std::move(pre_loader) : get_loader(prefix);
        FinalizeLoadedSlotMeta(dst);
    };

    prepare_slot(BakeSlotKind::Primary, recipe.primary_path, recipe.primary_skin_path,
                 preloaded ? preloaded->primary : nullptr,
                 preloaded ? preloaded->primary_tex_loader : nullptr);
    prepare_slot(BakeSlotKind::Upper, recipe.upper_path, recipe.upper_skin_path,
                 preloaded ? preloaded->upper : nullptr,
                 preloaded ? preloaded->upper_tex_loader : nullptr);
    prepare_slot(BakeSlotKind::Head, recipe.head_path, recipe.head_skin_path,
                 preloaded ? preloaded->head : nullptr,
                 preloaded ? preloaded->head_tex_loader : nullptr);
    prepare_slot(BakeSlotKind::Weapon, recipe.weapon_path, recipe.weapon_skin_path,
                 preloaded ? preloaded->weapon : nullptr,
                 preloaded ? preloaded->weapon_tex_loader : nullptr);

    constexpr auto kP = static_cast<std::size_t>(BakeSlotKind::Primary);
    constexpr auto kU = static_cast<std::size_t>(BakeSlotKind::Upper);
    constexpr auto kH = static_cast<std::size_t>(BakeSlotKind::Head);
    constexpr auto kW = static_cast<std::size_t>(BakeSlotKind::Weapon);

    if (!resolved.slots[kP].asset) {
        throw std::runtime_error("ModelBaker: primary model is missing");
    }

    // 2. Определяем состав слотов для тела и отдельного VWeap-оружия
    std::vector<BakeSlotKind> body_slots = { BakeSlotKind::Primary };
    if (resolved.slots[kU].asset) body_slots.push_back(BakeSlotKind::Upper);
    if (resolved.slots[kH].asset) body_slots.push_back(BakeSlotKind::Head);

    const bool has_weapon_asset = (resolved.slots[kW].asset != nullptr);
    if (has_weapon_asset && recipe.weapon_mode == models::ActorWeaponExportMode::BakeIntoBody) {
        body_slots.push_back(BakeSlotKind::Weapon);
    }

    const bool export_separate_weapon =
        has_weapon_asset && (recipe.weapon_mode == models::ActorWeaponExportMode::SeparateVWeap);

    // 3. Строим общую топологию и атлас текстур
    const auto atlas_size = static_cast<std::uint32_t>(std::clamp(recipe.atlas_size, 256, 4096));
    const BuiltTopology body_topo =
        BuildTopologyAndAtlas(resolved, body_slots, atlas_size, prefer_hd_textures, result.warnings);

    std::optional<BuiltTopology> weapon_topo;
    if (export_separate_weapon) {
        const auto wep_atlas_size = std::min(atlas_size, 1024U);
        weapon_topo = BuildTopologyAndAtlas(
            resolved, { BakeSlotKind::Weapon }, wep_atlas_size, prefer_hd_textures, result.warnings);
    }

    const bool use_tga = (recipe.skin_format == models::ActorSkinFormat::TgaRle);
    const std::string skin_ext = use_tga ? ".tga" : ".png";

    // 4. Семплируем все кадры по 8 игровым состояниям
    models::Md2BakeInput body_md2;
    body_md2.skin_virtual_path = "models/dequake/" + result.actor_id + "/skin" + skin_ext;
    body_md2.skin_width = body_topo.atlas.image.width;
    body_md2.skin_height = body_topo.atlas.image.height;
    body_md2.max_vertices = static_cast<std::uint32_t>(std::clamp(recipe.max_vertices, 256, 2048));
    body_md2.uvs = body_topo.uvs;
    body_md2.indices = body_topo.indices;

    models::Md2BakeInput wep_md2;
    if (weapon_topo) {
        wep_md2.skin_virtual_path = "models/dequake/" + result.actor_id + "/weapon_skin" + skin_ext;
        wep_md2.skin_width = weapon_topo->atlas.image.width;
        wep_md2.skin_height = weapon_topo->atlas.image.height;
        wep_md2.max_vertices = static_cast<std::uint32_t>(std::clamp(recipe.max_vertices, 256, 2048));
        wep_md2.uvs = weapon_topo->uvs;
        wep_md2.indices = weapon_topo->indices;
    }

    std::vector<models::ModelVertex> morph_scratch;
    const EvaluatedPose head_bind = resolved.slots[kH].asset
                                        ? ModelAnimator::EvaluateBindPose(*resolved.slots[kH].asset)
                                        : EvaluatedPose{};
    const EvaluatedPose wep_bind = resolved.slots[kW].asset
                                       ? ModelAnimator::EvaluateBindPose(*resolved.slots[kW].asset)
                                       : EvaluatedPose{};

    int frame_cursor = 0;

    for (std::size_t s = 0; s < models::kActorAnimSlotCount; ++s) {
        const auto anim_slot = static_cast<models::ActorAnimSlot>(s);
        const auto& mapping = recipe.anims[s];
        if (mapping.primary_clip.empty() || mapping.target_frames <= 0) {
            continue;
        }

        const int p_clip = FindClipIndexIgnoreCase(*resolved.slots[kP].asset, mapping.primary_clip);
        if (p_clip < 0) {
            result.warnings.push_back(
                "Clip not found for " + std::string(models::ActorAnimSlotLabel(anim_slot)) +
                ": " + mapping.primary_clip);
        }

        int u_clip = -1;
        if (resolved.slots[kU].asset && !mapping.upper_clip.empty()) {
            u_clip = FindClipIndexIgnoreCase(*resolved.slots[kU].asset, mapping.upper_clip);
        }

        const double dur_p = ClipDurationSec(*resolved.slots[kP].asset, p_clip);
        const double dur_u = resolved.slots[kU].asset ? ClipDurationSec(*resolved.slots[kU].asset, u_clip) : 0.0;

        BakedAnimRange range;
        range.first_frame = frame_cursor;
        range.fps = std::clamp(mapping.fps, 1, 30);
        range.loop = mapping.loop;
        range.fire_frame = (anim_slot == models::ActorAnimSlot::Attack)
                               ? std::clamp(mapping.fire_frame, 0, std::max(0, mapping.target_frames - 1))
                               : -1;

        for (int k = 0; k < mapping.target_frames; ++k) {
            double u = 0.0;
            if (mapping.target_frames > 1) {
                u = mapping.loop
                        ? (static_cast<double>(k) / static_cast<double>(mapping.target_frames))
                        : (static_cast<double>(k) / static_cast<double>(mapping.target_frames - 1));
            }

            std::array<EvaluatedPose, 4> poses;
            poses[kP] = (p_clip >= 0)
                            ? ModelAnimator::Evaluate(*resolved.slots[kP].asset, p_clip, u * dur_p, mapping.loop)
                            : ModelAnimator::EvaluateBindPose(*resolved.slots[kP].asset);

            if (resolved.slots[kU].asset) {
                poses[kU] = (u_clip >= 0)
                ? ModelAnimator::Evaluate(*resolved.slots[kU].asset, u_clip, u * dur_u, mapping.loop)
                : ModelAnimator::EvaluateBindPose(*resolved.slots[kU].asset);
            }
            poses[kH] = head_bind;
            poses[kW] = wep_bind;

            std::array<glm::mat4, 4> worlds{ glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f) };
            ComputeSlotWorldTransforms(resolved, recipe, poses, worlds);

            const std::string fname = FormatMd2FrameName(anim_slot, k + 1);

            models::Md2BakeFrameInput bframe;
            EvaluateTopologyFrame(resolved, body_topo, poses, worlds, fname, bframe, morph_scratch);
            body_md2.frames.push_back(std::move(bframe));

            if (weapon_topo) {
                models::Md2BakeFrameInput wframe;
                EvaluateTopologyFrame(resolved, *weapon_topo, poses, worlds, fname, wframe, morph_scratch);
                wep_md2.frames.push_back(std::move(wframe));
            }

            ++frame_cursor;
        }

        range.last_frame = frame_cursor - 1;
        result.anim_ranges[s] = range;
    }

    if (body_md2.frames.empty()) {
        std::array<EvaluatedPose, 4> poses;
        poses[kP] = ModelAnimator::EvaluateBindPose(*resolved.slots[kP].asset);
        if (resolved.slots[kU].asset) poses[kU] = ModelAnimator::EvaluateBindPose(*resolved.slots[kU].asset);
        poses[kH] = head_bind;
        poses[kW] = wep_bind;

        std::array<glm::mat4, 4> worlds{ glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f) };
        ComputeSlotWorldTransforms(resolved, recipe, poses, worlds);

        models::Md2BakeFrameInput bframe;
        EvaluateTopologyFrame(resolved, body_topo, poses, worlds, "stand01", bframe, morph_scratch);
        body_md2.frames.push_back(std::move(bframe));

        if (weapon_topo) {
            models::Md2BakeFrameInput wframe;
            EvaluateTopologyFrame(resolved, *weapon_topo, poses, worlds, "stand01", wframe, morph_scratch);
            wep_md2.frames.push_back(std::move(wframe));
        }

        result.anim_ranges[static_cast<std::size_t>(models::ActorAnimSlot::Stand)] =
            BakedAnimRange{ 0, 0, 10, -1, true };
        frame_cursor = 1;
    }

    // 5. Сохраняем все файлы пакета на диск
    const std::filesystem::path actor_dir = output_root_dir / "models" / "dequake" / result.actor_id;
    std::filesystem::create_directories(actor_dir);

    const textures::Palette q2_palette = ResolveQuake2Palette(vfs);

    result.output_dir = actor_dir;
    result.skin_pcx_path = actor_dir / "skin.pcx";
    result.body_md2_path = actor_dir / "tris.md2";
    result.manifest_path = actor_dir / "actor.dqmodel.json";
    result.recipe_path = actor_dir / (result.actor_id + ".dqrecipe.json");

    if (use_tga) {
        result.skin_tga_path = actor_dir / "skin.tga";
        textures::TextureAtlasPacker::SaveTga24(result.skin_tga_path, body_topo.atlas.image);
    } else {
        result.skin_png_path = actor_dir / "skin.png";
        textures::TextureAtlasPacker::SavePng(result.skin_png_path, body_topo.atlas.image);
    }
    textures::TextureAtlasPacker::SavePcx8(result.skin_pcx_path, body_topo.atlas.image, q2_palette);
    result.body_stats = models::Md2Writer::SaveToFile(result.body_md2_path, body_md2);

    if (weapon_topo) {
        result.has_separate_weapon = true;
        result.weapon_md2_path = actor_dir / "weapon.md2";
        if (use_tga) {
            textures::TextureAtlasPacker::SaveTga24(actor_dir / "weapon_skin.tga", weapon_topo->atlas.image);
        } else {
            textures::TextureAtlasPacker::SavePng(actor_dir / "weapon_skin.png", weapon_topo->atlas.image);
        }
        textures::TextureAtlasPacker::SavePcx8(actor_dir / "weapon_skin.pcx", weapon_topo->atlas.image, q2_palette);
        result.weapon_stats = models::Md2Writer::SaveToFile(result.weapon_md2_path, wep_md2);
    }

    result.total_frames = frame_cursor;

    // 6. Записываем манифест актёра actor.dqmodel.json
    nlohmann::json manifest;
    manifest["schema_version"] = 1;
    manifest["actor_id"] = result.actor_id;
    manifest["classname"] = "misc_actor_" + result.actor_id;
    manifest["display_name"] = recipe.display_name.empty() ? result.actor_id : recipe.display_name;
    manifest["model"] = "models/dequake/" + result.actor_id + "/tris.md2";
    if (result.has_separate_weapon) {
        manifest["weapon_model"] = "models/dequake/" + result.actor_id + "/weapon.md2";
    }
    manifest["mins"] = { -16, -16, -24 };
    manifest["maxs"] = {  16,  16,  32 };
    manifest["total_frames"] = result.total_frames;

    nlohmann::json anims_json = nlohmann::json::object();
    for (std::size_t s = 0; s < models::kActorAnimSlotCount; ++s) {
        const auto& rng = result.anim_ranges[s];
        if (!rng.Valid()) {
            continue;
        }
        const std::string key(models::ActorAnimSlotKey(static_cast<models::ActorAnimSlot>(s)));
        nlohmann::json entry = {
            { "first", rng.first_frame },
            { "last",  rng.last_frame },
            { "fps",   rng.fps },
            { "loop",  rng.loop }
        };
        if (rng.fire_frame >= 0) {
            entry["fire_frame"] = rng.fire_frame;
        }
        anims_json[key] = std::move(entry);
    }
    manifest["animations"] = std::move(anims_json);

    {
        std::ofstream mf(result.manifest_path);
        if (!mf.is_open()) {
            throw std::runtime_error("Failed to write actor manifest: " + result.manifest_path.string());
        }
        mf << manifest.dump(2) << "\n";
    }

    models::ActorBakeRecipe saved_recipe = recipe;
    saved_recipe.actor_id = result.actor_id;
    saved_recipe.SaveToFile(result.recipe_path);

    return result;
}

} // namespace dequake::render
