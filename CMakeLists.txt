cmake_minimum_required(VERSION 3.18)
project(SplatPCOfflineBattle CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(_builtin_model_bin "${CMAKE_CURRENT_SOURCE_DIR}/data/offline_battle_learned.bin")
set(_builtin_model_hdr "${CMAKE_CURRENT_BINARY_DIR}/generated/builtin_learned_model.h")

add_custom_command(
    OUTPUT "${_builtin_model_hdr}"
    COMMAND ${CMAKE_COMMAND}
        "-DINPUT_FILE=${_builtin_model_bin}"
        "-DOUTPUT_FILE=${_builtin_model_hdr}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/embed_model.cmake"
    DEPENDS "${_builtin_model_bin}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/embed_model.cmake"
    COMMENT "Embedding bundled learned AI model into builtin_learned_model.h"
    VERBATIM
)

add_library(offline_battle_core STATIC
    src/mod_config.cpp
    src/offline_menu_ui.cpp
    src/stage_previews.cpp
    src/ai_weapons.cpp
    src/ai_stage_kcl.cpp
    src/ai_map_nav.cpp
    src/ai_perception.cpp
    src/ai_imitation.cpp
    src/ai_selfplay.cpp
    src/ai_director.cpp
    src/ai_bot.cpp
    src/lobby_ui_hooks.cpp
    src/vs_offline_hooks.cpp
    "${_builtin_model_hdr}"
)

target_include_directories(offline_battle_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
)

if(WIN32)
    target_link_libraries(offline_battle_core PUBLIC shell32)
    if(MSVC)
        target_compile_options(offline_battle_core PUBLIC /utf-8 /EHsc /W4)
        target_compile_definitions(offline_battle_core PUBLIC _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
    else()
        target_compile_options(offline_battle_core PUBLIC -Wall -Wextra)
    endif()
else()
    target_compile_options(offline_battle_core PRIVATE -fPIC -Wall -Wextra)
    find_package(Threads REQUIRED)
    target_link_libraries(offline_battle_core PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
    find_library(MATH_LIB m)
    if(MATH_LIB)
        target_link_libraries(offline_battle_core PUBLIC ${MATH_LIB})
    endif()
endif()

add_library(offline_battle MODULE src/mod_entry.cpp)
target_link_libraries(offline_battle PRIVATE offline_battle_core)
set_target_properties(offline_battle PROPERTIES PREFIX "")
if(MINGW)
    target_link_options(offline_battle PRIVATE -static)
elseif(MSVC)
    target_compile_options(offline_battle PRIVATE /utf-8 /W4)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(offline_battle PRIVATE -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL)
endif()

add_executable(offline_battle_ai_tool tools/ai_dataset_tool.cpp)
target_link_libraries(offline_battle_ai_tool PRIVATE offline_battle_core)
if(MSVC)
    target_compile_options(offline_battle_ai_tool PRIVATE /utf-8 /W4)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(offline_battle_ai_tool PRIVATE -static-libstdc++ -static-libgcc)
endif()

option(OFFLINE_BATTLE_BUILD_TESTS "Build Offline Battle unit and mod API tests" ON)
if(OFFLINE_BATTLE_BUILD_TESTS)
    enable_testing()

    add_executable(offline_battle_tests tests/test_ai_behavior.cpp)
    target_link_libraries(offline_battle_tests PRIVATE offline_battle_core)
    if(MSVC)
        target_compile_options(offline_battle_tests PRIVATE /utf-8 /W4)
    endif()
    add_test(NAME offline_battle_ai COMMAND offline_battle_tests)

    add_executable(offline_battle_mod_test tests/test_mod_integration.cpp)
    target_include_directories(offline_battle_mod_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    if(NOT WIN32)
        target_link_libraries(offline_battle_mod_test PRIVATE ${CMAKE_DL_LIBS})
    elseif(MSVC)
        target_compile_options(offline_battle_mod_test PRIVATE /utf-8 /W4)
    endif()
    add_test(NAME offline_battle_mod_integration COMMAND offline_battle_mod_test $<TARGET_FILE:offline_battle>)
endif()

set(SPLATPC_PORT_INCLUDE_DIR "" CACHE PATH "Optional path to SplatPC-Splatoon-Native-PC-Port/SplatPortEngine for header sync")
set(_sync_upstream_arg "")
if(NOT SPLATPC_PORT_INCLUDE_DIR STREQUAL "")
    set(_sync_upstream_arg "-DUPSTREAM_DIR=${SPLATPC_PORT_INCLUDE_DIR}")
endif()

add_custom_target(check_mod_api
    COMMAND ${CMAKE_COMMAND} -DMODE=check ${_sync_upstream_arg} -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/sync_mod_api.cmake"
    COMMENT "Checking Mod API headers against SplatPC-Splatoon-Native-PC-Port"
    VERBATIM
)

add_custom_target(sync_mod_api
    COMMAND ${CMAKE_COMMAND} -DMODE=sync ${_sync_upstream_arg} -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/sync_mod_api.cmake"
    COMMENT "Syncing Mod API headers from SplatPC-Splatoon-Native-PC-Port"
    VERBATIM
)
