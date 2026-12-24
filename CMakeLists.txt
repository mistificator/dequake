cmake_minimum_required(VERSION 3.24)
project(DequakeStudio VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(DEQUAKE_BUILD_TESTS "Build CLI test utilities" ON)

# Глобальные настройки для MSVC 2022
if(MSVC)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()

# Единая выходная раскладка: все бинарники складываются рядом в bin/<Config>/,
# а игровые DLL переопределяют свой вывод на подпапки q2_rerelease/ и q2_classic/
set(DEQUAKE_BIN_DIR "${CMAKE_BINARY_DIR}/bin/$<CONFIG>")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${DEQUAKE_BIN_DIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${DEQUAKE_BIN_DIR}")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/$<CONFIG>")

# --- Субмодули ---
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(JSON_Install OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/nlohmann_json)

set(GLM_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/glm)

set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(INSTALL_PROJECT OFF CACHE BOOL "" FORCE)
set(AMALGAMATE_SOURCES OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/miniz)
target_compile_definitions(miniz PUBLIC MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
if(MSVC)
    # miniz/CMakeLists.txt жёстко добавляет /Zi, что конфликтует с sccache
    set_target_properties(miniz PROPERTIES C_COMPILER_LAUNCHER "")
endif()

# Assimp: статическая сборка без тестов, утилит и экспортёров
set(ASSIMP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_ASSIMP_TOOLS OFF CACHE BOOL "" FORCE)
set(ASSIMP_INSTALL OFF CACHE BOOL "" FORCE)
set(ASSIMP_NO_EXPORT ON CACHE BOOL "" FORCE)
set(ASSIMP_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_ZLIB ON CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_ALL_EXPORTERS_BY_DEFAULT OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_MD2_IMPORTER ON CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_MD3_IMPORTER ON CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_MD5_IMPORTER ON CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_GLTF_IMPORTER ON CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_OBJ_IMPORTER ON CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_FBX_IMPORTER ON CACHE BOOL "" FORCE)
add_subdirectory(third_party/assimp)

# meshoptimizer (опциональный субмодуль для топологической децимации тяжёлых моделей под лимит MD2)
if(EXISTS "${CMAKE_SOURCE_DIR}/third_party/meshoptimizer/CMakeLists.txt")
    set(MESHOPT_BUILD_DEMO OFF CACHE BOOL "" FORCE)
    set(MESHOPT_BUILD_GLTFPACK OFF CACHE BOOL "" FORCE)
    set(MESHOPT_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    add_subdirectory(third_party/meshoptimizer)
endif()

# jsoncpp и fmt для Quake II Remaster DLL
if(EXISTS "${CMAKE_SOURCE_DIR}/third_party/jsoncpp/CMakeLists.txt")
    set(JSONCPP_WITH_TESTS OFF CACHE BOOL "" FORCE)
    set(JSONCPP_WITH_POST_BUILD_UNITTEST OFF CACHE BOOL "" FORCE)
    set(JSONCPP_WITH_WARNING_AS_ERROR OFF CACHE BOOL "" FORCE)
    set(JSONCPP_WITH_PKGCONFIG_SUPPORT OFF CACHE BOOL "" FORCE)
    set(JSONCPP_WITH_CMAKE_PACKAGE OFF CACHE BOOL "" FORCE)
    set(BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)
    set(BUILD_OBJECT_LIBS OFF CACHE BOOL "" FORCE)
    add_subdirectory(third_party/jsoncpp)
endif()

if(EXISTS "${CMAKE_SOURCE_DIR}/third_party/fmt/CMakeLists.txt")
    set(FMT_DOC OFF CACHE BOOL "" FORCE)
    set(FMT_TEST OFF CACHE BOOL "" FORCE)
    set(FMT_INSTALL OFF CACHE BOOL "" FORCE)
    add_subdirectory(third_party/fmt)
    if(MSVC)
        target_compile_definitions(fmt PUBLIC _SILENCE_STDEXT_ARR_ITERS_DEPRECATION_WARNING)
    endif()
endif()

# --- Qt6 ---
find_package(Qt6 REQUIRED COMPONENTS Widgets OpenGL OpenGLWidgets)

# --- Модули Dequake Studio ---
add_subdirectory(src/core)
add_subdirectory(src/render)
add_subdirectory(src/app)
add_subdirectory(src/game_rerelease)
add_subdirectory(src/game_classic)

if(DEQUAKE_BUILD_TESTS)
    if(EXISTS "${CMAKE_SOURCE_DIR}/tests/vfs_cli/CMakeLists.txt")
        add_subdirectory(tests/vfs_cli)
    endif()
    if(EXISTS "${CMAKE_SOURCE_DIR}/tests/bsp_cli/CMakeLists.txt")
        add_subdirectory(tests/bsp_cli)
    endif()
    if(EXISTS "${CMAKE_SOURCE_DIR}/tests/patch_cli/CMakeLists.txt")
        add_subdirectory(tests/patch_cli)
    endif()
endif()

# --- Правила установки (staging для установщика NSIS и portable-архива) ---
if(WIN32)
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION ".")
    set(CMAKE_INSTALL_UCRT_LIBRARIES TRUE)
    include(InstallRequiredSystemLibraries)
endif()

if(EXISTS "${CMAKE_SOURCE_DIR}/config/q2_entities.json")
    install(FILES "${CMAKE_SOURCE_DIR}/config/q2_entities.json" DESTINATION "config")
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/config/resources.example.json")
    install(FILES "${CMAKE_SOURCE_DIR}/config/resources.example.json" DESTINATION "config")
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/README.md")
    install(FILES "${CMAKE_SOURCE_DIR}/README.md" DESTINATION ".")
endif()
