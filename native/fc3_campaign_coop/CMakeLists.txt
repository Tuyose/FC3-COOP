cmake_minimum_required(VERSION 3.20)
project(FC3CampaignCoop LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "FC3CampaignCoop MUST be built as 32-bit x86 (Win32) to match Far Cry 3.")
endif()

set(MINHOOK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../refs/far_cry_3/ext/MinHook")

add_library(dinput8 SHARED
    src/main.cpp
    src/config.cpp
    src/coop_net.cpp
    src/director.cpp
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
    target_link_options(dinput8 PRIVATE /SAFESEH:NO)
endif()

target_link_libraries(dinput8 PRIVATE
    "${MINHOOK_ROOT}/libMinHook.x86.lib"
    ws2_32
    user32
    kernel32
    shell32
)

set_target_properties(dinput8 PROPERTIES
    OUTPUT_NAME "dinput8"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
