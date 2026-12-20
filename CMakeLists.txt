cmake_minimum_required(VERSION 3.24)
project(DequakeStudio VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Глобальные настройки для MSVC 2022
if(MSVC)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()

# --- Субмодули ---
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

# --- Qt6 ---
find_package(Qt6 REQUIRED COMPONENTS Widgets OpenGL OpenGLWidgets)

# --- Модули Dequake Studio ---
add_subdirectory(src/core)
add_subdirectory(src/render)
add_subdirectory(src/app)
add_subdirectory(tests/vfs_cli)
add_subdirectory(tests/bsp_cli)

