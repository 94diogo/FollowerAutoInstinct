cmake_minimum_required(VERSION 3.21)

project(FollowerAutoInstinct VERSION 1.2.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

# CommonLibSSE-NG (alandtse, tag v16.12.0): the same checkout FollowerNameplates
# pins as a submodule. SE + AE in one DLL, no VR.
set(COMMONLIB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../FollowerNameplates/extern/CommonLibSSE-NG")
set(ENABLE_SKYRIM_SE ON CACHE BOOL "" FORCE)
set(ENABLE_SKYRIM_AE ON CACHE BOOL "" FORCE)
set(ENABLE_SKYRIM_VR OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(SKSE_SUPPORT_PATCH_SAFETY OFF CACHE BOOL "" FORCE)
set(COMMONLIB_PREBUILT OFF CACHE BOOL "" FORCE)
set(COMMONLIB_ENABLE_IPO OFF CACHE BOOL "" FORCE)
add_subdirectory(${COMMONLIB_DIR} ${CMAKE_BINARY_DIR}/commonlib EXCLUDE_FROM_ALL)
include(${COMMONLIB_DIR}/cmake/CommonLibSSE.cmake)

find_package(spdlog CONFIG REQUIRED)
find_package(imgui CONFIG REQUIRED)

add_commonlibsse_plugin(FollowerAutoInstinct
    AUTHOR "SirTanejo"
    USE_ADDRESS_LIBRARY
    SOURCES
        src/main.cpp
        src/Proto.cpp
        src/Mcm.cpp
        src/Abilities.cpp
        src/Party.cpp
        src/Wheel.cpp
        src/Growth.cpp
        src/Sff.cpp
        src/Spells.cpp
        src/Skills.cpp
        src/RealCast.cpp)

target_include_directories(FollowerAutoInstinct PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(FollowerAutoInstinct PRIVATE spdlog::spdlog imgui::imgui d3d11.lib)
target_precompile_headers(FollowerAutoInstinct PRIVATE src/PCH.h)
target_compile_definitions(FollowerAutoInstinct PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(FollowerAutoInstinct PRIVATE /W4 /permissive- /Zc:preprocessor /utf-8)
