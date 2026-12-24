#include "patches/BspTextureExporter.hpp"
#include "textures/TextureAtlasPacker.hpp"
#include "textures/WalWriter.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <unordered_map>

namespace dequake::patches {

namespace {

constexpr std::size_t kBspLumpCount = 19U;
constexpr std::size_t kLumpTexInfo = 5U;
constexpr std::size_t kLumpFaces = 6U;

#pragma pack(push, 1)
struct RawBspLump {
    std::uint32_t offset;
    std::uint32_t length;
};

struct RawBspHeader {
    char magic[4];
    std::int32_t version;
    RawBspLump lumps[kBspLumpCount];
};

struct RawTexInfo {
    float vecs[2][4];
    std::uint32_t flags;
    std::int32_t value;
    char texture[32];
    std::int32_t nexttexinfo;
};

struct RawFaceIbsp {
    std::uint16_t planenum;
    std::int16_t side;
    std::int32_t firstedge;
    std::int16_t numedges;
    std::int16_t texinfo;
    std::uint8_t styles[4];
    std::int32_t lightofs;
};

struct RawFaceQbsp {
    std::uint32_t planenum;
    std::int32_t side;
    std::int32_t firstedge;
    std::int32_t numedges;
    std::int32_t texinfo;
    std::uint8_t styles[4];
    std::int32_t lightofs;
};
#pragma pack(pop)

static_assert(sizeof(RawBspHeader) == 160, "Unexpected BSP header size");
static_assert(sizeof(RawTexInfo) == 76, "Unexpected texinfo_t size");
static_assert(sizeof(RawFaceIbsp) == 20, "Unexpected IBSP dface_t size");
static_assert(sizeof(RawFaceQbsp) == 28, "Unexpected QBSP dface_t size");

void ApplyGrade(textures::RgbaImage& img, const glm::vec3& tint_rgb, float saturation) noexcept {
    const bool need_tint =
        std::abs(tint_rgb.r - 1.0f) > 1e-3f ||
        std::abs(tint_rgb.g - 1.0f) > 1e-3f ||
        std::abs(tint_rgb.b - 1.0f) > 1e-3f;
    const bool need_sat = std::abs(saturation - 1.0f) > 1e-3f;
    if (!need_tint && !need_sat) {
        return;
    }

    const std::size_t count = static_cast<std::size_t>(img.width) * img.height;
    for (std::size_t i = 0; i < count; ++i) {
        std::uint8_t* p = img.pixels.data() + i * 4U;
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

std::optional<textures::RgbaImage> LoadSourceTextureFromAnyVfs(
    const vfs::VirtualFileSystem& vfs,
    const textures::TextureLoader& map_loader,
    std::string_view target_texture,
    bool prefer_hd) {
    const std::string norm = util::NormalizeVirtualPath(target_texture);
    if (norm.empty()) {
        return std::nullopt;
    }

    // 1. Пробуем как стандартное имя текстуры мира Quake II (textures/<name>)
    if (auto img = map_loader.LoadTexture(norm, prefer_hd)) {
        return img;
    }

    // 2. Пробуем как произвольный VFS-путь (Q3/Q4/RTCW/HD-пак)
    const std::string src_prefix = vfs.FindMountPrefix(norm);
    if (!src_prefix.empty() && src_prefix != map_loader.Prefix()) {
        textures::TextureLoader ext_loader(vfs, src_prefix);
        if (auto img = ext_loader.LoadAssetTexture(norm, {}, prefer_hd)) {
            return img;
        }
    }
    return map_loader.LoadAssetTexture(norm, {}, prefer_hd);
}

std::string MakeShortMapTag(std::string_view map_stem) {
    std::string out;
    for (unsigned char c : map_stem) {
        if (std::isalnum(c)) {
            out.push_back(static_cast<char>(std::tolower(c)));
            if (out.size() >= 8U) break;
        }
    }
    return out.empty() ? std::string("map") : out;
}

std::string MakeAliasKey(
    std::string_view target_tex,
    const glm::vec3& tint,
    float sat,
    std::uint32_t base_w,
    std::uint32_t base_h) {
    char buf[96]{};
    std::snprintf(buf, sizeof(buf), "|%.2f,%.2f,%.2f|%.2f|%ux%u",
                  tint.r, tint.g, tint.b, sat, base_w, base_h);
    return util::ToLowerAscii(util::NormalizeVirtualPath(target_tex)) + buf;
}

void CopyTexInfoName(char dst[32], std::string_view name) noexcept {
    std::memset(dst, 0, 32U);
    const std::size_t n = std::min<std::size_t>(name.size(), 31U);
    if (n > 0) {
        std::memcpy(dst, name.data(), n);
    }
}

std::vector<std::byte> RebuildBspWithLumps(
    std::span<const std::byte> orig_bsp,
    const RawBspHeader& orig_hdr,
    std::span<const std::byte> new_texinfo_lump,
    std::span<const std::byte> new_faces_lump) {
    std::array<std::vector<std::byte>, kBspLumpCount> lumps;
    for (std::size_t i = 0; i < kBspLumpCount; ++i) {
        if (i == kLumpTexInfo) {
            lumps[i].assign(new_texinfo_lump.begin(), new_texinfo_lump.end());
            continue;
        }
        if (i == kLumpFaces) {
            lumps[i].assign(new_faces_lump.begin(), new_faces_lump.end());
            continue;
        }
        const auto ofs = static_cast<std::size_t>(orig_hdr.lumps[i].offset);
        const auto len = static_cast<std::size_t>(orig_hdr.lumps[i].length);
        if (len == 0) {
            continue;
        }
        if (ofs > orig_bsp.size() || len > orig_bsp.size() - ofs) {
            throw std::runtime_error("BspTextureExporter: corrupted lump range in source BSP");
        }
        lumps[i].assign(
            orig_bsp.begin() + static_cast<std::ptrdiff_t>(ofs),
            orig_bsp.begin() + static_cast<std::ptrdiff_t>(ofs + len));
    }

    RawBspHeader out_hdr{};
    std::memcpy(out_hdr.magic, orig_hdr.magic, 4U);
    out_hdr.version = orig_hdr.version;

    std::size_t total_size = sizeof(RawBspHeader);
    for (std::size_t i = 0; i < kBspLumpCount; ++i) {
        total_size = (total_size + 3U) & ~std::size_t(3U);
        out_hdr.lumps[i].offset = static_cast<std::uint32_t>(total_size);
        out_hdr.lumps[i].length = static_cast<std::uint32_t>(lumps[i].size());
        total_size += lumps[i].size();
    }

    std::vector<std::byte> out(total_size, std::byte{ 0 });
    std::memcpy(out.data(), &out_hdr, sizeof(RawBspHeader));
    for (std::size_t i = 0; i < kBspLumpCount; ++i) {
        if (!lumps[i].empty()) {
            std::memcpy(out.data() + out_hdr.lumps[i].offset, lumps[i].data(), lumps[i].size());
        }
    }
    return out;
}

} // namespace

TextureExportReport BspTextureExporter::ExportToMod(
    const vfs::VirtualFileSystem& vfs,
    const textures::TextureLoader& map_tex_loader,
    const std::filesystem::path& mod_output_dir,
    const GlobalTextureRemapRules* global_rules,
    const MapTextureOverridePatch* map_patch,
    std::span<const std::byte> original_bsp_bytes,
    std::string_view map_stem,
    bool prefer_hd) {
    TextureExportReport report;
    if (mod_output_dir.empty()) {
        throw std::runtime_error("BspTextureExporter: empty mod output directory");
    }

    const textures::Palette& pal = map_tex_loader.DefaultPalette();

    // === Слой 1: глобальный ремап (textures/<orig>.png + .wal — без правки .bsp) ===
    if (global_rules && global_rules->HasRules()) {
        for (const auto& [orig_name, rule] : global_rules->Rules()) {
            const std::string src_key = rule.target_texture.empty() ? orig_name : rule.target_texture;
            auto img = LoadSourceTextureFromAnyVfs(vfs, map_tex_loader, src_key, prefer_hd);
            if (!img || !img->Valid()) {
                report.warnings.push_back("Global remap source texture not found: " + src_key);
                continue;
            }
            ApplyGrade(*img, rule.tint_rgb, rule.saturation);

            const glm::vec2 base_sz = map_tex_loader.ResolveBaseSize(orig_name);
            const auto bw = static_cast<std::uint32_t>(std::max(16.0f, std::round(base_sz.x)));
            const auto bh = static_cast<std::uint32_t>(std::max(16.0f, std::round(base_sz.y)));

            const std::filesystem::path rel_p(
                std::u8string_view(reinterpret_cast<const char8_t*>(orig_name.data()), orig_name.size()));
            const std::filesystem::path png_path = mod_output_dir / "textures" / (rel_p.string() + ".png");
            const std::filesystem::path wal_path = mod_output_dir / "textures" / (rel_p.string() + ".wal");

            textures::TextureAtlasPacker::SavePng(png_path, *img);
            textures::WalWriter::SaveToFile(wal_path, *img, pal, orig_name, bw, bh);
            ++report.global_textures_exported;
        }
    }

    // === Слой 2: карточные и поштучные правки (минимальный бинарный патч .bsp) ===
    if (!map_patch || !map_patch->HasChanges() || original_bsp_bytes.size() < sizeof(RawBspHeader)) {
        return report;
    }

    RawBspHeader hdr{};
    std::memcpy(&hdr, original_bsp_bytes.data(), sizeof(RawBspHeader));

    const bool is_ibsp = (std::memcmp(hdr.magic, "IBSP", 4) == 0 && hdr.version == 38);
    const bool is_qbsp = (std::memcmp(hdr.magic, "QBSP", 4) == 0 && hdr.version == 38);
    if (!is_ibsp && !is_qbsp) {
        report.warnings.push_back("Skipping BSP patch: unsupported BSP magic/version");
        return report;
    }

    const auto& ti_lump = hdr.lumps[kLumpTexInfo];
    const auto& fc_lump = hdr.lumps[kLumpFaces];
    if (ti_lump.offset + ti_lump.length > original_bsp_bytes.size() ||
        fc_lump.offset + fc_lump.length > original_bsp_bytes.size() ||
        ti_lump.length % sizeof(RawTexInfo) != 0) {
        throw std::runtime_error("BspTextureExporter: invalid TEXINFO or FACES lump in BSP");
    }

    std::vector<RawTexInfo> texinfos(ti_lump.length / sizeof(RawTexInfo));
    if (!texinfos.empty()) {
        std::memcpy(texinfos.data(), original_bsp_bytes.data() + ti_lump.offset, ti_lump.length);
    }

    std::vector<RawFaceIbsp> faces_ibsp;
    std::vector<RawFaceQbsp> faces_qbsp;
    std::size_t face_count = 0;

    if (is_ibsp) {
        if (fc_lump.length % sizeof(RawFaceIbsp) != 0) {
            throw std::runtime_error("BspTextureExporter: misaligned IBSP FACES lump");
        }
        face_count = fc_lump.length / sizeof(RawFaceIbsp);
        faces_ibsp.resize(face_count);
        if (face_count > 0) {
            std::memcpy(faces_ibsp.data(), original_bsp_bytes.data() + fc_lump.offset, fc_lump.length);
        }
    } else {
        if (fc_lump.length % sizeof(RawFaceQbsp) != 0) {
            throw std::runtime_error("BspTextureExporter: misaligned QBSP FACES lump");
        }
        face_count = fc_lump.length / sizeof(RawFaceQbsp);
        faces_qbsp.resize(face_count);
        if (face_count > 0) {
            std::memcpy(faces_qbsp.data(), original_bsp_bytes.data() + fc_lump.offset, fc_lump.length);
        }
    }

    const std::string stem = map_stem.empty()
        ? (map_patch->map_name.empty() ? std::string("map") : map_patch->map_name)
        : std::string(map_stem);
    const std::string short_tag = MakeShortMapTag(stem);

    std::unordered_map<std::string, std::string> alias_by_spec;
    int alias_counter = 1;

    auto ensure_exported_alias = [&](std::string_view target_tex,
                                     const glm::vec3& tint,
                                     float sat,
                                     std::uint32_t base_w,
                                     std::uint32_t base_h,
                                     std::uint32_t flags) -> std::string {
        const std::string norm_target = util::NormalizeVirtualPath(target_tex);
        const bool has_grade =
            std::abs(tint.r - 1.0f) > 1e-3f ||
            std::abs(tint.g - 1.0f) > 1e-3f ||
            std::abs(tint.b - 1.0f) > 1e-3f ||
            std::abs(sat - 1.0f) > 1e-3f;

        // Если это уже стандартная Q2-текстура (<= 31 символ, без цветокоррекции) — используем напрямую
        if (!has_grade && norm_target.size() <= 31U &&
            vfs.FindMountPrefix(norm_target).empty() &&
            !norm_target.starts_with("textures/") &&
            (vfs.Exists("textures/" + norm_target + ".wal") ||
             vfs.Exists("textures/" + norm_target + ".png") ||
             vfs.Exists("textures/" + norm_target + ".tga"))) {
            return norm_target;
        }

        const std::string spec_key = MakeAliasKey(norm_target, tint, sat, base_w, base_h);
        if (const auto it = alias_by_spec.find(spec_key); it != alias_by_spec.end()) {
            return it->second;
        }

        auto img = LoadSourceTextureFromAnyVfs(vfs, map_tex_loader, norm_target, prefer_hd);
        if (!img || !img->Valid()) {
            report.warnings.push_back("Map/face override texture not found: " + norm_target);
            return {};
        }
        ApplyGrade(*img, tint, sat);

        char alias_buf[32]{};
        std::snprintf(alias_buf, sizeof(alias_buf), "dq/%s_%03d", short_tag.c_str(), alias_counter++);
        const std::string alias(alias_buf);

        const std::filesystem::path png_path = mod_output_dir / "textures" / (alias + ".png");
        const std::filesystem::path wal_path = mod_output_dir / "textures" / (alias + ".wal");
        textures::TextureAtlasPacker::SavePng(png_path, *img);
        textures::WalWriter::SaveToFile(wal_path, *img, pal, alias, base_w, base_h, flags);

        alias_by_spec.emplace(spec_key, alias);
        ++report.map_aliases_exported;
        return alias;
    };

    // Слой 2a: карточные замены текстур (правим соответствующие RawTexInfo на месте)
    for (auto& ti : texinfos) {
        const std::size_t tlen = ::strnlen(ti.texture, sizeof(ti.texture));
        const std::string orig_name = util::NormalizeVirtualPath(std::string_view(ti.texture, tlen));
        const auto* mrule = map_patch->FindMapRemap(orig_name);
        if (!mrule) {
            continue;
        }
        const std::string src_key = mrule->target_texture.empty() ? orig_name : mrule->target_texture;
        const glm::vec2 base_sz = map_tex_loader.ResolveBaseSize(orig_name);
        const auto bw = static_cast<std::uint32_t>(std::max(16.0f, std::round(base_sz.x)));
        const auto bh = static_cast<std::uint32_t>(std::max(16.0f, std::round(base_sz.y)));

        const std::string alias = ensure_exported_alias(
            src_key, mrule->tint_rgb, mrule->saturation, bw, bh, ti.flags);
        if (alias.empty()) {
            continue;
        }
        CopyTexInfoName(ti.texture, alias);
        ti.nexttexinfo = -1; // Разрываем возможную цепочку анимированной текстуры
        ++report.patched_texinfos;
    }

    // Слой 2b: поштучные правки граней (дописываем новый RawTexInfo в конец и перенаправляем face.texinfo)
    for (const auto& [face_idx, fov] : map_patch->FaceOverrides()) {
        if (face_idx < 0 || static_cast<std::size_t>(face_idx) >= face_count) {
            report.warnings.push_back("Face index out of range in texture override: " + std::to_string(face_idx));
            continue;
        }

        const std::int32_t orig_ti_idx = is_ibsp
            ? static_cast<std::int32_t>(faces_ibsp[static_cast<std::size_t>(face_idx)].texinfo)
            : faces_qbsp[static_cast<std::size_t>(face_idx)].texinfo;
        if (orig_ti_idx < 0 || static_cast<std::size_t>(orig_ti_idx) >= texinfos.size()) {
            continue;
        }

        RawTexInfo cloned = texinfos[static_cast<std::size_t>(orig_ti_idx)];
        const std::size_t tlen = ::strnlen(cloned.texture, sizeof(cloned.texture));
        const std::string cur_tex = util::NormalizeVirtualPath(std::string_view(cloned.texture, tlen));
        const std::string src_key = fov.target_texture.empty()
            ? (fov.original_texture.empty() ? cur_tex : fov.original_texture)
            : fov.target_texture;

        const glm::vec2 base_sz = map_tex_loader.ResolveBaseSize(
            fov.original_texture.empty() ? cur_tex : fov.original_texture);
        const auto bw = static_cast<std::uint32_t>(std::max(16.0f, std::round(base_sz.x)));
        const auto bh = static_cast<std::uint32_t>(std::max(16.0f, std::round(base_sz.y)));

        if (fov.flags_override) {
            cloned.flags = *fov.flags_override;
        }
        if (std::abs(fov.scale_s) > 1e-4f && std::abs(fov.scale_s - 1.0f) > 1e-4f) {
            const float inv = 1.0f / fov.scale_s;
            cloned.vecs[0][0] *= inv;
            cloned.vecs[0][1] *= inv;
            cloned.vecs[0][2] *= inv;
            cloned.vecs[0][3] *= inv;
        }
        if (std::abs(fov.scale_t) > 1e-4f && std::abs(fov.scale_t - 1.0f) > 1e-4f) {
            const float inv = 1.0f / fov.scale_t;
            cloned.vecs[1][0] *= inv;
            cloned.vecs[1][1] *= inv;
            cloned.vecs[1][2] *= inv;
            cloned.vecs[1][3] *= inv;
        }
        cloned.vecs[0][3] += fov.shift_s;
        cloned.vecs[1][3] += fov.shift_t;

        if (!fov.target_texture.empty() || fov.HasColorGrade()) {
            const std::string alias = ensure_exported_alias(
                src_key, fov.tint_rgb, fov.saturation, bw, bh, cloned.flags);
            if (!alias.empty()) {
                CopyTexInfoName(cloned.texture, alias);
            }
        }
        cloned.nexttexinfo = -1;

        if (is_ibsp && texinfos.size() >= 32767U) {
            throw std::runtime_error("BspTextureExporter: IBSP texinfo limit (32767) exceeded");
        }

        const auto new_ti_idx = static_cast<std::int32_t>(texinfos.size());
        texinfos.push_back(cloned);

        if (is_ibsp) {
            faces_ibsp[static_cast<std::size_t>(face_idx)].texinfo = static_cast<std::int16_t>(new_ti_idx);
        } else {
            faces_qbsp[static_cast<std::size_t>(face_idx)].texinfo = new_ti_idx;
        }
        ++report.patched_faces;
    }

    if (report.patched_texinfos == 0 && report.patched_faces == 0) {
        return report;
    }

    const std::span<const std::byte> new_ti_span(
        reinterpret_cast<const std::byte*>(texinfos.data()),
        texinfos.size() * sizeof(RawTexInfo));
    const std::span<const std::byte> new_fc_span = is_ibsp
        ? std::span<const std::byte>(
              reinterpret_cast<const std::byte*>(faces_ibsp.data()),
              faces_ibsp.size() * sizeof(RawFaceIbsp))
        : std::span<const std::byte>(
              reinterpret_cast<const std::byte*>(faces_qbsp.data()),
              faces_qbsp.size() * sizeof(RawFaceQbsp));

    const auto out_bsp = RebuildBspWithLumps(original_bsp_bytes, hdr, new_ti_span, new_fc_span);

    const std::filesystem::path bsp_out_path = mod_output_dir / "maps" / (stem + ".bsp");
    std::filesystem::create_directories(bsp_out_path.parent_path());
    std::ofstream bsp_out(bsp_out_path, std::ios::binary | std::ios::trunc);
    if (!bsp_out.is_open()) {
        throw std::runtime_error("BspTextureExporter: failed to write " + bsp_out_path.string());
    }
    bsp_out.write(reinterpret_cast<const char*>(out_bsp.data()),
                  static_cast<std::streamsize>(out_bsp.size()));

    report.bsp_written = true;
    report.output_bsp_path = bsp_out_path;
    return report;
}

} // namespace dequake::patches