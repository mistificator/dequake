#include "config/ResourceConfig.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <iostream>
#include <map>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cout << "Usage: dequake_vfs_cli <path-to-resources.json>\n";
        return 1;
    }

    try {
        const auto cfg = dequake::config::ResourceConfig::LoadFromFile(argv[1]);
        dequake::vfs::VirtualFileSystem vfs;
        const auto report = vfs.MountFromConfig(cfg);

        std::cout << "=== Mounted Sources (" << report.mounted_sources.size() << ") ===\n";
        for (const auto& src : report.mounted_sources) {
            std::cout << "  [+] " << src << "\n";
        }
        for (const auto& warn : report.warnings) {
            std::cout << "  [!] " << warn << "\n";
        }

        const auto maps = vfs.FindByExtension(".bsp");
        std::cout << "\n=== Found BSP Maps (" << maps.size() << ") by mount ===\n";
        std::map<std::string, std::size_t> maps_by_prefix;
        for (const auto& m : maps) {
            const auto sep = m.source_id.find(':');
            const std::string mount_id = (sep != std::string::npos) ? m.source_id.substr(0, sep) : m.source_id;
            maps_by_prefix[mount_id]++;
        }
        for (const auto& [mount_id, count] : maps_by_prefix) {
            std::cout << "  " << mount_id << ": " << count << " maps\n";
        }

        std::cout << "\n=== Asset Summary ===\n"
                  << "  .wal     : " << vfs.FindByExtension(".wal").size() << "\n"
                  << "  .md2     : " << vfs.FindByExtension(".md2").size() << "\n"
                  << "  .md3     : " << vfs.FindByExtension(".md3").size() << "\n"
                  << "  .md5mesh : " << vfs.FindByExtension(".md5mesh").size() << "\n"
                  << "  .iqm     : " << vfs.FindByExtension(".iqm").size() << "\n";

        const auto wals = vfs.FindByExtension(".wal");
        std::cout << "\n=== Found WAL Textures: " << wals.size() << " ===\n";

        // Тест чтения первой карты Quake II
        if (const auto base1 = vfs.ReadBytes("maps/base1.bsp")) {
            std::cout << "\n[OK] Read maps/base1.bsp: " << base1->size() << " bytes.\n";
        } else {
            std::cout << "\n[INFO] maps/base1.bsp not found in mounted sources.\n";
        }

    } catch (const std::exception& ex) {
        std::cerr << "Fatal error: " << ex.what() << "\n";
        return 1;
    }

    return 0;
}
