#include "textures/Q4MaterialTable.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <vector>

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

std::string StripImageExtension(std::string_view path) {
    static constexpr std::array<std::string_view, 5> kExts = {
        ".tga", ".dds", ".png", ".jpg", ".jpeg"
    };
    for (const auto ext : kExts) {
        if (path.size() > ext.size() && path.ends_with(ext)) {
            return std::string(path.substr(0, path.size() - ext.size()));
        }
    }
    return std::string(path);
}

bool IsNonVisualMaterialKeyword(std::string_view lower_tok) noexcept {
    return lower_tok == "nodraw" ||
           lower_tok == "collision" ||
           lower_tok == "monsterclip" ||
           lower_tok == "playerclip" ||
           lower_tok == "aassolid" ||
           lower_tok == "aasobstacle" ||
           lower_tok == "ikclip" ||
           lower_tok == "trigger" ||
           lower_tok == "caulk" ||
           lower_tok == "visportal" ||
           lower_tok == "areaportal" ||
           lower_tok == "origin" ||
           lower_tok == "skip" ||
           lower_tok == "hint";
}

bool IsImageFunctionKeyword(std::string_view lower_tok) noexcept {
    return lower_tok == "addnormals" ||
           lower_tok == "heightmap" ||
           lower_tok == "makealpha" ||
           lower_tok == "makeintensity" ||
           lower_tok == "invertalpha" ||
           lower_tok == "invertcolor" ||
           lower_tok == "scale" ||
           lower_tok == "downsize" ||
           lower_tok == "add" ||
           lower_tok == "smoothnormals";
}

bool LooksLikeImagePath(std::string_view tok) noexcept {
    if (tok.empty() || tok.starts_with('_')) {
        return false;
    }
    if (tok == "{" || tok == "}" || tok == "(" || tok == ")" || tok == ",") {
        return false;
    }
    bool all_num = true;
    for (unsigned char c : tok) {
        if (!std::isdigit(c) && c != '.' && c != '-' && c != '+') {
            all_num = false;
            break;
        }
    }
    if (all_num) {
        return false;
    }

    const std::string lower = ToLowerAscii(tok);
    if (IsImageFunctionKeyword(lower)) {
        return false;
    }
    return tok.find('/') != std::string_view::npos || tok.find('\\') != std::string_view::npos;
}

