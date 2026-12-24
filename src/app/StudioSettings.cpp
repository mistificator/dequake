#include "StudioSettings.hpp"

#include <fstream>
#include <sstream>

#include <QDir>
#include <nlohmann/json.hpp>

namespace dequake::app {

std::filesystem::path StudioSettings::SettingsDirPath() {
    return std::filesystem::path(QDir::homePath().toStdU16String()) / ".dequake";
}

std::filesystem::path StudioSettings::SettingsFilePath() {
    return SettingsDirPath() / "studio.json";
}

StudioSettings StudioSettings::Load() {
    StudioSettings s;
    const auto path = SettingsFilePath();
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return s;
    }

    std::ostringstream ss;
    ss << in.rdbuf();
    const auto j = nlohmann::json::parse(ss.str(), nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        return s;
    }

    s.last_config_path       = j.value("last_config_path", s.last_config_path);
    s.last_map_path          = j.value("last_map_path", s.last_map_path);
    s.active_tab             = j.value("active_tab", s.active_tab);
    s.prefer_hd_textures     = j.value("prefer_hd_textures", s.prefer_hd_textures);
    s.show_crosshair         = j.value("show_crosshair", s.show_crosshair);
    s.global_remap_enabled   = j.value("global_remap_enabled", s.global_remap_enabled);
    s.entity_display_mode    = j.value("entity_display_mode", s.entity_display_mode);
    s.logic_links_mode       = j.value("logic_links_mode", s.logic_links_mode);
    s.debug_host             = j.value("debug_host", s.debug_host);
    s.debug_port             = j.value("debug_port", s.debug_port);
    s.auto_hot_reload_on_save = j.value("auto_hot_reload_on_save", s.auto_hot_reload_on_save);

    if (j.contains("window_geometry_b64") && j["window_geometry_b64"].is_string()) {
        const std::string b64 = j["window_geometry_b64"].get<std::string>();
        s.window_geometry = QByteArray::fromBase64(QByteArray::fromStdString(b64));
    }
    if (j.contains("map_docks_state_b64") && j["map_docks_state_b64"].is_string()) {
        const std::string b64 = j["map_docks_state_b64"].get<std::string>();
        s.map_docks_state = QByteArray::fromBase64(QByteArray::fromStdString(b64));
    }

    return s;
}

bool StudioSettings::Save() const {
    const auto path = SettingsFilePath();
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);

    nlohmann::json j;
    j["schema_version"]          = kSchemaVersion;
    j["last_config_path"]        = last_config_path;
    j["last_map_path"]           = last_map_path;
    j["active_tab"]              = active_tab;
    j["prefer_hd_textures"]      = prefer_hd_textures;
    j["show_crosshair"]          = show_crosshair;
    j["global_remap_enabled"]    = global_remap_enabled;
    j["entity_display_mode"]     = entity_display_mode;
    j["logic_links_mode"]        = logic_links_mode;
    j["debug_host"]              = debug_host;
    j["debug_port"]              = debug_port;
    j["auto_hot_reload_on_save"] = auto_hot_reload_on_save;

    if (!window_geometry.isEmpty()) {
        j["window_geometry_b64"] = window_geometry.toBase64().toStdString();
    }
    if (!map_docks_state.isEmpty()) {
        j["map_docks_state_b64"] = map_docks_state.toBase64().toStdString();
    }

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }
    const std::string text = j.dump(2) + "\n";
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    return out.good();
}

} // namespace dequake::app