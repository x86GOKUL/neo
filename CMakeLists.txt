cmake_minimum_required(VERSION 3.16)
project(neo VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(NEO_TOP_LEVEL ON)
else()
    set(NEO_TOP_LEVEL OFF)
endif()

option(NEO_BUILD_IMGUI "Build the Dear ImGui adapter (neo::imgui)" ON)
option(NEO_BUILD_EXAMPLES "Build the example programs" ${NEO_TOP_LEVEL})
set(NEO_IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui" CACHE PATH
    "Dear ImGui source folder, used when no 'imgui' target exists yet")

# --- Core: toolkit-independent, no dependencies ------------------------------
add_library(neo_core src/neo_core.cpp src/neo_text.cpp)
add_library(neo::core ALIAS neo_core)
target_include_directories(neo_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

if(MSVC)
    target_compile_options(neo_core PRIVATE /W4)
else()
    target_compile_options(neo_core PRIVATE -Wall -Wextra)
endif()

# --- Dear ImGui adapter -------------------------------------------------------
if(NEO_BUILD_IMGUI)
    # Projects that already build ImGui can define an 'imgui' target first,
    # and neo will use it instead of building its own copy.
    if(NOT TARGET imgui)
        add_library(imgui STATIC
            ${NEO_IMGUI_DIR}/imgui.cpp
            ${NEO_IMGUI_DIR}/imgui_draw.cpp
            ${NEO_IMGUI_DIR}/imgui_tables.cpp
            ${NEO_IMGUI_DIR}/imgui_widgets.cpp
            ${NEO_IMGUI_DIR}/imgui_demo.cpp)
        target_include_directories(imgui PUBLIC ${NEO_IMGUI_DIR})
        # Characters above U+FFFF (most emoji) need 32-bit ImWchar.
        target_compile_definitions(imgui PUBLIC IMGUI_USE_WCHAR32)
    endif()

    add_library(neo_imgui src/neo_imgui.cpp)
    add_library(neo::imgui ALIAS neo_imgui)
    target_link_libraries(neo_imgui PUBLIC neo_core imgui)
    if(MSVC)
        target_compile_options(neo_imgui PRIVATE /W4)
    else()
        target_compile_options(neo_imgui PRIVATE -Wall -Wextra)
    endif()
endif()

# --- Tests --------------------------------------------------------------------
option(NEO_BUILD_TESTS "Build the tests" ${NEO_TOP_LEVEL})
if(NEO_BUILD_TESTS AND NEO_BUILD_IMGUI)
    enable_testing()
    add_executable(neo_tests tests/test_neo.cpp)
    target_link_libraries(neo_tests PRIVATE neo_imgui)
    if(MINGW)
        target_link_options(neo_tests PRIVATE -static)
    endif()
    add_test(NAME neo_tests COMMAND neo_tests)
endif()

# --- Examples -----------------------------------------------------------------
if(NEO_BUILD_EXAMPLES AND NEO_BUILD_IMGUI AND WIN32)
    enable_language(RC)  # app icons (.rc files)
    add_executable(neo_demo_imgui WIN32
        examples/imgui_win32_dx11/main.cpp
        ${NEO_IMGUI_DIR}/backends/imgui_impl_win32.cpp
        ${NEO_IMGUI_DIR}/backends/imgui_impl_dx11.cpp)
    target_include_directories(neo_demo_imgui PRIVATE ${NEO_IMGUI_DIR}/backends)
    target_link_libraries(neo_demo_imgui PRIVATE neo_imgui d3d11 d3dcompiler dxgi dwmapi)
    if(MSVC)
        # Use main() instead of WinMain() with the WIN32 subsystem.
        target_link_options(neo_demo_imgui PRIVATE /ENTRY:mainCRTStartup)
    elseif(MINGW)
        # Self-contained .exe: no MinGW runtime DLLs needed next to it.
        target_link_options(neo_demo_imgui PRIVATE -static)
    endif()

    # BRUTE//BEAT: drum machine + bass synth showcase app.
    add_executable(brute_beat WIN32
        apps/common/platform_win32.cpp
        apps/brute_beat/app.cpp
        apps/brute_beat/synth.cpp
        apps/brute_beat/audio_win32.cpp
        apps/brute_beat/brute_beat.rc
        ${NEO_IMGUI_DIR}/backends/imgui_impl_win32.cpp
        ${NEO_IMGUI_DIR}/backends/imgui_impl_dx11.cpp)
    target_include_directories(brute_beat PRIVATE ${NEO_IMGUI_DIR}/backends apps/common)
    target_link_libraries(brute_beat PRIVATE neo_imgui d3d11 d3dcompiler dxgi dwmapi winmm)
    if(MSVC)
        target_link_options(brute_beat PRIVATE /ENTRY:mainCRTStartup)
    elseif(MINGW)
        target_link_options(brute_beat PRIVATE -static)
    endif()

    # Engine tests: synthesis, sequencer timing and WAV export, no audio device needed.
    if(NEO_BUILD_TESTS)
        add_executable(brute_beat_tests apps/brute_beat/synth_test.cpp apps/brute_beat/synth.cpp)
        if(MINGW)
            target_link_options(brute_beat_tests PRIVATE -static)
        endif()
        add_test(NAME brute_beat_tests COMMAND brute_beat_tests)
    endif()

    # BRUTE//SYS: system monitor showcase app.
    set(BRUTE_SYS_LIBS pdh iphlpapi psapi dxgi ws2_32 setupapi shell32)
    add_executable(brute_sys WIN32
        apps/common/platform_win32.cpp
        apps/brute_sys/app.cpp
        apps/brute_sys/sysinfo.cpp
        apps/brute_sys/brute_sys.rc
        ${NEO_IMGUI_DIR}/backends/imgui_impl_win32.cpp
        ${NEO_IMGUI_DIR}/backends/imgui_impl_dx11.cpp)
    target_include_directories(brute_sys PRIVATE ${NEO_IMGUI_DIR}/backends apps/common)
    target_link_libraries(brute_sys PRIVATE neo_imgui d3d11 d3dcompiler dwmapi ${BRUTE_SYS_LIBS})
    if(MSVC)
        target_link_options(brute_sys PRIVATE /ENTRY:mainCRTStartup)
    elseif(MINGW)
        target_link_options(brute_sys PRIVATE -static)
    endif()

    # Sampler tests: read the real machine, end only a child copy of themselves.
    if(NEO_BUILD_TESTS)
        add_executable(brute_sys_tests apps/brute_sys/sys_test.cpp apps/brute_sys/sysinfo.cpp)
        target_link_libraries(brute_sys_tests PRIVATE ${BRUTE_SYS_LIBS})
        if(MINGW)
            target_link_options(brute_sys_tests PRIVATE -static)
        endif()
        add_test(NAME brute_sys_tests COMMAND brute_sys_tests)
    endif()

    # BRUTE//LLM: local-LLM workstation on llama.cpp's llama-server, with BRUTE//SYS telemetry.
    add_executable(brute_llm WIN32
        apps/common/platform_win32.cpp
        apps/brute_llm/app.cpp
        apps/brute_llm/brute_llm.rc
        apps/brute_llm/chats.cpp
        apps/brute_llm/engine.cpp
        apps/brute_llm/gguf.cpp
        apps/brute_llm/hf.cpp
        apps/brute_llm/nvgpu.cpp
        apps/brute_llm/runtime.cpp
        apps/brute_sys/sysinfo.cpp
        ${NEO_IMGUI_DIR}/backends/imgui_impl_win32.cpp
        ${NEO_IMGUI_DIR}/backends/imgui_impl_dx11.cpp)
    target_include_directories(brute_llm PRIVATE ${NEO_IMGUI_DIR}/backends apps/common)
    target_link_libraries(brute_llm PRIVATE neo_imgui d3d11 d3dcompiler dwmapi winhttp crypt32 ${BRUTE_SYS_LIBS})
    if(MSVC)
        target_link_options(brute_llm PRIVATE /ENTRY:mainCRTStartup)
    elseif(MINGW)
        target_link_options(brute_llm PRIVATE -static)
    endif()
    if(NEO_BUILD_TESTS)
        add_executable(brute_llm_tests apps/brute_llm/llm_test.cpp apps/brute_llm/engine.cpp
            apps/brute_llm/gguf.cpp apps/brute_llm/hf.cpp apps/brute_llm/chats.cpp
            apps/brute_llm/runtime.cpp)
        target_link_libraries(brute_llm_tests PRIVATE winhttp ws2_32 crypt32)
        if(MINGW)
            target_link_options(brute_llm_tests PRIVATE -static)
        endif()
        add_test(NAME brute_llm_tests COMMAND brute_llm_tests)
    endif()
endif()