class MtrLexer {
public:
    explicit MtrLexer(std::string_view src)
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
        if (c == '{' || c == '}' || c == '(' || c == ')' || c == ',') {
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
            if (std::isspace(static_cast<unsigned char>(ch)) ||
                ch == '{' || ch == '}' || ch == '(' || ch == ')' || ch == ',' || ch == '"') {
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

void SkipBraceBlock(MtrLexer& lex) {
    int depth = 1;
    std::string tok;
    while (depth > 0 && lex.Next(tok)) {
        if (tok == "{") {
            ++depth;
        } else if (tok == "}") {
            --depth;
        }
    }
}

std::string ReadImageExpression(MtrLexer& lex) {
    std::string first;
    if (!lex.Next(first)) {
        return {};
    }

    std::string next;
    if (lex.Peek(next) && next == "(") {
        lex.Next(next); // '('
        int paren_depth = 1;
        std::string found_path;
        std::string tok;

        while (paren_depth > 0 && lex.Next(tok)) {
            if (tok == "(") {
                ++paren_depth;
            } else if (tok == ")") {
                --paren_depth;
            } else if (found_path.empty() && LooksLikeImagePath(tok)) {
                found_path = vfs::VirtualFileSystem::NormalizePath(tok);
            }
        }
        return found_path;
    }

    if (LooksLikeImagePath(first)) {
        return vfs::VirtualFileSystem::NormalizePath(first);
    }
    return {};
}

enum class StageKind {
    Default,
    Diffuse,
    Additive,
    NonDiffuse
};

} // namespace

Q4MaterialTable::Q4MaterialTable(const vfs::VirtualFileSystem& vfs, std::string source_prefix)
    : vfs_(vfs)
    , prefix_(EnsureTrailingSlash(std::move(source_prefix))) {}

bool Q4MaterialTable::IsKnownInvisibleName(std::string_view name) noexcept {
    if (name.empty()) {
        return false;
    }
    if (name.ends_with("_collision") || name.ends_with("/collision") ||
        name.ends_with("_nodraw")    || name.ends_with("/nodraw") ||
        name.ends_with("_clip")      || name.ends_with("/clip") ||
        name.ends_with("_caulk")     || name.ends_with("/caulk") ||
        name == "noshader") {
        return true;
    }
    if (name.starts_with("textures/common/")) {
        const std::string_view leaf = name.substr(16U);
        return leaf == "caulk" || leaf == "nodraw" || leaf == "clip" ||
               leaf == "playerclip" || leaf == "monsterclip" || leaf == "collision" ||
               leaf == "trigger" || leaf == "origin" || leaf == "visportal" ||
               leaf == "hint" || leaf == "skip" || leaf == "shadow" || leaf == "shadow2";
    }
    return false;
}

Q4MaterialLookup Q4MaterialTable::Lookup(std::string_view material_name) const {
    EnsureLoaded();

    const std::string norm = vfs::VirtualFileSystem::NormalizePath(material_name);
    if (norm.empty()) {
        return {};
    }

    auto try_candidates = [&](const std::string& base) -> std::optional<Q4MaterialLookup> {
        if (base.empty()) {
            return std::nullopt;
        }
        if (const auto it = materials_.find(base); it != materials_.end()) {
            return it->second;
        }

        // Assimp при чтении .md5mesh часто дописывает .tga или _d.tga к имени шейдера
        const std::string no_ext = StripImageExtension(base);
        if (no_ext != base) {
            if (const auto it = materials_.find(no_ext); it != materials_.end()) {
                return it->second;
            }
        }
        std::string no_d = no_ext;
        if (no_ext.size() > 2U && no_ext.ends_with("_d")) {
            no_d = no_ext.substr(0, no_ext.size() - 2U);
            if (const auto it = materials_.find(no_d); it != materials_.end()) {
                return it->second;
            }
        }

        if (IsKnownInvisibleName(no_d) || IsKnownInvisibleName(no_ext)) {
            return Q4MaterialLookup{ Q4MaterialKind::Invisible, {} };
        }
        return std::nullopt;
    };

    if (auto hit = try_candidates(norm)) {
        return *hit;
    }
    if (!prefix_.empty() && norm.starts_with(prefix_)) {
        if (auto hit = try_candidates(norm.substr(prefix_.size()))) {
            return *hit;
        }
    }
    return {};
}

std::optional<std::string> Q4MaterialTable::ResolveDiffuseMap(std::string_view material_name) const {
    const auto res = Lookup(material_name);
    if (res.kind == Q4MaterialKind::Visual && !res.diffuse_path.empty()) {
        return res.diffuse_path;
    }
    return std::nullopt;
}

std::size_t Q4MaterialTable::MaterialCount() const {
    EnsureLoaded();
    return materials_.size();
}

void Q4MaterialTable::EnsureLoaded() const {
    std::scoped_lock lock(mutex_);
    if (loaded_) {
        return;
    }
    loaded_ = true;

    const std::string mtr_dir = prefix_ + "materials";
    const auto mtr_files = vfs_.FindInDirectory(mtr_dir, ".mtr", true);
    if (mtr_files.empty()) {
        return;
    }

    materials_.reserve(4096);
    for (const auto& entry : mtr_files) {
        if (const auto text = vfs_.ReadText(entry.virtual_path)) {
            ParseMaterialText(*text);
        }
    }
}

void Q4MaterialTable::ParseMaterialText(std::string_view text) const {
    MtrLexer lex(text);
    std::string tok;

    while (lex.Next(tok)) {
        if (tok == "{" || tok == "}" || tok == "(" || tok == ")" || tok == ",") {
            continue;
        }

        const std::string lower = ToLowerAscii(tok);

        if (lower == "table" || lower == "skin") {
            std::string skip;
            while (lex.Next(skip)) {
                if (skip == "{") {
                    SkipBraceBlock(lex);
                    break;
                }
            }
            continue;
        }

        // Quake 4 guide-материал: guide <mat_name> <template>( <args...> )
        if (lower == "guide") {
            std::string mat_name;
            std::string guide_template;
            if (!lex.Next(mat_name) || !lex.Next(guide_template)) {
                break;
            }

            const std::string tpl_lower = ToLowerAscii(guide_template);
            const bool tpl_invisible =
                tpl_lower.find("collision") != std::string::npos ||
                tpl_lower.find("nodraw") != std::string::npos ||
                tpl_lower.find("clip") != std::string::npos;

            std::vector<std::string> path_args;
            std::string peek;
            if (lex.Peek(peek) && peek == "(") {
                lex.Next(peek); // '('
                int depth = 1;
                std::string arg;

                while (depth > 0 && lex.Next(arg)) {
                    if (arg == "(") {
                        ++depth;
                    } else if (arg == ")") {
                        --depth;
                    } else if (LooksLikeImagePath(arg)) {
                        path_args.push_back(vfs::VirtualFileSystem::NormalizePath(arg));
                    }
                }
            }

            const std::string key = StripImageExtension(vfs::VirtualFileSystem::NormalizePath(mat_name));
            if (key.empty()) {
                continue;
            }

            if (tpl_invisible || (path_args.empty() && IsKnownInvisibleName(key))) {
                materials_[key] = Q4MaterialLookup{ Q4MaterialKind::Invisible, {} };
            } else if (!path_args.empty()) {
                std::string chosen = path_args.front();
                for (const auto& p : path_args) {
                    if (p.ends_with("_d") || p.ends_with("_d.tga") || p.ends_with("_d.dds")) {
                        chosen = p;
                        break;
                    }
                }
                materials_[key] = Q4MaterialLookup{ Q4MaterialKind::Visual, std::move(chosen) };
            }
            continue;
        }

        std::string mat_name = tok;
        if (lower == "material") {
            if (!lex.Next(mat_name)) {
                break;
            }
        }

        std::string brace;
        if (!lex.Peek(brace) || brace != "{") {
            continue;
        }
        lex.Next(brace); // '{'

        std::string best_path;
        int best_priority = 0; // 4 = diffusemap, 3 = default stage map, 2 = qer_editorimage, 1 = additive
        bool is_non_visual = false;
        bool has_any_render_stage = false;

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
                StageKind stage_kind = StageKind::Default;
                std::string stage_map;
                int stage_depth = 1;
                std::string stok;

                while (stage_depth > 0 && lex.Next(stok)) {
                    if (stok == "{") {
                        ++stage_depth;
                        continue;
                    }
                    if (stok == "}") {
                        --stage_depth;
                        continue;
                    }
                    if (stage_depth != 1) {
                        continue;
                    }

                    const std::string skey = ToLowerAscii(stok);
                    if (skey == "blend") {
                        std::string bval;
                        if (lex.Next(bval)) {
                            const std::string bl = ToLowerAscii(bval);
                            if (bl == "diffusemap") {
                                stage_kind = StageKind::Diffuse;
                            } else if (bl == "bumpmap" || bl == "specularmap" || bl == "filter") {
                                stage_kind = StageKind::NonDiffuse;
                            } else if (bl == "add" || bl == "gl_one") {
                                stage_kind = StageKind::Additive;
                            } else if (bl == "blend" || bl == "gl_src_alpha") {
                                stage_kind = StageKind::Diffuse;
                            }
                        }
                    } else if (skey == "map" || skey == "clampmap") {
                        std::string m = ReadImageExpression(lex);
                        if (!m.empty() && stage_map.empty()) {
                            stage_map = std::move(m);
                        }
                    }
                }

                if (!stage_map.empty()) {
                    has_any_render_stage = true;
                    if (stage_kind == StageKind::Diffuse) {
                        offer(std::move(stage_map), 4);
                    } else if (stage_kind == StageKind::Default) {
                        offer(std::move(stage_map), 3);
                    } else if (stage_kind == StageKind::Additive) {
                        offer(std::move(stage_map), 1);
                    }
                }
                continue;
            }

            const std::string ikey = ToLowerAscii(inner);
            if (IsNonVisualMaterialKeyword(ikey)) {
                is_non_visual = true;
            } else if (ikey == "diffusemap") {
                has_any_render_stage = true;
                offer(ReadImageExpression(lex), 4);
            } else if (ikey == "qer_editorimage") {
                offer(ReadImageExpression(lex), 2);
            } else if (ikey == "bumpmap" || ikey == "specularmap") {
                has_any_render_stage = true;
                (void)ReadImageExpression(lex);
            }
        }

        const std::string key = StripImageExtension(vfs::VirtualFileSystem::NormalizePath(mat_name));
        if (key.empty()) {
            continue;
        }

        if (is_non_visual || (!has_any_render_stage && best_path.empty())) {
            materials_[key] = Q4MaterialLookup{ Q4MaterialKind::Invisible, {} };
        } else if (!best_path.empty()) {
            materials_[key] = Q4MaterialLookup{ Q4MaterialKind::Visual, std::move(best_path) };
        }
    }
}

} // namespace dequake::textures
