#include "bsp/BspParser.hpp"
#include "config/ResourceConfig.hpp"
#include "patches/dequake_patch_bridge.h"
#include "vfs/VirtualFileSystem.hpp"

#include <filesystem>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cout << "Usage: dequake_patch_cli <resources.json> [map_stem_or_vpath]\n";
        return 1;
    }

    try {
        const auto cfg = dequake::config::ResourceConfig::LoadFromFile(std::filesystem::u8path(argv[1]));
        dequake::vfs::VirtualFileSystem vfs;
        vfs.MountFromConfig(cfg);

        const std::string query = (argc >= 3) ? argv[2] : "base1";
        std::string map_vpath;
        if (vfs.Exists(query)) {
            map_vpath = query;
        } else {
            const std::string suffix = "maps/" + query + ".bsp";
            for (const auto& e : vfs.FindByExtension(".bsp")) {
                if (e.virtual_path == suffix || e.virtual_path.ends_with("/" + suffix)) {
                    map_vpath = e.virtual_path;
                    break;
                }
            }
        }

        if (map_vpath.empty()) {
            std::cerr << "Map not found in VFS: " << query << "\n";
            return 2;
        }

        const auto bytes = vfs.ReadBytes(map_vpath);
        const auto bsp = dequake::bsp::BspParser::Parse(*bytes);

        const auto out_u8 = cfg.workspace_output_dir.u8string();
        const std::string out_dir(reinterpret_cast<const char*>(out_u8.data()), out_u8.size());
        const char* search_dirs[] = { out_dir.c_str() };

        DequakePatchResult res{};
        const int applied = dequake_patch_entities(
            query.c_str(),
            bsp.entity_lump_raw.c_str(),
            search_dirs,
            1,
            &res);

        std::cout << "Map: " << map_vpath << "\n";
        std::cout << "Search dir: " << out_dir << "\n";
        if (res.log_message) {
            std::cout << res.log_message;
        } else {
            std::cout << "[Dequake] No override.json found for '" << query << "'\n";
        }
        std::cout << "Bridge returned: " << applied
                  << ", patched_length: " << res.patched_length << " bytes\n";

        dequake_free_patch_result(&res);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "Error: " << ex.what() << "\n";
        return 3;
    }
}