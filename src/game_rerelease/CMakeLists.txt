set(Q2_RERELEASE_DIR "${CMAKE_SOURCE_DIR}/third_party/q2_rerelease/rerelease")
set(JSONCPP_DIR "${CMAKE_SOURCE_DIR}/third_party/jsoncpp")
set(FMT_DIR "${CMAKE_SOURCE_DIR}/third_party/fmt")

if(NOT EXISTS "${Q2_RERELEASE_DIR}/g_main.cpp")
    message(STATUS "Skipping dequake_game_rerelease (third_party/q2_rerelease not found)")
    return()
endif()

if(NOT EXISTS "${JSONCPP_DIR}/CMakeLists.txt")
    message(STATUS "Skipping dequake_game_rerelease (third_party/jsoncpp not found)")
    return()
endif()

if(NOT EXISTS "${FMT_DIR}/CMakeLists.txt")
    message(STATUS "Skipping dequake_game_rerelease (third_party/fmt not found)")
    return()
endif()

file(GLOB_RECURSE RERELEASE_SOURCES CONFIGURE_DEPENDS
    "${Q2_RERELEASE_DIR}/*.cpp"
)
list(FILTER RERELEASE_SOURCES EXCLUDE REGEX "/(fmt|json)/")

set_source_files_properties(
    "${Q2_RERELEASE_DIR}/g_main.cpp"
    PROPERTIES
        COMPILE_DEFINITIONS "GetGameAPI=DequakeUpstream_GetGameAPI"
)

add_library(dequake_game_rerelease SHARED
    ${RERELEASE_SOURCES}
    dequake_rerelease_entry.cpp
)

set_target_properties(dequake_game_rerelease PROPERTIES
    OUTPUT_NAME "game_x64"
    PREFIX ""
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    RUNTIME_OUTPUT_DIRECTORY "${DEQUAKE_BIN_DIR}/q2_rerelease"
    LIBRARY_OUTPUT_DIRECTORY "${DEQUAKE_BIN_DIR}/q2_rerelease"
    PDB_OUTPUT_DIRECTORY "${DEQUAKE_BIN_DIR}/q2_rerelease"
)

target_include_directories(dequake_game_rerelease
    PRIVATE
        "${Q2_RERELEASE_DIR}"
        "${JSONCPP_DIR}/include"
)

target_compile_definitions(dequake_game_rerelease
    PRIVATE
        GAME_INCLUDE
        KEX_Q2GAME_EXPORTS
        KEX_Q2GAME_DYNAMIC
        KEX_Q2_GAME
        NO_FMT_SOURCE
        _CRT_SECURE_NO_WARNINGS
        NOMINMAX
        WIN32_LEAN_AND_MEAN
)

target_link_libraries(dequake_game_rerelease
    PRIVATE
        dequake::patch_runtime
        jsoncpp_static
        fmt::fmt
)

if(MSVC)
    target_compile_options(dequake_game_rerelease PRIVATE /W1 /permissive- /wd4005 /utf-8 /Zc:__cplusplus /bigobj)
endif()

install(TARGETS dequake_game_rerelease
    RUNTIME DESTINATION "q2_rerelease"
    LIBRARY DESTINATION "q2_rerelease"
)
