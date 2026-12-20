add_executable(dequake_bsp_cli main.cpp)
target_link_libraries(dequake_bsp_cli PRIVATE dequake::core)

if(MSVC)
    target_compile_options(dequake_bsp_cli PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus)
endif()