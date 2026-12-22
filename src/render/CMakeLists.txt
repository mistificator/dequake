add_library(dequake_render STATIC
    FlyCamera.hpp
    FlyCamera.cpp
    OrbitCamera.hpp
    OrbitCamera.cpp
    TextureCache.hpp
    TextureCache.cpp
    WorldRenderer.hpp
    WorldRenderer.cpp
    AabbRenderer.hpp
    AabbRenderer.cpp
    LogicGraphRenderer.hpp
    LogicGraphRenderer.cpp
    RayPicker.hpp
    RayPicker.cpp
    ModelAnimator.hpp
    ModelAnimator.cpp
    ModelBaker.hpp
    ModelBaker.cpp
    ModelRenderer.hpp
    ModelRenderer.cpp
    MapEntityScene.hpp
    MapEntityScene.cpp
)

add_library(dequake::render ALIAS dequake_render)

target_include_directories(dequake_render
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dequake_render
    PUBLIC
        dequake::core
        Qt6::OpenGL
)

if(MSVC)
    target_compile_options(dequake_render PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus)
endif()
