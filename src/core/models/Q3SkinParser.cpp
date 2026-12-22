#include "models/Q3SkinParser.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>

namespace dequake::models {

std::optional<std::string_view> Q3SkinMap::FindTextureForSurface(std::string_view surface_name) const {
    const std::string key = util::ToLowerTrimmed(surface_name);
    if (const auto it = surface_textures.find(key); it != surface_textures.end()) {
        return it->second;
    }
    return std::nullopt;
}

Q3SkinMap Q3SkinParser::Parse(std::string_view skin_text, std::string source_virtual_path) {
    Q3SkinMap result;
    result.source_virtual_path = std::move(source_virtual_path);

    std::size_t pos = 0;
    while (pos <= skin_text.size()) {
        const std::size_t nl = skin_text.find('\n', pos);
        const std::size_t len = (nl == std::string_view::npos) ? (skin_text.size() - pos) : (nl - pos);
        std::string_view line = util::TrimAscii(skin_text.substr(pos, len));

        if (!line.empty() && !line.starts_with("//")) {
            const std::size_t comma = line.find(',');
            if (comma != std::string_view::npos) {
                const std::string surface = util::ToLowerTrimmed(line.substr(0, comma));
                const std::string_view raw_tex = util::TrimAscii(line.substr(comma + 1));

                // Пропускаем пустые привязки тегов (например, "tag_head,")
                if (!surface.empty() && !raw_tex.empty()) {
                    const std::string norm_tex = util::NormalizeVirtualPath(raw_tex);
                    if (!norm_tex.empty()) {
                        result.surface_textures[surface] = norm_tex;
                    }
                }
            }
        }

        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }

    return result;
}

std::optional<Q3SkinMap> Q3SkinParser::LoadFromVfs(
    const vfs::VirtualFileSystem& vfs,
    std::string_view skin_virtual_path) {
    const auto text = vfs.ReadText(skin_virtual_path);
    if (!text) {
        return std::nullopt;
    }
    return Parse(*text, util::NormalizeVirtualPath(skin_virtual_path));
}

std::vector<Q3SkinOption> Q3SkinParser::FindSkinsForModel(
    const vfs::VirtualFileSystem& vfs,
    std::string_view md3_virtual_path) {
    const std::string norm = util::NormalizeVirtualPath(md3_virtual_path);
    const std::string dir = util::ParentDir(norm);
    const std::string stem = util::FileStem(norm);
    if (stem.empty()) {
        return {};
    }

    const std::string prefix_match = dir + stem + "_";
    const std::string exact_match = dir + stem + ".skin";

    std::vector<Q3SkinOption> options;
    for (const auto& entry : vfs.FindInDirectory(dir, ".skin", false)) {
        const std::string& p = entry.virtual_path;
        if (p == exact_match) {
            options.push_back(Q3SkinOption{ "default", p });
        } else if (p.starts_with(prefix_match) && p.ends_with(".skin")) {
            const std::size_t name_len = p.size() - prefix_match.size() - 5U;
            if (name_len > 0) {
                options.push_back(Q3SkinOption{ p.substr(prefix_match.size(), name_len), p });
            }
        }
    }

    // Фоллбэк для RTCW .mds: если body_*.skin не найдены, берём все .skin каталога кроме head*/acc*
    if (options.empty() && norm.ends_with(".mds")) {
        for (const auto& entry : vfs.FindInDirectory(dir, ".skin", false)) {
            const std::string sname = util::FileStem(entry.virtual_path);
            const std::string lower_s = util::ToLowerAscii(sname);
            if (!sname.empty() &&
                !lower_s.starts_with("head") &&
                !lower_s.starts_with("acc_")) {
                options.push_back(Q3SkinOption{ sname, entry.virtual_path });
            }
        }
    }

    std::sort(options.begin(), options.end(), [](const Q3SkinOption& a, const Q3SkinOption& b) {
        if (a.skin_name == "default" && b.skin_name != "default") return true;
        if (b.skin_name == "default" && a.skin_name != "default") return false;
        return a.skin_name < b.skin_name;
    });

    return options;
}

} // namespace dequake::models
