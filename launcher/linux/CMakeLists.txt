cmake_minimum_required(VERSION 3.20)
project(Basara2_Launcher_Linux LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(PS2_LINUX_BUILD "/root/build-linux-root" CACHE PATH "Path to PS2Recomp Linux build dir")
set(RAYLIB_SRC_DIR "/root/build-linux/_deps/raylib-src" CACHE PATH "Path to cached raylib source dir")

add_executable(Basara2_Launcher launcher_linux.cpp)

target_include_directories(Basara2_Launcher PRIVATE
    "${PS2_LINUX_BUILD}/_deps/imgui-src"
    "${PS2_LINUX_BUILD}/_deps/rlimgui-src"
    "${RAYLIB_SRC_DIR}/src"
    "${PS2_LINUX_BUILD}/_deps/raylib-build/raylib/include"
)

target_link_libraries(Basara2_Launcher PRIVATE
    "${PS2_LINUX_BUILD}/ps2xRuntime/librlImGui.a"
    "${PS2_LINUX_BUILD}/ps2xRuntime/libimgui.a"
    "${PS2_LINUX_BUILD}/_deps/raylib-build/raylib/libraylib.a"
    GL
    X11
    Xrandr
    Xi
    Xinerama
    Xcursor
    pthread
    dl
    m
)
