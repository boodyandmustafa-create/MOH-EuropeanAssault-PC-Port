cmake_minimum_required(VERSION 3.20)
project(moh_launcher CXX RC)

# The launcher is its own small program, built apart from the game project.
set(CMAKE_CXX_STANDARD 17)
# Static runtime: the launcher must start (and say "install the Visual C++ Redistributable") on a PC that lacks it.
# The game program itself keeps the normal dynamic runtime.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
add_executable(Launcher WIN32 launcher.cpp)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/launcher.ico")
    target_sources(Launcher PRIVATE launcher.rc)
endif()
option(MOH_WPNSHINE_TEST "Launch the separate Weapon Lighting test build" OFF)
if(MOH_WPNSHINE_TEST)
    target_compile_definitions(Launcher PRIVATE MOH_WPNSHINE_TEST)
    set_target_properties(Launcher PROPERTIES OUTPUT_NAME Launcher_wpnshine)
endif()
target_compile_definitions(Launcher PRIVATE UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(Launcher PRIVATE gdiplus bcrypt shell32 user32 gdi32)
if(MSVC)
    target_compile_options(Launcher PRIVATE /W3 /utf-8)
    target_link_options(Launcher PRIVATE /MANIFEST:NO)
endif()
