#include "models/Q4AssemblyResolver.hpp"

#include <algorithm>
#include <cctype>
#include <locale>
#include <sstream>
#include <unordered_set>

namespace dequake::models {

namespace {

constexpr int kMaxInheritDepth = 16;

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

std::string ParentDir(std::string_view path) {
    const std::size_t slash = path.rfind('/');
    if (slash == std::string_view::npos) {
        return {};
    }
    return std::string(path.substr(0, slash + 1));
}

std::string FileNameLower(std::string_view path) {
    const std::size_t slash = path.rfind('/');
    const std::string_view file = (slash == std::string_view::npos) ? path : path.substr(slash + 1);
    return ToLowerAscii(file);
}

glm::vec3 ParseVec3OrZero(std::string_view text) {
    std::istringstream iss{ std::string(text) };
    iss.imbue(std::locale::classic());
    glm::vec3 v{ 0.0f };
    if (iss >> v.x >> v.y >> v.z) {
        return v;
    }
    return glm::vec3(0.0f);
}

class DefLexer {
public:
    explicit DefLexer(std::string_view src)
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
        if (c == '{' || c == '}' || c == '(' || c == ')') {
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
                ch == '{' || ch == '}' || ch == '(' || ch == ')' || ch == '"') {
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

void SkipBraceBlock(DefLexer& lex) {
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

void SkipParenBlock(DefLexer& lex) {
    int depth = 1;
    std::string tok;
    while (depth > 0 && lex.Next(tok)) {
        if (tok == "(") {
            ++depth;
        } else if (tok == ")") {
            --depth;
        }
    }
}

} // namespace

Q4AssemblyResolver::Q4AssemblyResolver(const vfs::VirtualFileSystem& vfs, std::string source_prefix)
    : vfs_(vfs)
    , prefix_(EnsureTrailingSlash(std::move(source_prefix))) {}

void Q4AssemblyResolver::EnsureLoaded() const {
    std::scoped_lock lock(mutex_);
    if (loaded_) {
        return;
    }
    loaded_ = true;

    const std::string def_dir = prefix_ + "def";
    const auto def_files = vfs_.FindInDirectory(def_dir, ".def", true);
    if (def_files.empty()) {
        return;
    }

    model_defs_.reserve(1024);
    entity_defs_.reserve(2048);

    for (const auto& entry : def_files) {
        if (const auto text = vfs_.ReadText(entry.virtual_path)) {
            ParseDefText(*text);
        }
    }

    BuildBodyLookup();
    // Сырые таблицы после построения индекса больше не нужны
    model_defs_.clear();
    entity_defs_.clear();
}

void Q4AssemblyResolver::ParseDefText(std::string_view text) const {
    DefLexer lex(text);
    std::string tok;

    while (lex.Next(tok)) {
        const std::string kind = ToLowerAscii(tok);

        if (kind == "model") {
            std::string name;
            std::string brace;
            if (!lex.Next(name) || !lex.Next(brace)) {
                break;
            }
            if (brace != "{") {
                continue;
            }

            RawModelDef mdef;
            std::string inner;
            while (lex.Next(inner)) {
                if (inner == "}") {
                    break;
                }
                if (inner == "{") {
                    SkipBraceBlock(lex);
                    continue;
                }
                if (inner == "(") {
                    SkipParenBlock(lex);
                    continue;
                }

                const std::string key = ToLowerAscii(inner);
                if (key == "inherit") {
                    std::string val;
                    if (lex.Next(val)) {
                        mdef.inherit = ToLowerAscii(val);
                    }
                } else if (key == "mesh") {
                    std::string val;
                    if (lex.Next(val)) {
                        mdef.mesh = vfs::VirtualFileSystem::NormalizePath(val);
                    }
                }
            }

            if (!name.empty()) {
                model_defs_[ToLowerAscii(name)] = std::move(mdef);
            }
            continue;
        }

        if (kind == "entitydef") {
            std::string name;
            std::string brace;
            if (!lex.Next(name) || !lex.Next(brace)) {
                break;
            }
            if (brace != "{") {
                continue;
            }

            RawEntityDef edef;
            std::string key_tok;
            while (lex.Next(key_tok)) {
                if (key_tok == "}") {
                    break;
                }
                if (key_tok == "{") {
                    SkipBraceBlock(lex);
                    continue;
                }

                std::string val_tok;
                if (!lex.Next(val_tok)) {
                    break;
                }
                if (val_tok == "}") {
                    break;
                }
                if (val_tok == "{") {
                    SkipBraceBlock(lex);
                    continue;
                }

                const std::string k = ToLowerAscii(key_tok);
                if (k == "inherit") {
                    edef.inherit = ToLowerAscii(val_tok);
                } else if (k == "model" || k == "def_head" ||
                           k == "head_joint" || k == "joint_head" ||
                           k == "offsetheadmodel" || k == "offset_head") {
                    edef.props[k] = std::move(val_tok);
                }
            }

            if (!name.empty()) {
                entity_defs_[ToLowerAscii(name)] = std::move(edef);
            }
            continue;
        }

        // Прочие верхнеуровневые блоки (export, skin, fx и т.д.) пропускаем целиком
        if (tok == "{") {
            SkipBraceBlock(lex);
        }
    }
}

std::string Q4AssemblyResolver::ResolveModelMesh(
    const std::string& model_name_lower,
    int depth) const {
    if (model_name_lower.empty() || depth > kMaxInheritDepth) {
        return {};
    }
    if (model_name_lower.ends_with(".md5mesh")) {
        return vfs::VirtualFileSystem::NormalizePath(model_name_lower);
    }

    const auto it = model_defs_.find(model_name_lower);
    if (it == model_defs_.end()) {
        return {};
    }
    if (!it->second.mesh.empty()) {
        return it->second.mesh;
    }
    if (!it->second.inherit.empty()) {
        return ResolveModelMesh(it->second.inherit, depth + 1);
    }
    return {};
}

std::optional<std::string> Q4AssemblyResolver::ResolveEntityProperty(
    const std::string& def_name_lower,
    const std::string& key_lower,
    int depth) const {
    if (def_name_lower.empty() || depth > kMaxInheritDepth) {
        return std::nullopt;
    }
    const auto it = entity_defs_.find(def_name_lower);
    if (it == entity_defs_.end()) {
        return std::nullopt;
    }
    if (const auto pit = it->second.props.find(key_lower); pit != it->second.props.end()) {
        return pit->second;
    }
    if (!it->second.inherit.empty()) {
        return ResolveEntityProperty(it->second.inherit, key_lower, depth + 1);
    }
    return std::nullopt;
}

std::string Q4AssemblyResolver::ResolveExistingVfsPath(std::string_view raw_path) const {
    const std::string norm = vfs::VirtualFileSystem::NormalizePath(raw_path);
    if (norm.empty()) {
        return {};
    }
    if (!prefix_.empty() && !norm.starts_with(prefix_)) {
        const std::string with_prefix = prefix_ + norm;
        if (vfs_.Exists(with_prefix)) {
            return with_prefix;
        }
    }
    if (vfs_.Exists(norm)) {
        return norm;
    }
    return {};
}

void Q4AssemblyResolver::BuildBodyLookup() const {
    for (const auto& [def_name, _] : entity_defs_) {
        const auto def_head_opt = ResolveEntityProperty(def_name, "def_head");
        if (!def_head_opt || def_head_opt->empty() || *def_head_opt == "-") {
            continue;
        }

        const auto body_model_opt = ResolveEntityProperty(def_name, "model");
        if (!body_model_opt || body_model_opt->empty()) {
            continue;
        }

        const std::string body_mesh_rel = ResolveModelMesh(ToLowerAscii(*body_model_opt));
        const std::string body_mesh_vfs = ResolveExistingVfsPath(body_mesh_rel);
        if (body_mesh_vfs.empty()) {
            continue;
        }

        const std::string head_def_lower = ToLowerAscii(*def_head_opt);
        const auto head_model_opt = ResolveEntityProperty(head_def_lower, "model");
        if (!head_model_opt || head_model_opt->empty()) {
            continue;
        }

        const std::string head_mesh_rel = ResolveModelMesh(ToLowerAscii(*head_model_opt));
        const std::string head_mesh_vfs = ResolveExistingVfsPath(head_mesh_rel);
        if (head_mesh_vfs.empty() || head_mesh_vfs == body_mesh_vfs) {
            continue;
        }

        std::string joint;
        if (auto hj = ResolveEntityProperty(def_name, "head_joint"); hj && !hj->empty()) {
            joint = *hj;
        } else if (auto jh = ResolveEntityProperty(def_name, "joint_head"); jh && !jh->empty()) {
            joint = *jh;
        } else {
            joint = "Shoulders";
        }

        glm::vec3 offset(0.0f);
        if (auto off = ResolveEntityProperty(def_name, "offsetheadmodel"); off && !off->empty()) {
            offset = ParseVec3OrZero(*off);
        } else if (auto off2 = ResolveEntityProperty(def_name, "offset_head"); off2 && !off2->empty()) {
            offset = ParseVec3OrZero(*off2);
        }

        auto& list = heads_by_body_[body_mesh_vfs];
        const bool duplicate = std::any_of(list.begin(), list.end(), [&](const Q4HeadAttachment& existing) {
            return existing.head_mesh_path == head_mesh_vfs && existing.head_joint == joint;
        });
        if (!duplicate) {
            list.push_back(Q4HeadAttachment{
                def_name,
                head_mesh_vfs,
                std::move(joint),
                offset
            });
        }
    }

    for (auto& [_, list] : heads_by_body_) {
        std::sort(list.begin(), list.end(), [](const Q4HeadAttachment& a, const Q4HeadAttachment& b) {
            if (a.head_mesh_path != b.head_mesh_path) {
                return a.head_mesh_path < b.head_mesh_path;
            }
            return a.entity_def_name < b.entity_def_name;
        });
    }
}

std::vector<Q4HeadAttachment> Q4AssemblyResolver::FindHeadAttachments(
    std::string_view body_mesh_virtual_path) const {
    EnsureLoaded();

    const std::string norm = vfs::VirtualFileSystem::NormalizePath(body_mesh_virtual_path);
    if (const auto it = heads_by_body_.find(norm); it != heads_by_body_.end()) {
        return it->second;
    }
    return {};
}

std::optional<Q4HeadAttachment> Q4AssemblyResolver::ResolveDefaultHead(
    std::string_view body_mesh_virtual_path) const {
    const auto list = FindHeadAttachments(body_mesh_virtual_path);
    if (!list.empty()) {
        return list.front();
    }

    // Фоллбэк: если модель персонажа/монстра не прописана в def/*.def,
    // ищем *head*.md5mesh рядом в той же папке (при условии, что сама модель не голова)
    const std::string norm = vfs::VirtualFileSystem::NormalizePath(body_mesh_virtual_path);
    const std::string file = FileNameLower(norm);
    if (file.find("head") != std::string::npos) {
        return std::nullopt;
    }
    if (norm.find("/characters/") == std::string::npos &&
        norm.find("/monsters/") == std::string::npos) {
        return std::nullopt;
    }

    const std::string dir = ParentDir(norm);
    if (dir.empty()) {
        return std::nullopt;
    }

    for (const auto& entry : vfs_.FindInDirectory(dir, ".md5mesh", false)) {
        if (entry.virtual_path == norm) {
            continue;
        }
        const std::string cand = FileNameLower(entry.virtual_path);
        if (cand.find("head") != std::string::npos) {
            return Q4HeadAttachment{
                "auto_fallback",
                entry.virtual_path,
                "Shoulders",
                glm::vec3(0.0f)
            };
        }
    }

    return std::nullopt;
}

} // namespace dequake::models