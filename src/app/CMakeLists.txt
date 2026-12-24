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
    panels/ActorBakePanel.hpp
    panels/ActorBakePanel.cpp
    panels/DialoguePlaytestDialog.hpp
    panels/DialoguePlaytestDialog.cpp
    panels/DialogueEditorWidget.hpp
    panels/DialogueEditorWidget.cpp
    ${CMAKE_SOURCE_DIR}/shaders/shaders.qrc
)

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
