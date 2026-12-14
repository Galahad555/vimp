# Game-independent session logic (unit-tested with a fake game)
add_library(vimp_client_core STATIC src/session.cpp src/session_peds.cpp)
target_include_directories(vimp_client_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(vimp_client_core PUBLIC vimp_net)
target_compile_definitions(vimp_client_core PUBLIC VIMP_SESSION_VERSION="${VIMP_VERSION_STRING}")
vimp_warnings(vimp_client_core)

if(VIMP_BUILD_PLUGIN)
    add_library(vimp-client MODULE
        src/plugin.cpp
        src/vise_game_impl.cpp
        src/ui.cpp
        src/config.cpp
        src/key_guard.cpp
        src/pose_hook.cpp)
    target_include_directories(vimp-client PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${PROJECT_SOURCE_DIR}/third_party/vise/include)
    target_link_libraries(vimp-client PRIVATE vimp_client_core vimp_server_core)
    if(WIN32)
        target_link_libraries(vimp-client PRIVATE psapi)
    endif()
    target_compile_definitions(vimp-client PRIVATE VIMP_VERSION="${VIMP_VERSION_STRING}")
    if(WIN32)
        set(_suffix ".asi")
    else()
        set(_suffix ".so")
    endif()
    set_target_properties(vimp-client PROPERTIES PREFIX "" SUFFIX "${_suffix}")
    if(NOT WIN32)
        target_compile_options(vimp-client PRIVATE -fvisibility=hidden)
    endif()
    vimp_warnings(vimp-client)
    install(TARGETS vimp-client LIBRARY DESTINATION plugins RUNTIME DESTINATION plugins)
endif()
