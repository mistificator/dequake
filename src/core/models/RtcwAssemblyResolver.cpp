#include "models/RtcwAssemblyResolver.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <array>

namespace dequake::models {

namespace {

bool IsHeadMd3Candidate(std::string_view virtual_path) noexcept {
    const std::string stem = util::ToLowerAscii(util::FileStem(virtual_path));
    return stem == "head" ||
           stem.starts_with("head_") ||
           stem.starts_with("head") ||
           stem.ends_with("_head");
}

int HeadPriority(std::string_view virtual_path) noexcept {
    const std::string stem = util::ToLowerAscii(util::FileStem(virtual_path));
    if (stem == "head")         return 0;
    if (stem == "head_default") return 1;
    if (stem.starts_with("head_")) return 2;
    return 3;
}

bool ContainsAny(std::string_view haystack, std::initializer_list<std::string_view> needles) noexcept {
    for (const auto n : needles) {
        if (haystack.find(n) != std::string_view::npos) {
            return true;
        }
    }
    return false;
}

} // namespace

bool RtcwAssemblyResolver::IsRtcwCharacterPath(
    const vfs::VirtualFileSystem& vfs,
    std::string_view virtual_path) {
    const std::string norm = util::NormalizeVirtualPath(virtual_path);
    if (norm.empty()) {
        return false;
    }
    if (norm.ends_with(".mds")) {
        return true;
    }
    if (norm.ends_with(".md3") || norm.ends_with(".mdc")) {
        const std::string dir = util::ParentDir(norm);
        if (!dir.empty() && vfs.Exists(dir + "body.mds")) {
            return true;
        }
    }
    return false;
}

std::optional<RtcwAssemblyPlan> RtcwAssemblyResolver::ResolveFrom(
    const vfs::VirtualFileSystem& vfs,
    std::string_view virtual_path) {
    const std::string norm = util::NormalizeVirtualPath(virtual_path);
    if (norm.empty()) {
        return std::nullopt;
    }

    const std::string dir = util::ParentDir(norm);
    std::string body_path;

    if (norm.ends_with(".mds")) {
        if (!vfs.Exists(norm)) {
            return std::nullopt;
        }
        body_path = norm;
    } else if ((norm.ends_with(".md3") || norm.ends_with(".mdc")) &&
               !dir.empty() && vfs.Exists(dir + "body.mds")) {
        body_path = dir + "body.mds";
    } else {
        return std::nullopt;
    }

    RtcwAssemblyPlan plan;
    plan.body_path = body_path;

    if (!dir.empty()) {
        std::vector<std::string> head_paths;
        for (const auto ext : { std::string_view(".mdc"), std::string_view(".md3") }) {
            for (const auto& entry : vfs.FindInDirectory(dir, ext, false)) {
                if (IsHeadMd3Candidate(entry.virtual_path)) {
                    head_paths.push_back(entry.virtual_path);
                }
            }
        }

        const bool clicked_head =
            (norm.ends_with(".md3") || norm.ends_with(".mdc")) && IsHeadMd3Candidate(norm);
        std::sort(head_paths.begin(), head_paths.end(), [&](const std::string& a, const std::string& b) {
            if (clicked_head) {
                const bool a_sel = (a == norm);
                const bool b_sel = (b == norm);
                if (a_sel != b_sel) return a_sel;
            }
            const int pa = HeadPriority(a);
            const int pb = HeadPriority(b);
            if (pa != pb) return pa < pb;
            return a < b;
        });

        plan.heads.reserve(head_paths.size());
        for (const auto& hp : head_paths) {
            RtcwHeadVariant var;
            var.label = std::string(util::FileName(hp));
            var.head_mesh_path = hp;
            var.attach_tag = "tag_head";
            plan.heads.push_back(std::move(var));
        }
    }

    return plan;
}

int RtcwAssemblyResolver::PickBestIdleClipIndex(const ModelAsset& asset) noexcept {
    if (asset.animations.empty()) {
        return -1;
    }

    // 1. Точные совпадения канонических имён idle в wolfanim.cfg
    static constexpr std::array<std::string_view, 9> kExactPreferred = {
        "alert_idle",
        "relaxed_idle",
        "stand_idle",
        "idle",
        "idle_stand",
        "both_stand1",
        "both_stand",
        "stand",
        "legs_idle"
    };
    for (const auto pref : kExactPreferred) {
        for (std::size_t i = 0; i < asset.animations.size(); ++i) {
            if (util::EqualsIgnoreCase(asset.animations[i].name, pref)) {
                return static_cast<int>(i);
            }
        }
    }

    // 2. Стоячие idle-клипы (исключая присед, лёжа, смерть, плавание)
    int fallback_idle = -1;
    int fallback_stand = -1;
    int fallback_non_death = -1;

    for (std::size_t i = 0; i < asset.animations.size(); ++i) {
        const std::string lower = util::ToLowerAscii(asset.animations[i].name);
        const bool is_death = ContainsAny(lower, { "death", "dead", "die" });

        if (!is_death && fallback_non_death < 0 && lower != "all_frames") {
            fallback_non_death = static_cast<int>(i);
        }

        if (lower.find("idle") != std::string::npos && !is_death) {
            if (fallback_idle < 0) {
                fallback_idle = static_cast<int>(i);
            }
            if (!ContainsAny(lower, { "crouch", "cr", "prone", "swim", "climb", "sit", "chair", "sleep", "pain" })) {
                return static_cast<int>(i);
            }
        }

        if (lower.find("stand") != std::string::npos && !is_death &&
            lower.find("pain") == std::string::npos && fallback_stand < 0) {
            fallback_stand = static_cast<int>(i);
        }
    }

    if (fallback_idle >= 0) return fallback_idle;
    if (fallback_stand >= 0) return fallback_stand;
    if (fallback_non_death >= 0) return fallback_non_death;
    return 0;
}

bool RtcwAssemblyResolver::HasTag(const ModelAsset& asset, std::string_view tag_name) noexcept {
    for (const auto& t : asset.tags) {
        if (util::EqualsIgnoreCase(t.name, tag_name)) {
            return true;
        }
    }
    for (const auto& n : asset.nodes) {
        if (util::EqualsIgnoreCase(n.name, tag_name)) {
            return true;
        }
    }
    return false;
}

} // namespace dequake::models
