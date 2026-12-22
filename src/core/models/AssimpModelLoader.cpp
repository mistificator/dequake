#include "models/AssimpModelLoader.hpp"
#include "models/AssimpVfsIOSystem.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include <assimp/Importer.hpp>
#include <assimp/postprocess.h>
#include <assimp/scene.h>

#include <glm/common.hpp>
#include <glm/matrix.hpp>

namespace dequake::models {

namespace {

std::string ToLowerAscii(std::string_view sv) {
    std::string out(sv.size(), '\0');
    std::transform(sv.begin(), sv.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

// aiMatrix4x4 — построчная (row-major), glm::mat4 — по столбцам (column-major)
glm::mat4 ToGlm(const aiMatrix4x4& m) noexcept {
    glm::mat4 r(1.0f);
    r[0][0] = m.a1; r[1][0] = m.a2; r[2][0] = m.a3; r[3][0] = m.a4;
    r[0][1] = m.b1; r[1][1] = m.b2; r[2][1] = m.b3; r[3][1] = m.b4;
    r[0][2] = m.c1; r[1][2] = m.c2; r[2][2] = m.c3; r[3][2] = m.c4;
    r[0][3] = m.d1; r[1][3] = m.d2; r[2][3] = m.d3; r[3][3] = m.d4;
    return r;
}

std::string ParentDir(std::string_view path) {
    const std::size_t slash = path.rfind('/');
    if (slash == std::string_view::npos) {
        return {};
    }
    return std::string(path.substr(0, slash + 1));
}

void InsertBoneWeight(ModelVertex& v, std::int32_t bone_id, float weight) noexcept {
    if (weight <= 0.0f) {
        return;
    }

    std::size_t target = kMaxBoneInfluences;
    float min_weight = weight;

    for (std::size_t i = 0; i < kMaxBoneInfluences; ++i) {
        if (v.bone_ids[i] < 0) {
            target = i;
            break;
        }
        if (v.bone_weights[i] < min_weight) {
            min_weight = v.bone_weights[i];
            target = i;
        }
    }

    if (target < kMaxBoneInfluences) {
        v.bone_ids[target] = bone_id;
        v.bone_weights[target] = weight;
    }
}

void NormalizeBoneWeights(ModelVertex& v) noexcept {
    float sum = 0.0f;
    for (std::size_t i = 0; i < kMaxBoneInfluences; ++i) {
        if (v.bone_ids[i] >= 0) {
            sum += v.bone_weights[i];
        }
    }
    if (sum > 1e-6f) {
        const float inv = 1.0f / sum;
        for (std::size_t i = 0; i < kMaxBoneInfluences; ++i) {
            if (v.bone_ids[i] >= 0) {
                v.bone_weights[i] *= inv;
            }
        }
    }
}

int FlattenNodeHierarchy(
    const aiNode* ai_node,
    int parent_index,
    const std::vector<int>& mesh_remap,
    ModelAsset& asset) {
    const int my_index = static_cast<int>(asset.nodes.size());

    ModelNode node;
    node.name = ai_node->mName.C_Str();
    node.parent_index = parent_index;
    node.local_transform = ToGlm(ai_node->mTransformation);

    const std::string lower_name = ToLowerAscii(node.name);
    node.is_tag = lower_name.starts_with("tag_");

    if (const auto it = asset.bone_index_by_name.find(node.name); it != asset.bone_index_by_name.end()) {
        node.bone_index = it->second;
    }

    node.mesh_indices.reserve(ai_node->mNumMeshes);
    for (unsigned int i = 0; i < ai_node->mNumMeshes; ++i) {
        const unsigned int raw_idx = ai_node->mMeshes[i];
        if (raw_idx < mesh_remap.size() && mesh_remap[raw_idx] >= 0) {
            node.mesh_indices.push_back(static_cast<std::uint32_t>(mesh_remap[raw_idx]));
        }
    }

    asset.nodes.push_back(std::move(node));

    for (unsigned int i = 0; i < ai_node->mNumChildren; ++i) {
        const int child_idx = FlattenNodeHierarchy(ai_node->mChildren[i], my_index, mesh_remap, asset);
        asset.nodes[static_cast<std::size_t>(my_index)].children.push_back(child_idx);
    }

    return my_index;
}

void ComputeModelBounds(ModelAsset& asset) {
    glm::vec3 bmin(std::numeric_limits<float>::max());
    glm::vec3 bmax(std::numeric_limits<float>::lowest());
    bool has_verts = false;

    auto expand_mesh = [&](const ModelSubMesh& mesh, const glm::mat4& xform) {
        for (const auto& v : mesh.vertices) {
            const glm::vec3 p = glm::vec3(xform * glm::vec4(v.position, 1.0f));
            bmin = glm::min(bmin, p);
            bmax = glm::max(bmax, p);
            has_verts = true;
        }
    };

    if (asset.HasSkeleton() || asset.nodes.empty()) {
        // У скиннинговых моделей вершины уже заданы в bind-pose пространстве модели
        for (const auto& mesh : asset.meshes) {
            expand_mesh(mesh, glm::mat4(1.0f));
        }
    } else {
        // Для жёстких иерархических моделей учитываем трансформации узлов в пространстве корня
        std::vector<bool> visited_mesh(asset.meshes.size(), false);
        auto traverse = [&](auto&& self, int node_idx, const glm::mat4& parent_xform) -> void {
            const auto& node = asset.nodes[static_cast<std::size_t>(node_idx)];
            const glm::mat4 world = parent_xform * node.local_transform;
            const glm::mat4 model_space = asset.global_inverse_transform * world;
            for (std::uint32_t m_idx : node.mesh_indices) {
                if (m_idx < asset.meshes.size()) {
                    expand_mesh(asset.meshes[m_idx], model_space);
                    visited_mesh[m_idx] = true;
                }
            }
            for (int child : node.children) {
                self(self, child, world);
            }
        };

        traverse(traverse, 0, glm::mat4(1.0f));

        for (std::size_t i = 0; i < asset.meshes.size(); ++i) {
            if (!visited_mesh[i]) {
                expand_mesh(asset.meshes[i], glm::mat4(1.0f));
            }
        }
    }

    if (has_verts) {
        asset.bounds_min = bmin;
        asset.bounds_max = bmax;
    }
}

} // namespace

ModelFormat AssimpModelLoader::DetectFormatFromPath(std::string_view virtual_path) noexcept {
    const std::string lower = ToLowerAscii(virtual_path);
    if (lower.ends_with(".md2")) return ModelFormat::Md2;
    if (lower.ends_with(".md3")) return ModelFormat::Md3;
    if (lower.ends_with(".mdc")) return ModelFormat::Mdc;
    if (lower.ends_with(".mds")) return ModelFormat::Mds;
    if (lower.ends_with(".md5mesh") || lower.ends_with(".md5anim")) return ModelFormat::Md5;
    if (lower.ends_with(".iqm")) return ModelFormat::Iqm;
    if (lower.ends_with(".gltf") || lower.ends_with(".glb")) return ModelFormat::Gltf;
    if (lower.ends_with(".fbx")) return ModelFormat::Fbx;
    if (lower.ends_with(".obj")) return ModelFormat::Obj;
    return ModelFormat::Other;
}

ModelAsset AssimpModelLoader::LoadFromVfs(
    const vfs::VirtualFileSystem& vfs,
    std::string_view virtual_path,
    const ModelLoadOptions& options) {
    const std::string norm_path = vfs::VirtualFileSystem::NormalizePath(virtual_path);
    if (norm_path.empty() || !vfs.Exists(norm_path)) {
        throw std::runtime_error("Model not found in VFS: " + std::string(virtual_path));
    }

    const std::string prefix = options.base_prefix.empty()
                                   ? vfs.FindMountPrefix(norm_path)
                                   : options.base_prefix;

    Assimp::Importer importer;
    importer.SetIOHandler(new AssimpVfsIOSystem(
        vfs, prefix, ParentDir(norm_path), options.md5anim_override_path));

    unsigned int flags =
        aiProcess_Triangulate |
        aiProcess_GenSmoothNormals |
        aiProcess_JoinIdenticalVertices |
        aiProcess_LimitBoneWeights;

    if (options.flip_uvs) {
        flags |= aiProcess_FlipUVs;
    }
    if (options.calc_tangents) {
        flags |= aiProcess_CalcTangentSpace;
    }

    const aiScene* scene = importer.ReadFile(norm_path, flags);
    if (!scene || !scene->mRootNode || (scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE) != 0) {
        throw std::runtime_error(
            "Assimp failed to load '" + norm_path + "': " + std::string(importer.GetErrorString()));
    }

    ModelAsset asset;
    asset.source_virtual_path = norm_path;
    asset.format = DetectFormatFromPath(norm_path);
    asset.global_inverse_transform = glm::inverse(ToGlm(scene->mRootNode->mTransformation));

    // 1. Материалы (гарантируем минимум 1 материал-заглушку для безопасной индексации)
    asset.materials.reserve(std::max<unsigned int>(scene->mNumMaterials, 1U));
    for (unsigned int i = 0; i < scene->mNumMaterials; ++i) {
        const aiMaterial* ai_mat = scene->mMaterials[i];
        ModelMaterial mat;

        aiString mat_name;
        if (ai_mat->Get(AI_MATKEY_NAME, mat_name) == AI_SUCCESS) {
            mat.name = mat_name.C_Str();
        }

        aiColor4D diff(1.0f, 1.0f, 1.0f, 1.0f);
        if (ai_mat->Get(AI_MATKEY_COLOR_DIFFUSE, diff) == AI_SUCCESS) {
            mat.diffuse_color = glm::vec4(diff.r, diff.g, diff.b, diff.a);
        }

        aiString tex_path;
        if (ai_mat->GetTexture(aiTextureType_DIFFUSE, 0, &tex_path) == AI_SUCCESS ||
            ai_mat->GetTexture(aiTextureType_BASE_COLOR, 0, &tex_path) == AI_SUCCESS) {
            mat.diffuse_texture_path = vfs::VirtualFileSystem::NormalizePath(tex_path.C_Str());
        } else if (!mat.name.empty() &&
                   (asset.format == ModelFormat::Md5 || mat.name.find('/') != std::string::npos)) {
            mat.diffuse_texture_path = vfs::VirtualFileSystem::NormalizePath(mat.name);
        }

        asset.materials.push_back(std::move(mat));
    }
    if (asset.materials.empty()) {
        asset.materials.push_back(ModelMaterial{ "default", {}, glm::vec4(1.0f) });
    }

    // 2. Меши, вершины и веса костей
    std::vector<int> mesh_remap(scene->mNumMeshes, -1);
    asset.meshes.reserve(scene->mNumMeshes);

    for (unsigned int m = 0; m < scene->mNumMeshes; ++m) {
        const aiMesh* ai_mesh = scene->mMeshes[m];
        if (!ai_mesh || ai_mesh->mNumVertices == 0) {
            continue;
        }

        mesh_remap[m] = static_cast<int>(asset.meshes.size());

        ModelSubMesh sub;
        sub.name = ai_mesh->mName.C_Str();
        sub.material_index = (ai_mesh->mMaterialIndex < asset.materials.size())
                                 ? ai_mesh->mMaterialIndex
                                 : 0;

        sub.vertices.resize(ai_mesh->mNumVertices);
        for (unsigned int v = 0; v < ai_mesh->mNumVertices; ++v) {
            auto& dst = sub.vertices[v];
            const auto& p = ai_mesh->mVertices[v];
            dst.position = glm::vec3(p.x, p.y, p.z);

            if (ai_mesh->HasNormals()) {
                const auto& n = ai_mesh->mNormals[v];
                dst.normal = glm::vec3(n.x, n.y, n.z);
            }
            if (ai_mesh->HasTextureCoords(0)) {
                const auto& uv = ai_mesh->mTextureCoords[0][v];
                dst.uv = glm::vec2(uv.x, uv.y);
            }
            if (ai_mesh->HasTangentsAndBitangents()) {
                const auto& t = ai_mesh->mTangents[v];
                dst.tangent = glm::vec4(t.x, t.y, t.z, 1.0f);
            }
        }

        if (ai_mesh->HasBones()) {
            for (unsigned int b = 0; b < ai_mesh->mNumBones; ++b) {
                const aiBone* ai_bone = ai_mesh->mBones[b];
                if (!ai_bone) {
                    continue;
                }
                const std::string bone_name = ai_bone->mName.C_Str();

                int bone_idx = -1;
                if (const auto it = asset.bone_index_by_name.find(bone_name);
                    it != asset.bone_index_by_name.end()) {
                    bone_idx = it->second;
                } else {
                    bone_idx = static_cast<int>(asset.bones.size());
                    asset.bones.push_back(BoneInfo{ bone_name, ToGlm(ai_bone->mOffsetMatrix) });
                    asset.bone_index_by_name[bone_name] = bone_idx;
                }

                for (unsigned int w = 0; w < ai_bone->mNumWeights; ++w) {
                    const auto& wt = ai_bone->mWeights[w];
                    if (wt.mVertexId < sub.vertices.size()) {
                        InsertBoneWeight(sub.vertices[wt.mVertexId], bone_idx, wt.mWeight);
                    }
                }
            }

            for (auto& v : sub.vertices) {
                NormalizeBoneWeights(v);
            }
        }

        sub.indices.reserve(static_cast<std::size_t>(ai_mesh->mNumFaces) * 3);
        for (unsigned int f = 0; f < ai_mesh->mNumFaces; ++f) {
            const aiFace& face = ai_mesh->mFaces[f];
            if (face.mNumIndices == 3) {
                sub.indices.push_back(face.mIndices[0]);
                sub.indices.push_back(face.mIndices[1]);
                sub.indices.push_back(face.mIndices[2]);
            }
        }

        asset.meshes.push_back(std::move(sub));
    }

    // 3. Иерархия узлов (кости, теги и привязка сабмешей)
    FlattenNodeHierarchy(scene->mRootNode, -1, mesh_remap, asset);

    // 4. Расчёт габаритов AABB с учётом иерархии узлов
    ComputeModelBounds(asset);

    // 5. Скелетные анимации
    asset.animations.reserve(scene->mNumAnimations);
    for (unsigned int a = 0; a < scene->mNumAnimations; ++a) {
        const aiAnimation* ai_anim = scene->mAnimations[a];
        if (!ai_anim) {
            continue;
        }

        AnimationClip clip;
        clip.name = ai_anim->mName.C_Str();
        clip.kind = AnimationKind::Skeletal;
        clip.duration_ticks = ai_anim->mDuration;
        clip.ticks_per_second = (ai_anim->mTicksPerSecond > 1e-4) ? ai_anim->mTicksPerSecond : 24.0;

        clip.channels.reserve(ai_anim->mNumChannels);
        for (unsigned int c = 0; c < ai_anim->mNumChannels; ++c) {
            const aiNodeAnim* ai_ch = ai_anim->mChannels[c];
            if (!ai_ch) {
                continue;
            }

            NodeAnimChannel ch;
            ch.node_name = ai_ch->mNodeName.C_Str();

            ch.position_keys.reserve(ai_ch->mNumPositionKeys);
            for (unsigned int k = 0; k < ai_ch->mNumPositionKeys; ++k) {
                const auto& kv = ai_ch->mPositionKeys[k];
                ch.position_keys.push_back(VecKey{ kv.mTime, glm::vec3(kv.mValue.x, kv.mValue.y, kv.mValue.z) });
            }

            ch.rotation_keys.reserve(ai_ch->mNumRotationKeys);
            for (unsigned int k = 0; k < ai_ch->mNumRotationKeys; ++k) {
                const auto& kr = ai_ch->mRotationKeys[k];
                ch.rotation_keys.push_back(QuatKey{
                    kr.mTime,
                    glm::quat(kr.mValue.w, kr.mValue.x, kr.mValue.y, kr.mValue.z)
                });
            }

            ch.scale_keys.reserve(ai_ch->mNumScalingKeys);
            for (unsigned int k = 0; k < ai_ch->mNumScalingKeys; ++k) {
                const auto& ks = ai_ch->mScalingKeys[k];
                ch.scale_keys.push_back(VecKey{ ks.mTime, glm::vec3(ks.mValue.x, ks.mValue.y, ks.mValue.z) });
            }

            clip.channels.push_back(std::move(ch));
        }

        asset.animations.push_back(std::move(clip));
    }

    return asset;
}

} // namespace dequake::models
