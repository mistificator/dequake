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
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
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

constexpr std::size_t kBakeSlotCount = static_cast<std::size_t>(BakeSlotKind::Count);

struct LoadedSlot {
    std::shared_ptr<const models::ModelAsset> asset;
    std::shared_ptr<textures::TextureLoader> tex_loader;
    std::string asset_dir;
    bool has_node_mesh_refs = false;
    std::vector<int> mesh_owner_node;
};

struct VariantSlotMaterials {
    // Для каждого сабмеша слота — переопределённый материал (или копия базового)
    std::vector<models::ModelMaterial> per_submesh;
};

struct ResolvedVariant {
    std::string name;
    glm::vec3 tint_rgb{ 1.0f, 1.0f, 1.0f };
    float saturation = 1.0f;
    std::array<VariantSlotMaterials, kBakeSlotCount> slots;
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
    textures::PackedAtlas atlas;                        // Базовый атлас (skinnum = 0)
    std::vector<textures::RgbaImage> variant_atlases;   // Атласы вариантов (skinnum = 1..N) с той же UV-раскладкой
    std::uint32_t total_vertices = 0;
};

struct ResolvedSlotSet {
    std::array<LoadedSlot, kBakeSlotCount> slots;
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

void SampleBilinearLocal(
    const textures::RgbaImage& src,
    float u,
    float v,
    std::uint8_t out_rgba[4]) noexcept {
    const float fx = std::clamp(u * static_cast<float>(src.width) - 0.5f,
                                0.0f, static_cast<float>(src.width - 1U));
    const float fy = std::clamp(v * static_cast<float>(src.height) - 0.5f,
                                0.0f, static_cast<float>(src.height - 1U));

    const auto x0 = static_cast<std::uint32_t>(std::floor(fx));
    const auto y0 = static_cast<std::uint32_t>(std::floor(fy));
    const std::uint32_t x1 = std::min(x0 + 1U, src.width - 1U);
    const std::uint32_t y1 = std::min(y0 + 1U, src.height - 1U);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);

    const auto px = [&](std::uint32_t x, std::uint32_t y) -> const std::uint8_t* {
        return src.pixels.data() + (static_cast<std::size_t>(y) * src.width + x) * 4U;
    };

    const std::uint8_t* p00 = px(x0, y0);
    const std::uint8_t* p10 = px(x1, y0);
    const std::uint8_t* p01 = px(x0, y1);
    const std::uint8_t* p11 = px(x1, y1);

    for (int ch = 0; ch < 4; ++ch) {
        const float top = static_cast<float>(p00[ch]) * (1.0f - tx) + static_cast<float>(p10[ch]) * tx;
        const float bot = static_cast<float>(p01[ch]) * (1.0f - tx) + static_cast<float>(p11[ch]) * tx;
        const float val = top * (1.0f - ty) + bot * ty;
        out_rgba[ch] = static_cast<std::uint8_t>(std::clamp(std::lround(val), 0L, 255L));
    }
}

void BlitTileIntoRegion(
    const textures::RgbaImage& src,
    textures::RgbaImage& dst,
    const textures::AtlasRegion& reg,
    std::uint32_t pad) noexcept {
    if (src.width == 0 || src.height == 0 || src.pixels.empty() || reg.width == 0 || reg.height == 0) {
        return;
    }

    const int dst_w = static_cast<int>(dst.width);
    const int dst_h = static_cast<int>(dst.height);
    const int ipad = static_cast<int>(pad);
    const int total_w = static_cast<int>(reg.width) + ipad * 2;
    const int total_h = static_cast<int>(reg.height) + ipad * 2;

    for (int ly = 0; ly < total_h; ++ly) {
        const int py = static_cast<int>(reg.y) - ipad + ly;
        if (py < 0 || py >= dst_h) {
            continue;
        }
        const int clamped_y = std::clamp(ly - ipad, 0, static_cast<int>(reg.height) - 1);
        const float v = (static_cast<float>(clamped_y) + 0.5f) / static_cast<float>(reg.height);

        for (int lx = 0; lx < total_w; ++lx) {
            const int px = static_cast<int>(reg.x) - ipad + lx;
            if (px < 0 || px >= dst_w) {
                continue;
            }
            const int clamped_x = std::clamp(lx - ipad, 0, static_cast<int>(reg.width) - 1);
            const float u = (static_cast<float>(clamped_x) + 0.5f) / static_cast<float>(reg.width);

            std::uint8_t rgba[4]{};
            SampleBilinearLocal(src, u, v, rgba);
            std::uint8_t* out = dst.pixels.data() +
                                (static_cast<std::size_t>(py) * dst.width + static_cast<std::size_t>(px)) * 4U;
            std::memcpy(out, rgba, 4U);
        }
    }
}

