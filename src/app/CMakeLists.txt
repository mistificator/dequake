set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

add_executable(dequake_studio
    main.cpp
    MainWindow.hpp
    MainWindow.cpp
    ViewportWidget.hpp
    ViewportWidget.cpp
    ModelViewportWidget.hpp
    ModelViewportWidget.cpp
    panels/ActorBakePanel.hpp
    panels/ActorBakePanel.cpp
    panels/DialogueEditorWidget.hpp
    panels/DialogueEditorWidget.cpp
    panels/EntityInspectorDock.hpp
    panels/EntityInspectorDock.cpp
    panels/GlobalRemapDialog.hpp
    panels/GlobalRemapDialog.cpp
    panels/ModelStudioWidget.hpp
    panels/ModelStudioWidget.cpp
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

if(MSVC)
    target_compile_options(dequake_studio PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus)
endif()
