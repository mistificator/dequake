#include "models/RtcwAnimConfig.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <cctype>
#include <locale>
#include <sstream>
#include <string>
#include <unordered_set>

namespace dequake::models {

namespace {

std::string StripComments(std::string_view text) {
    std::string out;
    out.reserve(text.size());

    bool in_block = false;
    bool in_line = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        const char next = (i + 1 < text.size()) ? text[i + 1] : '\0';

        if (in_block) {
            if (c == '*' && next == '/') {
                in_block = false;
                ++i;
            } else if (c == '\n') {
                out.push_back('\n');
            }
            continue;
        }
        if (in_line) {
            if (c == '\n') {
                in_line = false;
                out.push_back('\n');
            }
            continue;
        }

        if (c == '/' && next == '*') {
            in_block = true;
            ++i;
        } else if (c == '/' && next == '/') {
            in_line = true;
            ++i;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

bool IsDirectiveKeyword(const std::string& lower) noexcept {
    return lower == "defines" || lower == "animations" || lower == "events" ||
           lower == "weapons" || lower == "set" || lower == "include" ||
           lower == "version" || lower == "sex" || lower == "start_frame" ||
           lower == "{" || lower == "}";
}

} // namespace

RtcwAnimConfig RtcwAnimConfig::Parse(std::string_view text, std::string source_virtual_path) {
    RtcwAnimConfig cfg;
    cfg.source_virtual_path = std::move(source_virtual_path);

    const std::string clean = StripComments(text);
    std::unordered_set<std::string> seen_names;

    std::size_t pos = 0;
    while (pos <= clean.size()) {
        const std::size_t nl = clean.find('\n', pos);
        const std::size_t len = (nl == std::string::npos) ? (clean.size() - pos) : (nl - pos);
        const std::string_view line = util::TrimAscii(std::string_view(clean).substr(pos, len));

        if (!line.empty()) {
            std::istringstream iss{ std::string(line) };
            iss.imbue(std::locale::classic());

            std::string tok0;
            if (iss >> tok0) {
                const std::string key = util::ToLowerAscii(tok0);
                if (key == "footsteps") {
                    iss >> cfg.footsteps;
                } else if (key == "headofs" || key == "headoffset") {
                    iss >> cfg.head_offset.x >> cfg.head_offset.y >> cfg.head_offset.z;
                } else if (!IsDirectiveKeyword(key) &&
                           std::isalpha(static_cast<unsigned char>(tok0[0]))) {
                    int first_frame = 0;
                    int num_frames = 0;
                    int looping_frames = 0;
                    int fps = 20;
                    if (iss >> first_frame >> num_frames >> looping_frames >> fps) {
                        if (first_frame >= 0 && num_frames > 0) {
                            RtcwAnimEntry entry;
                            entry.name = tok0;
                            entry.first_frame = first_frame;
                            entry.num_frames = num_frames;
                            entry.looping_frames = (looping_frames > 0) ? looping_frames : 0;
                            entry.fps = (fps > 0) ? fps : 20;

                            float move_speed = 0.0f;
                            if (iss >> move_speed) {
                                entry.move_speed = move_speed;
                                int transition = 0;
                                if (iss >> transition) {
                                    entry.transition = transition;
                                    std::string rev_tok;
                                    if (iss >> rev_tok) {
                                        const std::string rl = util::ToLowerAscii(rev_tok);
                                        entry.reversed = (rl == "1" || rl == "reversed" || rl == "true");
                                    }
                                }
                            }

                            if (!seen_names.insert(key).second) {
                                int suffix = 2;
                                std::string unique_key;
                                do {
                                    unique_key = key + "_" + std::to_string(suffix++);
                                } while (!seen_names.insert(unique_key).second);
                                entry.name += "_" + std::to_string(suffix - 1);
                            }

                            cfg.entries.push_back(std::move(entry));
                        }
                    }
                }
            }
        }

        if (nl == std::string::npos) {
            break;
        }
        pos = nl + 1;
    }

    return cfg;
}

std::optional<RtcwAnimConfig> RtcwAnimConfig::LoadForModel(
    const vfs::VirtualFileSystem& vfs,
    std::string_view mds_virtual_path) {
    const std::string norm = util::NormalizeVirtualPath(mds_virtual_path);
    const std::string dir = util::ParentDir(norm);

    auto try_read = [&](const std::string& candidate) -> std::optional<RtcwAnimConfig> {
        if (const auto text = vfs.ReadText(candidate)) {
            return Parse(*text, candidate);
        }
        return std::nullopt;
    };

    if (auto cfg = try_read(dir + "wolfanim.cfg")) {
        return cfg;
    }

    if (dir.size() >= 2U) {
        const std::string_view trimmed(dir.data(), dir.size() - 1U);
        const std::string parent_dir = util::ParentDir(trimmed);
        if (!parent_dir.empty() && parent_dir != dir) {
            if (auto cfg = try_read(parent_dir + "wolfanim.cfg")) {
                return cfg;
            }
        }
    }

    // Фоллбэк для сюжетных персонажей RTCW (deathshead1, blackguard, helga и др.),
    // которые делят скелет и таблицу анимаций с infantryss
    if (const std::size_t players_pos = dir.find("models/players/"); players_pos != std::string::npos) {
        const std::string players_root = dir.substr(0, players_pos + 15U);
        if (auto cfg = try_read(players_root + "infantryss/wolfanim.cfg")) {
            return cfg;
        }
        for (const auto& entry : vfs.FindInDirectory(players_root, ".cfg", true)) {
            if (util::FileName(entry.virtual_path) == "wolfanim.cfg") {
                if (auto cfg = try_read(entry.virtual_path)) {
                    return cfg;
                }
            }
        }
    }

    return std::nullopt;
}

} // namespace dequake::models
