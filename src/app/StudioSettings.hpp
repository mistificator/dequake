#pragma once

#include <filesystem>
#include <string>

#include <QByteArray>

namespace dequake::app {

struct StudioSettings {
    static constexpr int kSchemaVersion = 1;

    std::string last_config_path;
    std::string last_map_path;
    int active_tab = 0;

    bool prefer_hd_textures = true;
    bool show_crosshair = true;
    bool global_remap_enabled = true;
    int entity_display_mode = 0; // render::EntityDisplayMode
    int logic_links_mode = 0;    // 0 = Selected, 1 = All, 2 = Off

    // Настройки отладочного моста (используются начиная с Этапа S3)
    std::string debug_host = "127.0.0.1";
    int debug_port = 27980;
    bool auto_hot_reload_on_save = true;

    QByteArray window_geometry;
    QByteArray map_docks_state;

    // Возвращает ~/.dequake/studio.json
    static std::filesystem::path SettingsFilePath();
    static std::filesystem::path SettingsDirPath();

    static StudioSettings Load();
    bool Save() const;
};

} // namespace dequake::app