#include "textures/Q3ShaderTable.hpp"

#include <algorithm>
#include <array>
#include <cctype>

namespace dequake::textures {

namespace {

std::string ToLowerAscii(std::string_view sv) {
    std::string out(sv.size(), '\0');
    std::transform(sv.begin(), sv.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

std::string EnsureTrailingSlash(std::string p) {
    p = vfs::VirtualFileSystem::NormalizePath(p);
    if (!p.empty()) {
        p.push_back('/');
    }
    return p;
}

bool IsUsableQ3MapPath(std::string_view tok) noexcept {
    if (tok.empty()) {
        return false;
    }
    const std::string lower = ToLowerAscii(tok);
    if (lower == "$lightmap" || lower == "$whiteimage" || lower == "*white" || lower == "none") {
        return false;
    }
    return tok.find('/') != std::string_view::npos || tok.find('\\') != std::string_view::npos;
}

class ShaderLexer {
public:
    explicit ShaderLexer(std::string_view src)
        : src_(src) {}

    bool Next(std::string& out) {
        if (has_peek_) {
            out = std::move(peek_tok_);
            has_peek_ = false;
            return true;
        }
        return ReadToken(out);
    }

    bool Peek(std::string& out) {
        if (!has_peek_) {
            if (!ReadToken(peek_tok_)) {
                return false;
            }
            has_peek_ = true;
        }
        out = peek_tok_;
        return true;
    }

private:
    void SkipIgnored() {
        while (pos_ < src_.size()) {
            const char c = src_[pos_];
            if (std::isspace(static_cast<unsigned char>(c))) {
                ++pos_;
                continue;
            }
            if (c == '/' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '/') {
                pos_ += 2;
                while (pos_ < src_.size() && src_[pos_] != '\n') {
                    ++pos_;
                }
                continue;
            }
            if (c == '/' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '*') {
                pos_ += 2;
                while (pos_ + 1 < src_.size() && !(src_[pos_] == '*' && src_[pos_ + 1] == '/')) {
                    ++pos_;
                }
                if (pos_ + 1 < src_.size()) {
                    pos_ += 2;
                } else {
                    pos_ = src_.size();
                }
                continue;
            }
            break;
        }
    }

    bool ReadToken(std::string& out) {
        SkipIgnored();
        if (pos_ >= src_.size()) {
            return false;
        }

        const char c = src_[pos_];
        if (c == '{' || c == '}') {
            out.assign(1, c);
            ++pos_;
            return true;
        }

        if (c == '"') {
            ++pos_;
            const std::size_t start = pos_;
            while (pos_ < src_.size() && src_[pos_] != '"') {
                ++pos_;
            }
            out.assign(src_.substr(start, pos_ - start));
            if (pos_ < src_.size() && src_[pos_] == '"') {
                ++pos_;
            }
            return true;
        }

        const std::size_t start = pos_;
        while (pos_ < src_.size()) {
            const char ch = src_[pos_];
            if (std::isspace(static_cast<unsigned char>(ch)) || ch == '{' || ch == '}' || ch == '"') {
                break;
            }
            if (ch == '/' && pos_ + 1 < src_.size() &&
                (src_[pos_ + 1] == '/' || src_[pos_ + 1] == '*')) {
                break;
            }
            ++pos_;
        }
        out.assign(src_.substr(start, pos_ - start));
        return true;
    }

    std::string_view src_;
    std::size_t pos_ = 0;
    bool has_peek_ = false;
    std::string peek_tok_;
};

} // namespace

Q3ShaderTable::Q3ShaderTable(const vfs::VirtualFileSystem& vfs, std::string source_prefix)
    : vfs_(vfs)
    , prefix_(EnsureTrailingSlash(std::move(source_prefix))) {}

std::string Q3ShaderTable::StripImageExtension(std::string_view path) {
    static constexpr std::array<std::string_view, 5> kExts = {
        ".tga", ".jpg", ".jpeg", ".png", ".dds"
    };
    for (const auto ext : kExts) {
        if (path.size() > ext.size() && path.ends_with(ext)) {
            return std::string(path.substr(0, path.size() - ext.size()));
        }
    }
    return std::string(path);
}

std::optional<std::string> Q3ShaderTable::ResolveMap(std::string_view shader_name) const {
    EnsureLoaded();

    const std::string norm = vfs::VirtualFileSystem::NormalizePath(shader_name);
    if (norm.empty()) {
        return std::nullopt;
    }

    auto try_key = [&](const std::string& key) -> std::optional<std::string> {
        if (key.empty()) {
            return std::nullopt;
        }
        if (const auto it = map_by_shader_.find(key); it != map_by_shader_.end()) {
            return it->second;
        }
        const std::string stripped = StripImageExtension(key);
        if (stripped != key) {
            if (const auto it = map_by_shader_.find(stripped); it != map_by_shader_.end()) {
                return it->second;
            }
        }
        return std::nullopt;
    };

    if (auto hit = try_key(norm)) {
        return hit;
    }
    if (!prefix_.empty() && norm.starts_with(prefix_)) {
        if (auto hit = try_key(norm.substr(prefix_.size()))) {
            return hit;
        }
    }
    return std::nullopt;
}

std::size_t Q3ShaderTable::ShaderCount() const {
    EnsureLoaded();
    return map_by_shader_.size();
}

void Q3ShaderTable::EnsureLoaded() const {
    std::scoped_lock lock(mutex_);
    if (loaded_) {
        return;
    }
    loaded_ = true;

    const std::string scripts_dir = prefix_ + "scripts";
    const auto shader_files = vfs_.FindInDirectory(scripts_dir, ".shader", true);
    if (shader_files.empty()) {
        return;
    }

    map_by_shader_.reserve(4096);
    for (const auto& entry : shader_files) {
        if (const auto text = vfs_.ReadText(entry.virtual_path)) {
            ParseShaderText(*text);
        }
    }
}

void Q3ShaderTable::ParseShaderText(std::string_view text) const {
    ShaderLexer lex(text);
    std::string tok;

    while (lex.Next(tok)) {
        if (tok == "{" || tok == "}") {
            continue;
        }

        std::string brace;
        if (!lex.Peek(brace) || brace != "{") {
            continue;
        }
        lex.Next(brace); // '{'

        const std::string shader_key = StripImageExtension(vfs::VirtualFileSystem::NormalizePath(tok));

        std::string best_path;
        int best_priority = 0; // 4 = обычная стадия, 3 = envmap/blend стадия, 2 = additive, 1 = qer_editorimage

        auto offer = [&](std::string path, int priority) {
            if (!path.empty() && priority > best_priority) {
                best_path = std::move(path);
                best_priority = priority;
            }
        };

        std::string inner;
        while (lex.Next(inner)) {
            if (inner == "}") {
                break;
            }

            if (inner == "{") {
                std::string stage_map;
                bool is_additive = false;
                bool is_env = false;
                bool is_filter = false;
                int depth = 1;
                std::string stok;

                while (depth > 0 && lex.Next(stok)) {
                    if (stok == "{") {
                        ++depth;
                        continue;
                    }
                    if (stok == "}") {
                        --depth;
                        continue;
                    }
                    if (depth != 1) {
                        continue;
                    }

                    const std::string skey = ToLowerAscii(stok);
                    if (skey == "map" || skey == "clampmap") {
                        std::string mpath;
                        if (lex.Next(mpath) && IsUsableQ3MapPath(mpath) && stage_map.empty()) {
                            stage_map = vfs::VirtualFileSystem::NormalizePath(mpath);
                        }
                    } else if (skey == "animmap") {
                        std::string freq;
                        std::string first_frame;
                        if (lex.Next(freq) && lex.Next(first_frame) &&
                            IsUsableQ3MapPath(first_frame) && stage_map.empty()) {
                            stage_map = vfs::VirtualFileSystem::NormalizePath(first_frame);
                        }
                    } else if (skey == "blendfunc") {
                        std::string bval;
                        if (lex.Next(bval)) {
                            const std::string bl = ToLowerAscii(bval);
                            if (bl == "add" || bl == "gl_one") {
                                is_additive = true;
                            } else if (bl == "filter") {
                                is_filter = true;
                            }
                        }
                    } else if (skey == "tcgen") {
                        std::string gval;
                        if (lex.Next(gval) && ToLowerAscii(gval) == "environment") {
                            is_env = true;
                        }
                    }
                }

                if (!stage_map.empty() && !is_filter) {
                    if (!is_additive && !is_env) {
                        offer(std::move(stage_map), 4);
                    } else if (is_env && !is_additive) {
                        offer(std::move(stage_map), 3);
                    } else {
                        offer(std::move(stage_map), 2);
                    }
                }
                continue;
            }

            if (ToLowerAscii(inner) == "qer_editorimage") {
                std::string ed;
                if (lex.Next(ed) && IsUsableQ3MapPath(ed)) {
                    offer(vfs::VirtualFileSystem::NormalizePath(ed), 1);
                }
            }
        }

        if (!shader_key.empty() && !best_path.empty()) {
            map_by_shader_[shader_key] = std::move(best_path);
        }
    }
}

} // namespace dequake::textures