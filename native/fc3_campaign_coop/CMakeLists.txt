cmake_minimum_required(VERSION 3.20)
project(FC3CampaignCoop LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "FC3CampaignCoop MUST be built as 32-bit x86 (Win32) to match Far Cry 3.")
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/MinHook/include/MinHook.h")
    set(MINHOOK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/MinHook")
else()
    set(MINHOOK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../refs/far_cry_3/ext/MinHook")
endif()

add_library(dinput8 SHARED
    src/main.cpp
    src/config.cpp
    src/crash_handler.cpp
    src/networking/reliable_channel.cpp
    src/movement/snapshot_buffer.cpp
    src/persistence/save_store.cpp
    src/coop_net.cpp
    src/director.cpp
    src/engine_bridge.cpp
    dinput8.def
)

target_include_directories(dinput8 PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${MINHOOK_ROOT}/include"
)

target_compile_definitions(dinput8 PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
)

if(MSVC)
    target_compile_options(dinput8 PRIVATE /W3 /MT /EHsc)
    target_link_options(dinput8 PRIVATE /SAFESEH:NO $<$<CONFIG:Release>:/LTCG>)
endif()

target_link_libraries(dinput8 PRIVATE
    "${MINHOOK_ROOT}/libMinHook.x86.lib"
    ws2_32
    psapi
    user32
    kernel32
    shell32
)

set_target_properties(dinput8 PROPERTIES
    OUTPUT_NAME "dinput8"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Standalone 32-bit x86 unit + integration test suite (ReliableChannel, SnapshotBuffer, SaveStore, CoopNet v3)
add_executable(fc3_net_test
    tests/fc3_net_test.cpp
    src/config.cpp
    src/networking/reliable_channel.cpp
    src/movement/snapshot_buffer.cpp
    src/persistence/save_store.cpp
    src/coop_net.cpp
)

target_include_directories(fc3_net_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_definitions(fc3_net_test PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
)

if(MSVC)
    target_compile_options(fc3_net_test PRIVATE /W3 /MT /EHsc)
endif()

target_link_libraries(fc3_net_test PRIVATE
    ws2_32
    user32
    kernel32
    shell32
)

set_target_properties(fc3_net_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
