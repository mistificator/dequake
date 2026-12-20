#pragma once

#include "vfs/VirtualFileSystem.hpp"

#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <glm/vec3.hpp>

namespace dequake::models {

struct Q4HeadAttachment {
    std::string entity_def_name;       // Например, "char_marine_kane"
    std::string head_mesh_path;        // Полный виртуальный путь в VFS (с префиксом источника)
    std::string head_joint;            // Кость крепления на теле (напр. "Shoulders" или "neckcontrol")
    glm::vec3 head_offset{ 0.0f };     // Смещение из offsetHeadModel / offset_head
};

// Ленивый резолвер def/*.def для Quake 4 (id Tech 4): связывает тело .md5mesh с def_head и head_joint
class Q4AssemblyResolver {
public:
    Q4AssemblyResolver(const vfs::VirtualFileSystem& vfs, std::string source_prefix = {});

    // Возвращает все найденные в def/*.def варианты голов для данного тела .md5mesh
    std::vector<Q4HeadAttachment> FindHeadAttachments(std::string_view body_mesh_virtual_path) const;

    // Возвращает приоритетный вариант автосборки (из def/*.def или по фоллбэку в той же папке)
    std::optional<Q4HeadAttachment> ResolveDefaultHead(std::string_view body_mesh_virtual_path) const;

private:
    struct RawModelDef {
        std::string inherit;
        std::string mesh;
    };

    struct RawEntityDef {
        std::string inherit;
        std::unordered_map<std::string, std::string> props; // Ключи в lowercase
    };

    void EnsureLoaded() const;
    void ParseDefText(std::string_view text) const;
    void BuildBodyLookup() const;

    std::string ResolveModelMesh(
        const std::string& model_name_lower,
        int depth = 0) const;

    std::optional<std::string> ResolveEntityProperty(
        const std::string& def_name_lower,
        const std::string& key_lower,
        int depth = 0) const;

    std::string ResolveExistingVfsPath(std::string_view raw_path) const;

    const vfs::VirtualFileSystem& vfs_;
    std::string prefix_; // Пусто или оканчивается на '/'

    mutable std::mutex mutex_;
    mutable bool loaded_ = false;
    mutable std::unordered_map<std::string, RawModelDef> model_defs_;
    mutable std::unordered_map<std::string, RawEntityDef> entity_defs_;
    // Ключ: полный виртуальный путь тела .md5mesh (включая prefix_)
    mutable std::unordered_map<std::string, std::vector<Q4HeadAttachment>> heads_by_body_;
};

} // namespace dequake::models