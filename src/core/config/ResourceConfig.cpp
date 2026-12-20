#include "config/ResourceConfig.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <stdexcept>

#include <nlohmann/json.hpp>

namespace dequake::config {

namespace {

std::string ToLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

MountKind ParseKind(const std::string& raw) {
    const std::string k = ToLowerAscii(raw);
    if (k == "game_dir")  return MountKind::GameDir;
    if (k == "loose_dir") return MountKind::LooseDir;
    if (k == "archive")   return MountKind::Archive;
    throw std::runtime_error("Unknown mount kind in resources config: " + raw);
}

} // namespace

ResourceConfig ResourceConfig::LoadFromFile(const std::filesystem::path& file_path) {
    std::ifstream file(file_path);
    if (!file.is_open()) {
        throw std::runtime_error("Failed to open resource config: " + file_path.string());
    }

    nlohmann::json root;
    file >> root;

    ResourceConfig cfg;
    if (root.contains("workspace_output_dir") && root["workspace_output_dir"].is_string()) {
        cfg.workspace_output_dir = std::filesystem::u8path(root["workspace_output_dir"].get<std::string>());
    }

    if (!root.contains("mounts") || !root["mounts"].is_array()) {
        return cfg;
    }

    for (const auto& item : root["mounts"]) {
        MountSpec spec;
        spec.id = item.at("id").get<std::string>();
        spec.path = std::filesystem::u8path(item.at("path").get<std::string>());
        spec.kind = ParseKind(item.value("kind", std::string("game_dir")));
        spec.read_only = item.value("read_only", true);
        spec.virtual_prefix = item.value("virtual_prefix", std::string{});

        if (item.contains("auto_mount_archives") && item["auto_mount_archives"].is_array()) {
            spec.auto_mount_extensions.clear();
            for (const auto& ext : item["auto_mount_archives"]) {
                std::string e = ToLowerAscii(ext.get<std::string>());
                // Поддерживаем запись вида "*.pak" и ".pak"
                if (e.starts_with('*')) {
                    e.erase(0, 1);
                }
                if (!e.empty() && e[0] != '.') {
                    e.insert(e.begin(), '.');
                }
                spec.auto_mount_extensions.push_back(std::move(e));
            }
        }

        cfg.mounts.push_back(std::move(spec));
    }

    return cfg;
}

} // namespace dequake::config