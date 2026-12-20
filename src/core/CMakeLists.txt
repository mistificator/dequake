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
    textures/PcxLoader.hpp
    textures/PcxLoader.cpp
    textures/DdsLoader.hpp
    textures/DdsLoader.cpp
    textures/Q3ShaderTable.hpp
    textures/Q3ShaderTable.cpp
    textures/Q4MaterialTable.hpp
    textures/Q4MaterialTable.cpp
    textures/TextureLoader.hpp
    textures/TextureLoader.cpp
    models/ModelTypes.hpp
    models/AssimpVfsIOSystem.hpp
    models/AssimpVfsIOSystem.cpp
    models/AssimpModelLoader.hpp
    models/AssimpModelLoader.cpp
    models/Q3SkinParser.hpp
    models/Q3SkinParser.cpp
    models/Q3AnimConfig.hpp
    models/Q3AnimConfig.cpp
    models/Q4AssemblyResolver.hpp
    models/Q4AssemblyResolver.cpp
    models/Md2Loader.hpp
    models/Md2Loader.cpp
    models/Md3Loader.hpp
    models/Md3Loader.cpp
    models/ModelLoader.hpp
    models/ModelLoader.cpp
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
        assimp::assimp
)

if(MSVC)
    target_compile_options(dequake_core PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus)
endif()
