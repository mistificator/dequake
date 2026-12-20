add_library(dequake_core STATIC
    config/ResourceConfig.hpp
    config/ResourceConfig.cpp
    config/EntityDefRegistry.hpp
    config/EntityDefRegistry.cpp
    io/BinaryReader.hpp
    vfs/IArchive.hpp
    vfs/PakArchive.hpp
    vfs/PakArchive.cpp
    vfs/ZipArchive.hpp
    vfs/ZipArchive.cpp
    vfs/DirArchive.hpp
    vfs/DirArchive.cpp
    vfs/VirtualFileSystem.hpp
    vfs/VirtualFileSystem.cpp
    bsp/BspTypes.hpp
    bsp/BspParser.hpp
    bsp/BspParser.cpp
    bsp/EntityParser.hpp
    bsp/EntityParser.cpp
    bsp/BspMeshBuilder.hpp
    bsp/BspMeshBuilder.cpp
    textures/ImageData.hpp
    textures/Palette.hpp
    textures/Palette.cpp
    textures/WalLoader.hpp
    textures/WalLoader.cpp
    textures/TextureLoader.hpp
    textures/TextureLoader.cpp
)

add_library(dequake::core ALIAS dequake_core)

target_include_directories(dequake_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
    PRIVATE
        ${CMAKE_SOURCE_DIR}/third_party/stb
)

target_link_libraries(dequake_core
    PUBLIC
        glm::glm
        nlohmann_json::nlohmann_json
    PRIVATE
        miniz
)

if(MSVC)
    target_compile_options(dequake_core PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus)
endif()
