set(YQUAKE2_DIR "${CMAKE_SOURCE_DIR}/third_party/yquake2")
set(YQUAKE2_GAME_DIR "${YQUAKE2_DIR}/src/game")
set(YQUAKE2_SHARED_DIR "${YQUAKE2_DIR}/src/common/shared")

if(NOT EXISTS "${YQUAKE2_GAME_DIR}/g_main.c")
    message(STATUS "Skipping dequake_game_classic (third_party/yquake2 not found)")
    return()
endif()

file(GLOB_RECURSE YQUAKE2_GAME_SOURCES CONFIGURE_DEPENDS
    "${YQUAKE2_GAME_DIR}/*.c"
)

set(YQUAKE2_SHARED_SOURCES
    "${YQUAKE2_SHARED_DIR}/flash.c"
    "${YQUAKE2_SHARED_DIR}/rand.c"
    "${YQUAKE2_SHARED_DIR}/shared.c"
)

# Переименовываем оригинальную GetGameAPI только в g_main.c (субмодуль остаётся нетронутым)
set_source_files_properties(
    "${YQUAKE2_GAME_DIR}/g_main.c"
    PROPERTIES
        COMPILE_DEFINITIONS "GetGameAPI=DequakeUpstream_GetGameAPI"
)

add_library(dequake_game_classic SHARED
    ${YQUAKE2_GAME_SOURCES}
    ${YQUAKE2_SHARED_SOURCES}
    dequake_classic_entry.c
)

set_target_properties(dequake_game_classic PROPERTIES
    OUTPUT_NAME "gamex86_64"
    PREFIX ""
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    LINKER_LANGUAGE CXX
    RUNTIME_OUTPUT_DIRECTORY "${DEQUAKE_BIN_DIR}/q2_classic"
    LIBRARY_OUTPUT_DIRECTORY "${DEQUAKE_BIN_DIR}/q2_classic"
    PDB_OUTPUT_DIRECTORY "${DEQUAKE_BIN_DIR}/q2_classic"
)

target_include_directories(dequake_game_classic
    PRIVATE
        "${YQUAKE2_GAME_DIR}"
        "${YQUAKE2_DIR}/src"
)

target_compile_definitions(dequake_game_classic
    PRIVATE
        YQ2OSTYPE="Windows"
        YQ2ARCH="x86_64"
        _CRT_SECURE_NO_WARNINGS
        _USE_MATH_DEFINES
        NOMINMAX
        WIN32_LEAN_AND_MEAN
)

target_link_libraries(dequake_game_classic
    PRIVATE
        dequake::patch_runtime
)

if(MSVC)
    target_compile_options(dequake_game_classic PRIVATE /W1 /utf-8)
endif()

# Дублируем выходной файл как game.dll для Yamagi Quake II рядом с gamex86_64.dll (Q2RTX / Q2PRO)
add_custom_command(TARGET dequake_game_classic POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:dequake_game_classic>"
        "$<TARGET_FILE_DIR:dequake_game_classic>/game$<TARGET_FILE_SUFFIX:dequake_game_classic>"
    COMMENT "Copying gamex86_64.dll -> game.dll for Yamagi Quake II"
)

install(TARGETS dequake_game_classic
    RUNTIME DESTINATION "q2_classic"
    LIBRARY DESTINATION "q2_classic"
)

install(FILES
    "$<TARGET_FILE_DIR:dequake_game_classic>/game$<TARGET_FILE_SUFFIX:dequake_game_classic>"
    DESTINATION "q2_classic"
)
