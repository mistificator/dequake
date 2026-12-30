add_library(dequake_patch_runtime STATIC
    util/StringUtil.hpp
    util/MathUtil.hpp
    util/PathUtil.hpp
    util/ParseUtil.hpp
    bsp/BspTypes.hpp
    bsp/EntityParser.hpp
    bsp/EntityParser.cpp
    patches/PatchKeys.h
    patches/dequake_actor_anim_config.h
    patches/dequake_runtime_config.h
    patches/dequake_game_helpers.h
    patches/dequake_game_helpers.cpp
    patches/GlobalRemapRules.hpp
    patches/GlobalRemapRules.cpp
    patches/MapOverridePatch.hpp
    patches/MapOverridePatch.cpp
    patches/EntityPatchRuntime.hpp
    patches/EntityPatchRuntime.cpp
    patches/dequake_patch_bridge.h
    patches/dequake_patch_bridge.cpp
    rpg/DialogueTypes.hpp
    rpg/DialogueEngine.hpp
    rpg/DialogueEngine.cpp
    rpg/RpgStateStore.hpp
    rpg/RpgStateStore.cpp
    rpg/HudProfileManager.hpp
    rpg/HudProfileManager.cpp
    rpg/DebugSocketServer.hpp
    rpg/DebugSocketServer.cpp
    rpg/HeroCreatorUi.hpp
    rpg/HeroCreatorUi.cpp
    rpg/CompanionMotor.hpp
    rpg/CompanionMotor.cpp
    rpg/CompanionAi.hpp
    rpg/CompanionAi.cpp
    rpg/dequake_rpg_bridge.h
    rpg/dequake_rpg_bridge.cpp
    rpg/dequake_dialogue_bridge.h
    rpg/dequake_dialogue_bridge.cpp
    rpg/dequake_game_runtime.h
    rpg/dequake_game_runtime.cpp
    rpg/dequake_game_runtime_internal.hpp
    rpg/dequake_game_runtime_ui.cpp
)

add_library(dequake::patch_runtime ALIAS dequake_patch_runtime)

target_include_directories(dequake_patch_runtime
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dequake_patch_runtime
    PUBLIC
        glm::glm
        nlohmann_json::nlohmann_json
)

if(WIN32)
    target_link_libraries(dequake_patch_runtime PUBLIC ws2_32)
endif()

if(MSVC)
    target_compile_options(dequake_patch_runtime PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus)
endif()

# Полное ядро Dequake Studio (VFS, BSP-геометрия, текстуры, модели)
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
    bsp/BspParser.hpp
    bsp/BspParser.cpp
    bsp/BspMeshBuilder.hpp
    bsp/BspMeshBuilder.cpp
    bsp/EntityLogicGraph.hpp
    bsp/EntityLogicGraph.cpp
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
    textures/TextureAtlasPacker.hpp
    textures/TextureAtlasPacker.cpp
    textures/TextureLoader.hpp
    textures/TextureLoader.cpp
    textures/LiveTextureOverlay.hpp
    textures/LiveTextureOverlay.cpp
    textures/TextureProcessor.hpp
    textures/TextureProcessor.cpp
    textures/WalWriter.hpp
    textures/WalWriter.cpp
    textures/TexturePaintEngine.hpp
    textures/TexturePaintEngine.cpp
    textures/TextureUndoHistory.hpp
    textures/TextureUndoHistory.cpp
    patches/TexturePatchSet.hpp
    patches/TexturePatchSet.cpp
    patches/BspTextureExporter.hpp
    patches/BspTextureExporter.cpp
    models/Md2Writer.hpp
    models/Md2Writer.cpp
    models/ModelTypes.hpp
    models/ActorBakeRecipe.hpp
    models/ActorBakeRecipe.cpp
    models/AssimpVfsIOSystem.hpp
    models/AssimpVfsIOSystem.cpp
    models/AssimpModelLoader.hpp
    models/AssimpModelLoader.cpp
    models/PlayerModelCatalog.hpp
    models/PlayerModelCatalog.cpp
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
    models/MdcLoader.hpp
    models/MdcLoader.cpp
    models/MdsLoader.hpp
    models/MdsLoader.cpp
    models/RtcwAnimConfig.hpp
    models/RtcwAnimConfig.cpp
    models/RtcwAssemblyResolver.hpp
    models/RtcwAssemblyResolver.cpp
    models/ModelLoader.hpp
    models/ModelLoader.cpp
    models/IqmLoader.hpp
    models/IqmLoader.cpp
    models/Md5Writer.hpp
    models/Md5Writer.cpp
    models/MeshSubdivider.hpp
    models/MeshSubdivider.cpp
    models/WeaponCatalog.hpp
    models/WeaponCatalog.cpp
    packaging/ModPackager.hpp
    packaging/ModPackager.cpp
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
        dequake::patch_runtime
    PRIVATE
        miniz
        assimp::assimp
)

target_link_libraries(dequake_core PRIVATE meshoptimizer)
target_compile_definitions(dequake_core PRIVATE DEQUAKE_HAS_MESHOPT=1)

if(MSVC)
    target_compile_options(dequake_core PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus)
endif()
