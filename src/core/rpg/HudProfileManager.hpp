#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace dequake::rpg {

struct HudProfileDefinition {
    std::string name;
    std::string statusbar;
    bool use_vanilla_statusbar = false;
    bool use_stroyent_stat = false;
    std::string stroyent_key = "stroyent";
};

// Управляет профилями HUD (CS_STATUSBAR): встроенные (default/strogg/minimal/hidden)
// и внешние JSON-описания из <mod>/hud/<profile>.hud.json
class HudProfileManager {
public:
    void Reset();

    // Сохраняет оригинальный CS_STATUSBAR, отправленный движком в SP_worldspawn
    void CaptureVanillaStatusbar(std::string_view statusbar);
    const std::string& VanillaStatusbar() const noexcept { return vanilla_statusbar_; }

    // Активирует профиль по имени (default|human|strogg|minimal|hidden или файл hud/<name>.hud.json)
    bool SetProfile(
        std::string_view profile_name,
        const std::vector<std::filesystem::path>& search_dirs,
        std::string* out_error = nullptr);

    const std::string& ActiveProfileName() const noexcept { return active_.name; }
    bool IsDefaultProfile() const noexcept { return active_.use_vanilla_statusbar; }

    // Возвращает актуальную строку CS_STATUSBAR для отправки движку
    const std::string& ResolveActiveStatusbar() const noexcept;

    // Нужно ли проецировать RPG-ресурс (например, stroyent) в одиночный слот STAT_FRAGS (14)
    bool NeedsStroyentStat() const noexcept { return active_.use_stroyent_stat; }
    const std::string& StroyentKey() const noexcept { return active_.stroyent_key; }

    static std::string BuildStroggStatusbar();
    static std::string BuildMinimalStatusbar();

private:
    static std::filesystem::path FindCustomHudFile(
        std::string_view profile_name,
        const std::vector<std::filesystem::path>& search_dirs);

    std::string vanilla_statusbar_;
    HudProfileDefinition active_{ "default", {}, true, false, "stroyent" };
};

} // namespace dequake::rpg
