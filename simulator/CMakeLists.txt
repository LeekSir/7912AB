cmake_minimum_required(VERSION 3.16)
project(ai_speaker_ui_sim C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# 两种目录布局都支持：
#   1) 仓库内 simulator/：引用 ../apps/... 下的真实 UI 与 LVGL
#   2) 独立导出的 simulator_standalone/：引用本目录下 ui/、llm/、vendor/lvgl_v8/
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/ui/talk_ui/custom/watch_ui.c")
    set(DEFAULT_LVGL_DIR "${CMAKE_CURRENT_LIST_DIR}/vendor/lvgl_v8")
    set(DEFAULT_UI_CUSTOM_DIR "${CMAKE_CURRENT_LIST_DIR}/ui/talk_ui/custom")
    set(DEFAULT_UI_LLM_DIR "${CMAKE_CURRENT_LIST_DIR}/llm")
else()
    set(REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/..")
    set(DEFAULT_LVGL_DIR "${REPO_ROOT}/apps/common/example/third_party/lvgl_v8")
    set(DEFAULT_UI_CUSTOM_DIR "${REPO_ROOT}/apps/wifi_story_machine/ui/talk_ui/custom")
    set(DEFAULT_UI_LLM_DIR "${REPO_ROOT}/apps/wifi_story_machine/llm")
endif()

set(LVGL_DIR "${DEFAULT_LVGL_DIR}" CACHE PATH "LVGL v8 source directory")
set(UI_CUSTOM_DIR "${DEFAULT_UI_CUSTOM_DIR}" CACHE PATH "AI speaker UI custom source directory")
set(UI_LLM_DIR "${DEFAULT_UI_LLM_DIR}" CACHE PATH "story_voice.h directory")

if(WIN32)
    set(UI_SIM_WIN32_BACKEND_DEFAULT ON)
else()
    set(UI_SIM_WIN32_BACKEND_DEFAULT OFF)
endif()
option(UI_SIM_WIN32_BACKEND "Windows 平台使用 Win32 GDI 后端（不依赖 SDL2）" ${UI_SIM_WIN32_BACKEND_DEFAULT})
option(UI_SIM_USE_SDL2 "即使 Windows 也强制使用 SDL2 后端" OFF)
if(WIN32 AND UI_SIM_USE_SDL2)
    set(UI_SIM_WIN32_BACKEND OFF)
endif()

if(NOT EXISTS "${LVGL_DIR}/lvgl.h")
    message(FATAL_ERROR "找不到 LVGL: ${LVGL_DIR}")
endif()
if(NOT EXISTS "${UI_CUSTOM_DIR}/watch_ui.c")
    message(FATAL_ERROR "找不到 UI 源码: ${UI_CUSTOM_DIR}")
endif()

# LVGL v8 全部源码（与实机 Makefile 的源文件集合一致）
file(GLOB_RECURSE LVGL_SOURCES CONFIGURE_DEPENDS "${LVGL_DIR}/src/*.c")

set(UI_SOURCES
    "${UI_CUSTOM_DIR}/watch_ui.c"
    "${UI_CUSTOM_DIR}/ui_speaker.c"
    "${UI_CUSTOM_DIR}/audio_focus.c"
    "${UI_CUSTOM_DIR}/lv_font_watch_20.c"
    "${UI_CUSTOM_DIR}/lv_font_watch_14.c"
    "${UI_CUSTOM_DIR}/lv_font_supp_20.c"
    "${UI_CUSTOM_DIR}/lv_font_supp_14.c"
    "${UI_CUSTOM_DIR}/lv_font_supp2_20.c"
    "${UI_CUSTOM_DIR}/lv_font_supp2_14.c"
    "${UI_CUSTOM_DIR}/lv_font_music_16.c"
    "${UI_CUSTOM_DIR}/lv_font_music_fb_16.c"
    "${UI_CUSTOM_DIR}/sunflower_logo.c"
)

set(SIM_SOURCES
    "${CMAKE_CURRENT_LIST_DIR}/src/sim_runtime.c"
    "${CMAKE_CURRENT_LIST_DIR}/src/sim_stubs.c"
)

if(UI_SIM_WIN32_BACKEND)
    list(APPEND SIM_SOURCES "${CMAKE_CURRENT_LIST_DIR}/src/main_win32.c")
else()
    list(APPEND SIM_SOURCES "${CMAKE_CURRENT_LIST_DIR}/src/main_sdl.c")
endif()

add_executable(ai_speaker_sim
    ${LVGL_SOURCES}
    ${UI_SOURCES}
    ${SIM_SOURCES}
)

# 注意顺序：模拟器自己的 lv_conf.h 必须在 LVGL 目录之前被找到
target_include_directories(ai_speaker_sim PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}"
    "${CMAKE_CURRENT_LIST_DIR}/include"
    "${UI_CUSTOM_DIR}"
    "${UI_LLM_DIR}"
    "${UI_CUSTOM_DIR}/../../../ota"
    "${LVGL_DIR}"
)

if(MSVC)
    target_compile_options(ai_speaker_sim PRIVATE /utf-8 /wd4996 /wd4244 /wd4018 /wd4101)
elseif(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(ai_speaker_sim PRIVATE -O2 -Wno-format-truncation)
endif()

if(UI_SIM_WIN32_BACKEND)
    target_link_libraries(ai_speaker_sim PRIVATE user32 gdi32)
else()
    find_package(SDL2 CONFIG QUIET)
    if(TARGET SDL2::SDL2)
        target_link_libraries(ai_speaker_sim PRIVATE SDL2::SDL2)
    elseif(TARGET SDL2::SDL2-static)
        target_link_libraries(ai_speaker_sim PRIVATE SDL2::SDL2-static)
    else()
        find_path(SDL2_INCLUDE_DIR NAMES SDL.h PATH_SUFFIXES SDL2)
        find_library(SDL2_LIBRARY NAMES SDL2 SDL2-2.0)
        if(SDL2_INCLUDE_DIR AND SDL2_LIBRARY)
            target_include_directories(ai_speaker_sim PRIVATE ${SDL2_INCLUDE_DIR})
            target_link_libraries(ai_speaker_sim PRIVATE ${SDL2_LIBRARY})
        else()
            find_package(PkgConfig QUIET)
            if(PkgConfig_FOUND)
                pkg_check_modules(SDL2 REQUIRED sdl2)
                target_include_directories(ai_speaker_sim PRIVATE ${SDL2_INCLUDE_DIRS})
                target_link_directories(ai_speaker_sim PRIVATE ${SDL2_LIBRARY_DIRS})
                target_link_libraries(ai_speaker_sim PRIVATE ${SDL2_LIBRARIES})
            else()
                message(FATAL_ERROR "未找到 SDL2：Windows 可默认使用 Win32 后端；Linux 请安装 libsdl2-dev")
            endif()
        endif()
    endif()
    if(NOT WIN32 AND NOT APPLE)
        target_link_libraries(ai_speaker_sim PRIVATE m)
    endif()
endif()
