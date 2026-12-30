set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

add_executable(dequake_studio
    main.cpp
    StudioSettings.hpp
    StudioSettings.cpp
    PatchHistory.hpp
    PatchHistory.cpp
    SoundPreviewPlayer.hpp
    SoundPreviewPlayer.cpp
    DebugBridgeClient.hpp
    DebugBridgeClient.cpp
    MapDocumentController.hpp
    MapDocumentController.cpp
    MainWindow.hpp
    MainWindow.cpp
    ViewportWidget.hpp
    ViewportWidget.cpp
    ModelViewportWidget.hpp
    ModelViewportWidget.cpp
    panels/EntityInspectorDock.hpp
    panels/EntityInspectorDock.cpp
    panels/CompanionInspectorPanel.hpp
    panels/CompanionInspectorPanel.cpp
    panels/TexturePatchDock.hpp
    panels/TexturePatchDock.cpp
    panels/GlobalRemapDialog.hpp
    panels/GlobalRemapDialog.cpp
    panels/HistoryDock.hpp
    panels/HistoryDock.cpp
    panels/WorldStateSimDock.hpp
    panels/WorldStateSimDock.cpp
    panels/SoundBrowserDock.hpp
    panels/SoundBrowserDock.cpp
    panels/DebugBridgeDock.hpp
    panels/DebugBridgeDock.cpp
    panels/ModelStudioWidget.hpp
    panels/ModelStudioWidget.cpp
    panels/ModelStudioBakeExport.cpp
    panels/ActorBakePanel.hpp
    panels/ActorBakePanel.cpp
    panels/DialoguePlaytestDialog.hpp
    panels/DialoguePlaytestDialog.cpp
    panels/DialogueGraphView.hpp
    panels/DialogueGraphView.cpp
    panels/DialogueEditorWidget.hpp
    panels/DialogueEditorWidget.cpp
    panels/ModPackagerDialog.hpp
    panels/ModPackagerDialog.cpp
    panels/ResourceBrowserWidget.hpp
    panels/ResourceBrowserWidget.cpp
    panels/DialogueNodeEditorPanel.hpp
    panels/DialogueNodeEditorPanel.cpp
    panels/TextureCanvasWidget.hpp
    panels/TextureCanvasWidget.cpp
    panels/TextureStudioWidget.hpp
    panels/TextureStudioWidget.cpp
    panels/ResourceStatusStyle.hpp
    panels/ColorPalettePanel.hpp
    panels/ColorPalettePanel.cpp
    ${CMAKE_SOURCE_DIR}/shaders/shaders.qrc
)

if(WIN32)
    set_target_properties(dequake_studio PROPERTIES WIN32_EXECUTABLE TRUE)
endif()

target_include_directories(dequake_studio
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dequake_studio
    PRIVATE
        dequake::core
        dequake::render
        Qt6::Widgets
        Qt6::OpenGL
        Qt6::OpenGLWidgets
)

if(WIN32)
    target_link_libraries(dequake_studio PRIVATE winmm ws2_32)
endif()

if(MSVC)
    target_compile_options(dequake_studio PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus)
endif()

# Копируем базовые конфиги рядом с бинарником для автономного запуска из bin/<Config>/
if(EXISTS "${CMAKE_SOURCE_DIR}/config/q2_entities.json")
    add_custom_command(TARGET dequake_studio POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:dequake_studio>/config"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/config/q2_entities.json"
            "$<TARGET_FILE_DIR:dequake_studio>/config/q2_entities.json"
        COMMENT "Copying config/q2_entities.json next to dequake_studio"
    )
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/config/resources.example.json")
    add_custom_command(TARGET dequake_studio POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:dequake_studio>/config"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/config/resources.example.json"
            "$<TARGET_FILE_DIR:dequake_studio>/config/resources.example.json"
        COMMENT "Copying config/resources.example.json next to dequake_studio"
    )
endif()

install(TARGETS dequake_studio
    RUNTIME DESTINATION "."
)
