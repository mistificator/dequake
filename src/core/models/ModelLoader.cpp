#include "models/ModelLoader.hpp"
#include "models/AssimpModelLoader.hpp"
#include "models/Md2Loader.hpp"
#include "models/Md3Loader.hpp"
#include "models/Q3AnimConfig.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <unordered_set>

namespace dequake::models {

namespace {

std::string ParentDir(std::string_view path) {
    const std::size_t slash = path.rfind('/');
    if (slash == std::string_view::npos) {
        return {};
    }
    return std::string(path.substr(0, slash + 1));
}

std::string FileStem(std::string_view path) {
    const std::size_t slash = path.rfind('/');
    const std::string_view file = (slash == std::string_view::npos) ? path : path.substr(slash + 1);
    const std::size_t dot = file.rfind('.');
    return std::string((dot == std::string_view::npos) ? file : file.substr(0, dot));
}

// Для Q2 моделей игроков (players/male/tris.md2) список скинов в заголовке MD2 часто пуст —
// подбираем первый скин в той же папке (пропуская иконки HUD *_i.pcx)
void TryAssignFallbackMd2Skin(const vfs::VirtualFileSystem& vfs, ModelAsset& asset) {
    if (asset.materials.empty()) {
        return;
    }
    for (const auto& mat : asset.materials) {
        if (!mat.diffuse_texture_path.empty()) {
            return;
        }
    }

    const std::string dir = ParentDir(asset.source_virtual_path);
    if (dir.empty()) {
        return;
    }

    static constexpr std::array<std::string_view, 4> kSkinExts = { ".pcx", ".png", ".tga", ".jpg" };
    static constexpr std::array<std::string_view, 3> kPreferredStems = { "grunt", "athena", "oni911" };

    std::string first_candidate;
    for (const auto ext : kSkinExts) {
        for (const auto& entry : vfs.FindByExtension(ext)) {
            const std::string& p = entry.virtual_path;
            if (!p.starts_with(dir) || p.find('/', dir.size()) != std::string::npos) {
                continue;
            }
            const std::string stem = FileStem(p);
            if (stem.ends_with("_i") || stem == "weapon" || stem.starts_with("w_")) {
                continue;
            }
            for (const auto pref : kPreferredStems) {
                if (stem == pref) {
                    asset.materials[0].diffuse_texture_path = p;
                    return;
                }
            }
            if (first_candidate.empty() && !stem.starts_with("ctf_")) {
                first_candidate = p;
            }
        }
    }

    if (!first_candidate.empty()) {
        asset.materials[0].diffuse_texture_path = first_candidate;
    }
}

} // namespace

ModelAsset ModelLoader::LoadFromVfs(
    const vfs::VirtualFileSystem& vfs,
    std::string_view virtual_path,
    const ModelLoadOptions& options) {
    const std::string norm = vfs::VirtualFileSystem::NormalizePath(virtual_path);
    const ModelFormat fmt = AssimpModelLoader::DetectFormatFromPath(norm);

    if (fmt == ModelFormat::Md2) {
        ModelAsset asset = Md2Loader::LoadFromVfs(vfs, norm);
        TryAssignFallbackMd2Skin(vfs, asset);
        return asset;
    }

    if (fmt == ModelFormat::Md3) {
        ModelAsset asset = Md3Loader::LoadFromVfs(vfs, norm);

        if (options.apply_default_q3_skin) {
            const auto skins = Q3SkinParser::FindSkinsForModel(vfs, norm);
            if (!skins.empty()) {
                if (const auto skin_map = Q3SkinParser::LoadFromVfs(vfs, skins[0].virtual_path)) {
                    ApplyQ3Skin(asset, *skin_map);
                }
            }
        }

        if (options.apply_q3_anim_cfg && asset.HasMorphFrames()) {
            const Q3ModelPart part = Q3AnimConfig::DetectPartFromPath(norm);
            if (part == Q3ModelPart::Lower || part == Q3ModelPart::Upper) {
                if (const auto anim_cfg = Q3AnimConfig::LoadForModel(vfs, norm)) {
                    const std::size_t total_frames = asset.meshes[0].morph_frames.size();
                    auto named_clips = anim_cfg->BuildClipsForPart(part, total_frames);
                    if (!named_clips.empty()) {
                        // Оставляем "all_frames" в конце списка для полной прокрутки
                        AnimationClip all_clip = asset.animations.empty()
                            ? AnimationClip{}
                            : std::move(asset.animations[0]);
                        asset.animations = std::move(named_clips);
                        if (all_clip.frame_count > 0) {
                            asset.animations.push_back(std::move(all_clip));
                        }
                    }
                }
            }
        }

        return asset;
    }

    // MD5, glTF, GLB, FBX, OBJ -> Assimp поверх read-only VFS
    ModelAsset asset = AssimpModelLoader::LoadFromVfs(vfs, norm, options);
    if (!options.md5anim_override_path.empty() && !asset.animations.empty()) {
        asset.animations[0].name = FileStem(options.md5anim_override_path);
    }
    return asset;
}

void ModelLoader::ApplyQ3Skin(ModelAsset& asset, const Q3SkinMap& skin) {
    for (const auto& sub : asset.meshes) {
        if (sub.material_index >= asset.materials.size()) {
            continue;
        }
        auto tex = skin.FindTextureForSurface(sub.name);
        if (!tex) {
            tex = skin.FindTextureForSurface(asset.materials[sub.material_index].name);
        }
        if (tex) {
            asset.materials[sub.material_index].diffuse_texture_path = std::string(*tex);
        }
    }
}

std::vector<std::string> ModelLoader::FindExternalMd5Animations(
    const vfs::VirtualFileSystem& vfs,
    std::string_view md5mesh_virtual_path) {
    const std::string norm = vfs::VirtualFileSystem::NormalizePath(md5mesh_virtual_path);
    const std::string dir = ParentDir(norm);

    std::vector<std::string> result;
    if (dir.empty()) {
        return result;
    }

    for (const auto& entry : vfs.FindInDirectory(dir, ".md5anim", true)) {
        result.push_back(entry.virtual_path);
    }
    return result;
}

std::optional<AnimationClip> ModelLoader::LoadExternalMd5Animation(
    const vfs::VirtualFileSystem& vfs,
    std::string_view md5mesh_virtual_path,
    std::string_view md5anim_virtual_path,
    std::string_view base_prefix) {
    ModelLoadOptions opts;
    opts.calc_tangents = false;
    opts.base_prefix = std::string(base_prefix);
    opts.md5anim_override_path = vfs::VirtualFileSystem::NormalizePath(md5anim_virtual_path);

    ModelAsset loaded = AssimpModelLoader::LoadFromVfs(vfs, md5mesh_virtual_path, opts);
    if (loaded.animations.empty()) {
        return std::nullopt;
    }

    AnimationClip clip = std::move(loaded.animations[0]);
    clip.name = FileStem(opts.md5anim_override_path);
    return clip;
}

std::vector<vfs::FileEntry> ModelLoader::ListSupportedModels(const vfs::VirtualFileSystem& vfs) {
    static constexpr std::array<std::string_view, 7> kExts = {
        ".md2", ".md3", ".md5mesh", ".gltf", ".glb", ".fbx", ".obj"
    };

    std::vector<vfs::FileEntry> out;
    std::unordered_set<std::string> seen;

    for (const auto ext : kExts) {
        auto entries = vfs.FindByExtension(ext);
        for (auto& e : entries) {
            if (seen.insert(e.virtual_path).second) {
                out.push_back(std::move(e));
            }
        }
    }

    std::sort(out.begin(), out.end(), [](const vfs::FileEntry& a, const vfs::FileEntry& b) {
        return a.virtual_path < b.virtual_path;
    });
    return out;
}

} // namespace dequake::models
