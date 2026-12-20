#include "models/Q3SkinParser.hpp"

#include <algorithm>
#include <cctype>

namespace dequake::models {

namespace {

std::string ToLowerAscii(std::string_view sv) {
    std::string out(sv.size(), '\0');
    std::transform(sv.begin(), sv.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

std::string_view TrimAscii(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1);
    }
    return sv;
}

} // namespace

std::optional<std::string_view> Q3SkinMap::FindTextureForSurface(std::string_view surface_name) const {
    const std::string key = ToLowerAscii(TrimAscii(surface_name));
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
        std::string_view line = TrimAscii(skin_text.substr(pos, len));

        if (!line.empty() && !line.starts_with("//")) {
            const std::size_t comma = line.find(',');
            if (comma != std::string_view::npos) {
                const std::string surface = ToLowerAscii(TrimAscii(line.substr(0, comma)));
                const std::string_view raw_tex = TrimAscii(line.substr(comma + 1));

                // Пропускаем пустые привязки тегов (например, "tag_head,")
                if (!surface.empty() && !raw_tex.empty()) {
                    const std::string norm_tex = vfs::VirtualFileSystem::NormalizePath(raw_tex);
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
    return Parse(*text, vfs::VirtualFileSystem::NormalizePath(skin_virtual_path));
}

std::vector<Q3SkinOption> Q3SkinParser::FindSkinsForModel(
    const vfs::VirtualFileSystem& vfs,
    std::string_view md3_virtual_path) {
    const std::string norm = vfs::VirtualFileSystem::NormalizePath(md3_virtual_path);
    const std::size_t slash = norm.rfind('/');
    const std::string dir = (slash == std::string::npos) ? std::string{} : norm.substr(0, slash + 1);
    const std::string filename = (slash == std::string::npos) ? norm : norm.substr(slash + 1);

    const std::size_t dot = filename.rfind('.');
    const std::string stem = (dot == std::string::npos) ? filename : filename.substr(0, dot);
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

    // Ставим "default" первым, остальные — по алфавиту
    std::sort(options.begin(), options.end(), [](const Q3SkinOption& a, const Q3SkinOption& b) {
        if (a.skin_name == "default" && b.skin_name != "default") return true;
        if (b.skin_name == "default" && a.skin_name != "default") return false;
        return a.skin_name < b.skin_name;
    });

    return options;
}

} // namespace dequake::models