void ApplyColorGrade(
    textures::RgbaImage& image,
    const glm::vec3& tint_rgb,
    float saturation) noexcept {
    const bool need_tint =
        std::abs(tint_rgb.r - 1.0f) > 1e-3f ||
        std::abs(tint_rgb.g - 1.0f) > 1e-3f ||
        std::abs(tint_rgb.b - 1.0f) > 1e-3f;
    const bool need_sat = std::abs(saturation - 1.0f) > 1e-3f;
    if (!need_tint && !need_sat) {
        return;
    }

    const std::size_t count = static_cast<std::size_t>(image.width) * image.height;
    for (std::size_t i = 0; i < count; ++i) {
        std::uint8_t* p = image.pixels.data() + i * 4U;
        float r = static_cast<float>(p[0]) * (1.0f / 255.0f);
        float g = static_cast<float>(p[1]) * (1.0f / 255.0f);
        float b = static_cast<float>(p[2]) * (1.0f / 255.0f);

        if (need_sat) {
            const float luma = 0.299f * r + 0.587f * g + 0.114f * b;
            r = luma + (r - luma) * saturation;
            g = luma + (g - luma) * saturation;
            b = luma + (b - luma) * saturation;
        }
        if (need_tint) {
            r *= tint_rgb.r;
            g *= tint_rgb.g;
            b *= tint_rgb.b;
        }

        p[0] = static_cast<std::uint8_t>(std::clamp(std::lround(r * 255.0f), 0L, 255L));
        p[1] = static_cast<std::uint8_t>(std::clamp(std::lround(g * 255.0f), 0L, 255L));
        p[2] = static_cast<std::uint8_t>(std::clamp(std::lround(b * 255.0f), 0L, 255L));
    }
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

std::string MakeMaterialTileKey(
    const LoadedSlot& slot,
    const models::ModelMaterial& mat) {
    const std::string prefix = slot.tex_loader ? slot.tex_loader->Prefix() : std::string{};
    if (!mat.diffuse_texture_path.empty()) {
        return prefix + "|" + slot.asset_dir + "|" + mat.diffuse_texture_path;
    }
    char col_buf[64]{};
    std::snprintf(col_buf, sizeof(col_buf), "color|%.2f,%.2f,%.2f",
                  mat.diffuse_color.r, mat.diffuse_color.g, mat.diffuse_color.b);
    return std::string(col_buf);
}

textures::RgbaImage LoadMaterialImage(
    const LoadedSlot& slot,
    const models::ModelMaterial& mat,
    bool prefer_hd,
    std::vector<std::string>& out_warnings) {
    if (!mat.diffuse_texture_path.empty() && slot.tex_loader) {
        if (auto img = slot.tex_loader->LoadAssetTexture(
                mat.diffuse_texture_path, slot.asset_dir, prefer_hd)) {
            return *img;
        }
        out_warnings.push_back("Missing texture during bake: " + mat.diffuse_texture_path);
    }
    return MakeSolidColorTile(mat.diffuse_color);
}

// Применяет .skin-переопределение к лёгкой заглушке материалов слота без копирования вершин и анимаций
VariantSlotMaterials ResolveVariantSlotMaterials(
    const vfs::VirtualFileSystem& vfs,
    const LoadedSlot& slot,
    const std::string& override_skin_path,
    std::vector<std::string>& out_warnings) {
    VariantSlotMaterials out;
    if (!slot.asset) {
        return out;
    }

    const std::size_t mesh_count = slot.asset->meshes.size();
    out.per_submesh.resize(mesh_count);

    models::ModelAsset stub;
    stub.source_virtual_path = slot.asset->source_virtual_path;
    stub.format = slot.asset->format;
    stub.materials = slot.asset->materials;
    stub.meshes.resize(mesh_count);
    for (std::size_t m = 0; m < mesh_count; ++m) {
        stub.meshes[m].name = slot.asset->meshes[m].name;
        stub.meshes[m].material_index = slot.asset->meshes[m].material_index;
    }

    if (!override_skin_path.empty()) {
        if (const auto smap = models::Q3SkinParser::LoadFromVfs(vfs, override_skin_path)) {
            models::ModelLoader::ApplyQ3Skin(stub, *smap);
        } else {
            out_warnings.push_back("Skin variant file not found in VFS: " + override_skin_path);
        }
    }

    for (std::size_t m = 0; m < mesh_count; ++m) {
        const std::uint32_t midx = stub.meshes[m].material_index;
        if (midx < stub.materials.size()) {
            out.per_submesh[m] = stub.materials[midx];
        }
    }
    return out;
}

std::vector<ResolvedVariant> ResolveSkinVariants(
    const vfs::VirtualFileSystem& vfs,
    const ResolvedSlotSet& resolved,
    const models::ActorBakeRecipe& recipe,
    std::vector<std::string>& out_warnings) {
    std::vector<ResolvedVariant> out;
    out.reserve(recipe.skin_variants.size());

    for (std::size_t i = 0; i < recipe.skin_variants.size(); ++i) {
        const auto& src = recipe.skin_variants[i];
        ResolvedVariant rv;
        rv.name = src.name.empty() ? ("skin_" + std::to_string(i + 1U)) : src.name;
        rv.tint_rgb = src.tint_rgb;
        rv.saturation = src.saturation;

        const std::array<std::string, kBakeSlotCount> skin_paths = {
            src.primary_skin_path,
            src.upper_skin_path,
            src.head_skin_path,
            src.weapon_skin_path
        };

        for (std::size_t s = 0; s < kBakeSlotCount; ++s) {
            if (resolved.slots[s].asset) {
                rv.slots[s] = ResolveVariantSlotMaterials(
                    vfs, resolved.slots[s], skin_paths[s], out_warnings);
            }
        }
        out.push_back(std::move(rv));
    }

    return out;
}

BuiltTopology BuildTopologyAndAtlas(
    const ResolvedSlotSet& resolved,
    const std::vector<BakeSlotKind>& active_slots,
    const std::vector<ResolvedVariant>& variants,
    std::uint32_t atlas_size,
    bool prefer_hd,
    std::vector<std::string>& out_warnings) {
    BuiltTopology topo;
    std::vector<textures::AtlasTileInput> base_tiles;
    std::unordered_map<std::string, std::size_t> tile_by_key;

    // Запоминаем источник каждого тайла, чтобы собрать совпадающие по UV атласы вариантов
    struct TileSourceRef {
        BakeSlotKind slot = BakeSlotKind::Primary;
        std::size_t submesh_index = 0;
        std::string base_mat_key;
    };
    std::vector<TileSourceRef> tile_sources;

    struct RawPartInfo {
        BakeSlotKind slot = BakeSlotKind::Primary;
        std::size_t submesh_index = 0;
        std::size_t tile_index = 0;
    };
    std::vector<RawPartInfo> raw_parts;

    for (const auto kind : active_slots) {
        const auto s_idx = static_cast<std::size_t>(kind);
        const auto& sl = resolved.slots[s_idx];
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

            const std::string base_key = MakeMaterialTileKey(sl, mat);
            std::string composite_key = base_key;
            for (std::size_t v = 0; v < variants.size(); ++v) {
                const auto& vm = variants[v].slots[s_idx].per_submesh;
                if (m < vm.size()) {
                    composite_key += "|v" + std::to_string(v) + ":" + MakeMaterialTileKey(sl, vm[m]);
                }
            }

            std::size_t tile_idx = 0;
            if (const auto it = tile_by_key.find(composite_key); it != tile_by_key.end()) {
                tile_idx = it->second;
            } else {
                textures::AtlasTileInput tile;
                tile.key = composite_key;
                tile.image = LoadMaterialImage(sl, mat, prefer_hd, out_warnings);

                tile_idx = base_tiles.size();
                tile_by_key.emplace(composite_key, tile_idx);
                base_tiles.push_back(std::move(tile));
                tile_sources.push_back(TileSourceRef{ kind, m, base_key });
            }

            raw_parts.push_back(RawPartInfo{ kind, m, tile_idx });
        }
    }

    if (raw_parts.empty()) {
        throw std::runtime_error("ModelBaker: no visual submeshes found to bake");
    }

    constexpr std::uint32_t kAtlasPad = 2U;
    topo.atlas = textures::TextureAtlasPacker::Pack(base_tiles, atlas_size, kAtlasPad);

    // Собираем атласы всех вариантов в строго тех же прямоугольниках regions[]
    if (!variants.empty()) {
        const std::uint32_t pad = (base_tiles.size() == 1U) ? 0U : kAtlasPad;
        const std::uint32_t aw = topo.atlas.image.width;
        const std::uint32_t ah = topo.atlas.image.height;

        std::unordered_map<std::string, textures::RgbaImage> loaded_tex_cache;
        topo.variant_atlases.reserve(variants.size());

        for (const auto& var : variants) {
            textures::RgbaImage var_img;
            var_img.width = aw;
            var_img.height = ah;
            var_img.pixels.assign(static_cast<std::size_t>(aw) * ah * 4U, 0);
            for (std::size_t p = 0; p < static_cast<std::size_t>(aw) * ah; ++p) {
                var_img.pixels[p * 4U + 0] = 32;
                var_img.pixels[p * 4U + 1] = 32;
                var_img.pixels[p * 4U + 2] = 32;
                var_img.pixels[p * 4U + 3] = 255;
            }

            for (std::size_t t = 0; t < tile_sources.size(); ++t) {
                const auto& ref = tile_sources[t];
                const auto s_idx = static_cast<std::size_t>(ref.slot);
                const auto& sl = resolved.slots[s_idx];
                const auto& vm = var.slots[s_idx].per_submesh;

                const textures::RgbaImage* tile_src = &base_tiles[t].image;
                if (ref.submesh_index < vm.size()) {
                    const auto& var_mat = vm[ref.submesh_index];
                    const std::string var_key = MakeMaterialTileKey(sl, var_mat);
                    if (var_key != ref.base_mat_key) {
                        auto it = loaded_tex_cache.find(var_key);
                        if (it == loaded_tex_cache.end()) {
                            it = loaded_tex_cache.emplace(
                                                     var_key, LoadMaterialImage(sl, var_mat, prefer_hd, out_warnings)).first;
                        }
                        tile_src = &it->second;
                    }
                }

                BlitTileIntoRegion(*tile_src, var_img, topo.atlas.regions[t], pad);
            }

            ApplyColorGrade(var_img, var.tint_rgb, var.saturation);
            topo.variant_atlases.push_back(std::move(var_img));
        }
    }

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

std::filesystem::path SaveAtlasImagePair(
    const std::filesystem::path& actor_dir,
    const std::string& stem,
    const textures::RgbaImage& image,
    bool use_tga,
    const textures::Palette& q2_palette) {
    const std::filesystem::path hd_path = actor_dir / (stem + (use_tga ? ".tga" : ".png"));
    if (use_tga) {
        textures::TextureAtlasPacker::SaveTga24(hd_path, image);
    } else {
        textures::TextureAtlasPacker::SavePng(hd_path, image);
    }
    textures::TextureAtlasPacker::SavePcx8(actor_dir / (stem + ".pcx"), image, q2_palette);
    return hd_path;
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

    // 3. Резолвим мультискины и строим общую топологию + атласы
    const std::vector<ResolvedVariant> variants =
        ResolveSkinVariants(vfs, resolved, recipe, result.warnings);

    const auto atlas_size = static_cast<std::uint32_t>(std::clamp(recipe.atlas_size, 256, 4096));
    const BuiltTopology body_topo = BuildTopologyAndAtlas(
        resolved, body_slots, variants, atlas_size, prefer_hd_textures, result.warnings);

    std::optional<BuiltTopology> weapon_topo;
    if (export_separate_weapon) {
        const auto wep_atlas_size = std::min(atlas_size, 1024U);
        weapon_topo = BuildTopologyAndAtlas(
            resolved, { BakeSlotKind::Weapon }, variants, wep_atlas_size, prefer_hd_textures, result.warnings);
    }

    const bool use_tga = (recipe.skin_format == models::ActorSkinFormat::TgaRle);
    const std::string skin_ext = use_tga ? ".tga" : ".png";
    const std::string actor_vdir = "models/dequake/" + result.actor_id + "/";

    // 4. Формируем таблицу скинов и семплируем все кадры по 8 игровым состояниям
    models::Md2BakeInput body_md2;
    body_md2.skin_virtual_paths.reserve(1U + variants.size());
    body_md2.skin_virtual_paths.push_back(actor_vdir + "skin" + skin_ext);
    for (std::size_t i = 0; i < variants.size(); ++i) {
        body_md2.skin_virtual_paths.push_back(actor_vdir + "skin_" + std::to_string(i + 1U) + skin_ext);
    }
    body_md2.skin_virtual_path = body_md2.skin_virtual_paths.front();
    body_md2.skin_width = body_topo.atlas.image.width;
    body_md2.skin_height = body_topo.atlas.image.height;
    body_md2.max_vertices = static_cast<std::uint32_t>(std::clamp(recipe.max_vertices, 256, 2048));
    body_md2.uvs = body_topo.uvs;
    body_md2.indices = body_topo.indices;

    models::Md2BakeInput wep_md2;
    if (weapon_topo) {
        wep_md2.skin_virtual_paths.reserve(1U + variants.size());
        wep_md2.skin_virtual_paths.push_back(actor_vdir + "weapon_skin" + skin_ext);
        for (std::size_t i = 0; i < variants.size(); ++i) {
            wep_md2.skin_virtual_paths.push_back(
                actor_vdir + "weapon_skin_" + std::to_string(i + 1U) + skin_ext);
        }
        wep_md2.skin_virtual_path = wep_md2.skin_virtual_paths.front();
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

    // 5. Сохраняем все файлы пакета (базовый скин + варианты) на диск
    const std::filesystem::path actor_dir = output_root_dir / "models" / "dequake" / result.actor_id;
    std::filesystem::create_directories(actor_dir);

    const textures::Palette q2_palette = ResolveQuake2Palette(vfs);

    result.output_dir = actor_dir;
    result.skin_pcx_path = actor_dir / "skin.pcx";
    result.body_md2_path = actor_dir / "tris.md2";
    result.manifest_path = actor_dir / "actor.dqmodel.json";
    result.recipe_path = actor_dir / (result.actor_id + ".dqrecipe.json");

    const auto base_hd_path = SaveAtlasImagePair(actor_dir, "skin", body_topo.atlas.image, use_tga, q2_palette);
    if (use_tga) {
        result.skin_tga_path = base_hd_path;
    } else {
        result.skin_png_path = base_hd_path;
    }
    result.skin_names.push_back("default");
    result.skin_files.push_back(base_hd_path);

    for (std::size_t i = 0; i < body_topo.variant_atlases.size(); ++i) {
        const std::string stem = "skin_" + std::to_string(i + 1U);
        const auto var_hd = SaveAtlasImagePair(
            actor_dir, stem, body_topo.variant_atlases[i], use_tga, q2_palette);
        result.skin_names.push_back(variants[i].name);
        result.skin_files.push_back(var_hd);
    }

    result.body_stats = models::Md2Writer::SaveToFile(result.body_md2_path, body_md2);

    if (weapon_topo) {
        result.has_separate_weapon = true;
        result.weapon_md2_path = actor_dir / "weapon.md2";
        SaveAtlasImagePair(actor_dir, "weapon_skin", weapon_topo->atlas.image, use_tga, q2_palette);
        for (std::size_t i = 0; i < weapon_topo->variant_atlases.size(); ++i) {
            SaveAtlasImagePair(
                actor_dir,
                "weapon_skin_" + std::to_string(i + 1U),
                weapon_topo->variant_atlases[i],
                use_tga,
                q2_palette);
        }
        result.weapon_stats = models::Md2Writer::SaveToFile(result.weapon_md2_path, wep_md2);
    }

    result.total_frames = frame_cursor;

    // 6. Записываем манифест актёра actor.dqmodel.json (включая список мультискинов)
    nlohmann::json manifest;
    manifest["schema_version"] = 1;
    manifest["actor_id"] = result.actor_id;
    manifest["classname"] = "misc_actor_" + result.actor_id;
    manifest["display_name"] = recipe.display_name.empty() ? result.actor_id : recipe.display_name;
    manifest["model"] = actor_vdir + "tris.md2";
    if (result.has_separate_weapon) {
        manifest["weapon_model"] = actor_vdir + "weapon.md2";
    }
    manifest["mins"] = { -16, -16, -24 };
    manifest["maxs"] = {  16,  16,  32 };
    manifest["total_frames"] = result.total_frames;

    nlohmann::json skins_json = nlohmann::json::array();
    for (std::size_t i = 0; i < body_md2.skin_virtual_paths.size(); ++i) {
        skins_json.push_back({
            { "index", static_cast<int>(i) },
            { "name",  (i < result.skin_names.size()) ? result.skin_names[i] : ("skin_" + std::to_string(i)) },
            { "path",  body_md2.skin_virtual_paths[i] }
        });
    }
    manifest["skins"] = std::move(skins_json);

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
