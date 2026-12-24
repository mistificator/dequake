#include "rpg/HudProfileManager.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

namespace dequake::rpg {

void HudProfileManager::Reset() {
    vanilla_statusbar_.clear();
    active_ = HudProfileDefinition{ "default", {}, true, false, "stroyent" };
}

void HudProfileManager::CaptureVanillaStatusbar(std::string_view statusbar) {
    vanilla_statusbar_.assign(statusbar);
}

std::string HudProfileManager::BuildStroggStatusbar() {
    // Компактный тактический HUD строгга на стандартных опкодах Quake II (Classic + Remastered):
    // pic 0 = здоровье, pic 2 = патроны, pic 4 = броня, pic 6 = предмет, pic 7/8 = подбор,
    // pic 9/10 = таймер, pic 11 = помощь/задачи, num 3 14 = ресурс Stroyent (STAT_FRAGS в сингле)
    return
        "yt 4 xl 8 string2 \"STROGG UNIT\" "
        "yt 14 xl 8 string \"NEXUS: SEVERED\" "
        "yb -36 xl 8 string2 \"BIO\" "
        "yb -24 xl 8 hnum "
        "yb -24 xl 60 pic 0 "
        "if 4 yb -36 xl 96 string2 \"PLATE\" yb -24 xl 96 rnum yb -24 xl 148 pic 4 endif "
        "yb -36 xv 128 string2 \"STROYENT\" "
        "yb -24 xv 128 num 3 14 "
        "if 2 yb -36 xr -78 string2 \"CELL\" yb -24 xr -78 anum yb -24 xr -28 pic 2 endif "
        "if 6 yb -54 xr -28 pic 6 endif "
        "if 9 yt 24 xr -28 pic 9 yt 24 xr -66 num 2 10 endif "
        "if 7 yt 4 xv 112 pic 7 yt 12 xv 140 stat_string 8 endif "
        "if 11 yt 4 xr -28 pic 11 endif ";
}

std::string HudProfileManager::BuildMinimalStatusbar() {
    return
        "yb -24 xl 8 hnum "
        "if 4 yb -24 xl 72 rnum endif "
        "if 2 yb -24 xr -60 anum endif "
        "if 7 yt 4 xl 8 stat_string 8 endif "
        "if 11 yt 4 xr -28 pic 11 endif ";
}

std::filesystem::path HudProfileManager::FindCustomHudFile(
    std::string_view profile_name,
    const std::vector<std::filesystem::path>& search_dirs) {
    const std::string slug = util::ToLowerTrimmed(profile_name);
    if (slug.empty()) {
        return {};
    }

    for (const auto& dir : search_dirs) {
        if (dir.empty()) {
            continue;
        }
        const std::filesystem::path candidates[] = {
            dir / "hud" / (slug + ".hud.json"),
            dir / "hud" / (slug + ".json")
        };
        for (const auto& cand : candidates) {
            if (util::IsExistingRegularFile(cand)) {
                return cand;
            }
        }
    }
    return {};
}

bool HudProfileManager::SetProfile(
    std::string_view profile_name,
    const std::vector<std::filesystem::path>& search_dirs,
    std::string* out_error) {
    const std::string lower = util::ToLowerTrimmed(profile_name);

    if (lower.empty() || lower == "default" || lower == "human" || lower == "vanilla") {
        active_ = HudProfileDefinition{ "default", {}, true, false, "stroyent" };
        return true;
    }

    // Сначала проверяем внешний файл hud/<name>.hud.json — так мод может переопределить даже "strogg"
    if (const auto custom_path = FindCustomHudFile(lower, search_dirs); !custom_path.empty()) {
        std::ifstream in(custom_path, std::ios::binary);
        if (!in.is_open()) {
            if (out_error) *out_error = "Failed to open HUD file: " + custom_path.string();
            return false;
        }
        std::ostringstream ss;
        ss << in.rdbuf();
        const auto j = nlohmann::json::parse(ss.str(), nullptr, false);
        if (j.is_discarded() || !j.is_object()) {
            if (out_error) *out_error = "Invalid JSON in HUD file: " + custom_path.string();
            return false;
        }

        HudProfileDefinition def;
        def.name = util::ToLowerTrimmed(j.value("name", lower));
        if (def.name.empty()) def.name = lower;
        def.statusbar = j.value("statusbar", std::string{});
        def.use_vanilla_statusbar = j.value("use_vanilla_statusbar", false);
        def.use_stroyent_stat = j.value("use_stroyent_stat", false);
        def.stroyent_key = util::ToLowerTrimmed(j.value("stroyent_key", std::string("stroyent")));
        if (def.stroyent_key.empty()) def.stroyent_key = "stroyent";

        active_ = std::move(def);
        return true;
    }

    if (lower == "strogg") {
        active_ = HudProfileDefinition{ "strogg", BuildStroggStatusbar(), false, true, "stroyent" };
        return true;
    }
    if (lower == "minimal" || lower == "min") {
        active_ = HudProfileDefinition{ "minimal", BuildMinimalStatusbar(), false, false, "stroyent" };
        return true;
    }
    if (lower == "hidden" || lower == "none" || lower == "off") {
        active_ = HudProfileDefinition{ "hidden", {}, false, false, "stroyent" };
        return true;
    }

    if (out_error) {
        *out_error = "Unknown HUD profile '" + std::string(profile_name) +
                     "' (built-in: default, strogg, minimal, hidden; or hud/<name>.hud.json)";
    }
    return false;
}

const std::string& HudProfileManager::ResolveActiveStatusbar() const noexcept {
    if (active_.use_vanilla_statusbar) {
        return vanilla_statusbar_;
    }
    return active_.statusbar;
}

} // namespace dequake::rpg
