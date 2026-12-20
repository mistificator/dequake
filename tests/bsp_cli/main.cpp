#include "bsp/BspMeshBuilder.hpp"
#include "bsp/BspParser.hpp"
#include "config/ResourceConfig.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <algorithm>
#include <iostream>
#include <map>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cout << "Usage: dequake_bsp_cli <resources.json> [virtual/path/to/map.bsp]\n";
        return 1;
    }

    try {
        const auto cfg = dequake::config::ResourceConfig::LoadFromFile(argv[1]);
        dequake::vfs::VirtualFileSystem vfs;
        vfs.MountFromConfig(cfg);

        const auto all_maps = vfs.FindByExtension(".bsp");

        if (argc >= 3 && std::string_view(argv[2]) == "--list") {
            std::cout << "=== Available BSP Virtual Paths (" << all_maps.size() << ") ===\n";
            for (const auto& m : all_maps) {
                std::cout << "  " << m.virtual_path << "  [" << m.source_id << "]\n";
            }
            return 0;
        }

        const std::string query = (argc >= 3) ? argv[2] : "maps/base1.bsp";
        std::string map_path;
        if (vfs.Exists(query)) {
            map_path = query;
        } else {
            // Ищем по окончанию пути: сработает и "base1.bsp", и "maps/base1.bsp"
            for (const auto& entry : all_maps) {
                if (entry.virtual_path.ends_with(query)) {
                    map_path = entry.virtual_path;
                    break;
                }
            }
        }

        if (map_path.empty()) {
            std::cerr << "Could not locate base1.bsp in VFS. Pass map path explicitly.\n";
            return 1;
        }

        const auto bytes = vfs.ReadBytes(map_path);
        if (!bytes) {
            std::cerr << "Map not found in VFS: " << map_path << "\n";
            return 1;
        }

        const auto map = dequake::bsp::BspParser::Parse(*bytes);
        const auto geom = dequake::bsp::BspMeshBuilder::Build(map);

        std::cout << "=== BSP Parsed: " << map_path << " ===\n"
                  << "  Format     : " << (map.format == dequake::bsp::BspFormat::IbspV38 ? "IBSP v38" : "QBSP v38") << "\n"
                  << "  Planes     : " << map.planes.size() << "\n"
                  << "  Vertices   : " << map.vertices.size() << "\n"
                  << "  Faces      : " << map.faces.size() << "\n"
                  << "  Models     : " << map.models.size() << "\n"
                  << "  Entities   : " << map.entities.size() << "\n\n";

        std::cout << "=== Mesh Built ===\n"
                  << "  GPU Verts  : " << geom.vertices.size() << "\n"
                  << "  Triangles  : " << (geom.indices.size() / 3) << "\n"
                  << "  DrawBatches: " << geom.batches.size() << "\n"
                  << "  Bounds Min : (" << geom.bounds_min.x << ", " << geom.bounds_min.y << ", " << geom.bounds_min.z << ")\n"
                  << "  Bounds Max : (" << geom.bounds_max.x << ", " << geom.bounds_max.y << ", " << geom.bounds_max.z << ")\n\n";

        // Сводка сущностей (топ классов + точка старта игрока)
        std::map<std::string, int> by_class;
        for (const auto& ent : map.entities) {
            by_class[ent.classname]++;
            if (ent.classname == "info_player_start" && ent.origin) {
                std::cout << "  [Start] #" << ent.index << " origin=("
                          << ent.origin->x << ", " << ent.origin->y << ", " << ent.origin->z << ")";
                if (ent.angles) {
                    std::cout << " angles=(" << ent.angles->x << ", " << ent.angles->y << ", " << ent.angles->z << ")";
                }
                std::cout << "\n";
            }
        }

        std::vector<std::pair<std::string, int>> sorted(by_class.begin(), by_class.end());
        std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) {
            return a.second > b.second;
        });

        std::cout << "\n=== Top Entity Classes ===\n";
        for (std::size_t i = 0; i < std::min<std::size_t>(sorted.size(), 15); ++i) {
            std::cout << "  " << sorted[i].first << ": " << sorted[i].second << "\n";
        }

    } catch (const std::exception& ex) {
        std::cerr << "Fatal error: " << ex.what() << "\n";
        return 1;
    }

    return 0;
}
