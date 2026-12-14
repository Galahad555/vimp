cmake_minimum_required(VERSION 3.24)
project(vimp VERSION 0.4.2 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(VIMP_BUILD_PLUGIN "Build the VISE client plugin (vimp-client.asi / .so)" ON)
option(VIMP_BUILD_TESTS "Build unit and integration tests" ON)

if(MSVC)
    # Static CRT: the .asi and .exe run on machines without the VC++ redistributable.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

include(FetchContent)
FetchContent_Declare(enet
    GIT_REPOSITORY https://github.com/lsalzman/enet.git
    GIT_TAG v1.3.18
    GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(enet)
target_include_directories(enet PUBLIC $<BUILD_INTERFACE:${enet_SOURCE_DIR}/include>)
if(WIN32)
    target_link_libraries(enet PUBLIC ws2_32 winmm)
endif()

set(VIMP_VERSION_STRING "${PROJECT_VERSION}")

function(vimp_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /wd4456 /permissive- /utf-8)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

# Protocol + interpolation (header only)
add_library(vimp_proto INTERFACE)
target_include_directories(vimp_proto INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/proto/include)

# Networking (ENet wrappers + LAN discovery)
add_library(vimp_net STATIC net/src/net.cpp net/src/discovery.cpp)
target_include_directories(vimp_net PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/net/include)
target_link_libraries(vimp_net PUBLIC vimp_proto PRIVATE enet)
if(WIN32)
    target_link_libraries(vimp_net PUBLIC ws2_32 iphlpapi)
endif()
find_package(Threads REQUIRED)
target_link_libraries(vimp_net PUBLIC Threads::Threads)
vimp_warnings(vimp_net)

# Server core (used by vimp-server and embedded in the plugin)
add_library(vimp_server_core STATIC server/src/server.cpp)
target_include_directories(vimp_server_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/server/include)
target_link_libraries(vimp_server_core PUBLIC vimp_net PRIVATE enet)
vimp_warnings(vimp_server_core)

add_executable(vimp-server server/src/main.cpp)
target_link_libraries(vimp-server PRIVATE vimp_server_core)
vimp_warnings(vimp-server)

add_executable(vimp-bot bot/main.cpp)
target_link_libraries(vimp-bot PRIVATE vimp_net)
vimp_warnings(vimp-bot)

# Game-independent client logic (session, remote entities) + the VISE plugin
add_subdirectory(client)

if(VIMP_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

install(TARGETS vimp-server vimp-bot RUNTIME DESTINATION .)
