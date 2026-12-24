#pragma once

#include "models/ActorBakeRecipe.hpp"
#include "models/Md2Writer.hpp"
#include "models/Md5Writer.hpp"
#include "models/ModelTypes.hpp"
#include "textures/TextureLoader.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace dequake::render {

struct BakePreloadedScene {
    std::shared_ptr<const models::ModelAsset> primary;
    std::shared_ptr<const models::ModelAsset> upper;
    std::shared_ptr<const models::ModelAsset> head;
    std::shared_ptr<const models::ModelAsset> weapon;

    std::shared_ptr<textures::TextureLoader> primary_tex_loader;
    std::shared_ptr<textures::TextureLoader> upper_tex_loader;
    std::shared_ptr<textures::TextureLoader> head_tex_loader;
    std::shared_ptr<textures::TextureLoader> weapon_tex_loader;
};

struct BakedAnimRange {
    int first_frame = -1;
    int last_frame = -1;
    int fps = 10;
    int fire_frame = -1; // Относительный индекс кадра выстрела внутри состояния
    bool loop = true;

    bool Valid() const noexcept { return first_frame >= 0 && last_frame >= first_frame; }
};

struct ModelBakeResult {
    std::string actor_id;
    std::filesystem::path output_dir;          // <mod_root>/models/dequake/<actor_id>
    std::filesystem::path body_md2_path;       // .../tris.md2
    std::filesystem::path body_md5mesh_path;   // .../md5/tris.md5mesh (если export_md5)
    std::filesystem::path body_md5anim_path;   // .../md5/tris.md5anim (если export_md5)
    std::filesystem::path skin_tga_path;       // .../skin.tga (если выбран TgaRle)
    std::filesystem::path skin_png_path;       // .../skin.png (если выбран Png)
    std::filesystem::path skin_pcx_path;       // .../skin.pcx (<= 256x256 фоллбэк)
    std::filesystem::path weapon_md2_path;     // .../weapon.md2 (если SeparateVWeap)
    std::filesystem::path weapon_md5mesh_path; // .../md5/weapon.md5mesh
    std::filesystem::path weapon_md5anim_path; // .../md5/weapon.md5anim
    std::filesystem::path manifest_path;       // .../actor.dqmodel.json
    std::filesystem::path recipe_path;         // .../<actor_id>.dqrecipe.json

    std::vector<std::string> skin_names;           // Имена всех запечённых скинов (0 = "default", 1..N = варианты)
    std::vector<std::filesystem::path> skin_files; // Сохранённые HD-файлы скинов (skin.png, skin_1.png, ...)

    models::Md2WriteStats body_stats;
    models::Md2WriteStats weapon_stats;
    models::Md5WriteStats body_md5_stats;
    models::Md5WriteStats weapon_md5_stats;
    bool has_separate_weapon = false;
    bool has_md5 = false;
    bool has_weapon_md5 = false;
    int total_frames = 0;

    std::array<BakedAnimRange, models::kActorAnimSlotCount> anim_ranges{};
    std::vector<std::string> warnings;
};

class ModelBaker {
public:
    static ModelBakeResult BakeActor(
        const vfs::VirtualFileSystem& vfs,
        const models::ActorBakeRecipe& recipe,
        const std::filesystem::path& output_root_dir,
        const BakePreloadedScene* preloaded = nullptr,
        bool prefer_hd_textures = true);
};

} // namespace dequake::render
