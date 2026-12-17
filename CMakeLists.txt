cmake_minimum_required(VERSION 3.20)
project(srt-dubber VERSION 0.3.3 LANGUAGES CXX)

# Install git hooks so secret scanning runs before every commit.
# Safe to run repeatedly; skipped in CI (no .git dir).
if(EXISTS "${CMAKE_SOURCE_DIR}/.git")
  execute_process(
    COMMAND git config core.hooksPath .githooks
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
  )
  message(STATUS "Git hooks configured (core.hooksPath = .githooks)")
endif()

if(MSVC)
  set(CMAKE_CXX26_STANDARD_COMPILE_OPTION "/std:c++latest")
  set(CMAKE_CXX26_EXTENSION_COMPILE_OPTION "/std:c++latest")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  set(CMAKE_CXX26_STANDARD_COMPILE_OPTION "-std=c++26")
  set(CMAKE_CXX26_EXTENSION_COMPILE_OPTION "-std=gnu++26")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  set(CMAKE_CXX26_STANDARD_COMPILE_OPTION "-std=c++26")
  set(CMAKE_CXX26_EXTENSION_COMPILE_OPTION "-std=gnu++26")
endif()

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Debug: sanitizers
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
  if(NOT MSVC)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
  endif()
endif()

# Warnings
if(MSVC)
  add_compile_options(/W4)
else()
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

# Windows-specific compile flags (UTF-8, NOMINMAX, etc.)
include(cmake/windows-flags.cmake)

# FTXUI
include(FetchContent)
FetchContent_Declare(ftxui
  GIT_REPOSITORY https://github.com/ArthurSonzogni/FTXUI
  GIT_TAG        03224dcaf7f9a059dbb13cd2977d3d06729107ed
)
set(FTXUI_BUILD_DOCS    OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(ftxui)

# Apply a minimal patch to FTXUI that adds ForceFullClearOnNextDraw().
# This is needed to prevent stray-character artifacts (e.g. a brief 'e' flash)
# on terminals like iTerm2 that briefly render intermediate cursor positions
# during the ResetPosition cursor-up sequence between frames.
# The sentinel file ensures the patch is only applied once per source tree.
FetchContent_GetProperties(ftxui SOURCE_DIR ftxui_SOURCE_DIR)
set(_ftxui_patch_sentinel "${ftxui_SOURCE_DIR}/.srt_dubber_patched")
if(NOT EXISTS "${_ftxui_patch_sentinel}")
  execute_process(
    COMMAND patch -p1 --forward --batch
            -i "${CMAKE_CURRENT_SOURCE_DIR}/patches/ftxui-force-clear.patch"
    WORKING_DIRECTORY "${ftxui_SOURCE_DIR}"
    RESULT_VARIABLE _patch_result
    OUTPUT_VARIABLE _patch_output
    ERROR_VARIABLE  _patch_error
  )
  if(_patch_result EQUAL 0)
    file(TOUCH "${_ftxui_patch_sentinel}")
    message(STATUS "Applied FTXUI patch: ForceFullClearOnNextDraw()")
  else()
    message(WARNING
      "FTXUI patch failed (may already be applied or source changed).\n"
      "${_patch_output}${_patch_error}")
  endif()
endif()

# nlohmann/json
FetchContent_Declare(json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
  URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d
)
set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(json)

# miniaudio (single-header audio library, gitignored)
set(_miniaudio_header "${CMAKE_SOURCE_DIR}/vendor/miniaudio.h")
if(NOT EXISTS "${_miniaudio_header}")
  message(STATUS "vendor/miniaudio.h not found; downloading miniaudio 0.11.21...")
  file(DOWNLOAD
    "https://raw.githubusercontent.com/mackron/miniaudio/0.11.21/miniaudio.h"
    "${_miniaudio_header}"
    STATUS _miniaudio_status
    SHOW_PROGRESS
  )
  list(GET _miniaudio_status 0 _miniaudio_code)
  if(NOT _miniaudio_code EQUAL 0)
    file(REMOVE "${_miniaudio_header}")
    message(FATAL_ERROR
      "Failed to download miniaudio.h. Please download it manually:\n"
      "  curl -L https://raw.githubusercontent.com/mackron/miniaudio/0.11.21/miniaudio.h -o vendor/miniaudio.h"
    )
  endif()
endif()

# Core-only library (no TUI, no audio) for harness and tests
add_library(srt_dubber_core STATIC
  src/core/recording_flow.cpp
  src/core/assemble_flow.cpp
  src/core/review_flow.cpp
  src/core/project.cpp
  src/core/resync.cpp
  src/core/app_session.cpp
  src/srt/parser.cpp
  src/srt/writer.cpp
  src/align/text_normalize.cpp
  src/align/aligner.cpp
  src/align/anchors.cpp
  src/align/language.cpp
  src/align/yaml_lite.cpp
  src/align/manifest.cpp
)
target_include_directories(srt_dubber_core PUBLIC
  ${CMAKE_SOURCE_DIR}/src
  ${CMAKE_SOURCE_DIR}/vendor
)
target_link_libraries(srt_dubber_core PUBLIC nlohmann_json::nlohmann_json)

add_subdirectory(src)

# Vosk speech recognition runtime (used by --align). Fetched per platform and
# copied next to the binaries; the library is loaded dynamically at run time,
# so the tool still starts (and explains what is missing) without it.
if(WIN32)
  set(_vosk_lib_name libvosk.dll)
  set(_vosk_zip_dir "")
  set(_vosk_extra_libs libgcc_s_seh-1.dll libstdc++-6.dll libwinpthread-1.dll)
  FetchContent_Declare(vosk_runtime
    URL https://github.com/alphacep/vosk-api/releases/download/v0.3.45/vosk-win64-0.3.45.zip
    URL_HASH SHA256=f1dcc9cca460630f81ea8f71794f69c80bed6556d2a4e6237b5785e1d2dff34b
  )
elseif(APPLE)
  set(_vosk_lib_name libvosk.dylib)
  set(_vosk_zip_dir vosk-osx-0.3.42)
  set(_vosk_extra_libs "")
  FetchContent_Declare(vosk_runtime
    URL https://github.com/alphacep/vosk-api/releases/download/v0.3.42/vosk-osx-0.3.42.zip
    URL_HASH SHA256=65395f196c9d0583d79949142b25560acaf9c295f36284e18433097f3adb0ea1
  )
else()
  set(_vosk_lib_name libvosk.so)
  set(_vosk_zip_dir vosk-linux-x86_64-0.3.45)
  set(_vosk_extra_libs "")
  FetchContent_Declare(vosk_runtime
    URL https://github.com/alphacep/vosk-api/releases/download/v0.3.45/vosk-linux-x86_64-0.3.45.zip
    URL_HASH SHA256=bbdc8ed85c43979f6443142889770ea95cbfbc56cffb5c5dcd73afa875c5fbb2
  )
endif()
FetchContent_MakeAvailable(vosk_runtime)

set(_vosk_runtime_files "${vosk_runtime_SOURCE_DIR}/${_vosk_zip_dir}/${_vosk_lib_name}")
foreach(_extra IN LISTS _vosk_extra_libs)
  list(APPEND _vosk_runtime_files "${vosk_runtime_SOURCE_DIR}/${_extra}")
endforeach()

add_custom_target(vosk-runtime
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
          ${_vosk_runtime_files} "$<TARGET_FILE_DIR:srt-dubber>"
  COMMENT "Staging Vosk runtime next to srt-dubber"
)

add_executable(srt-dubber main.cpp)
add_dependencies(srt-dubber vosk-runtime)
target_link_libraries(srt-dubber PRIVATE srt_dubber_lib)
target_include_directories(srt-dubber PRIVATE
  ${CMAKE_SOURCE_DIR}/src
  ${CMAKE_SOURCE_DIR}/vendor
)

enable_testing()

# Turn-based harness
add_executable(recording-harness tools/recording_harness.cpp)
target_link_libraries(recording-harness PRIVATE srt_dubber_core)
target_include_directories(recording-harness PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/vendor)

# Recording flow tests
add_executable(recording-flow-tests tests/recording_flow_test.cpp)
target_link_libraries(recording-flow-tests PRIVATE srt_dubber_core)
target_include_directories(recording-flow-tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME recording-flow-tests COMMAND recording-flow-tests)

# Recording render state tests
add_executable(recording-render-state-tests tests/recording_render_state_test.cpp)
target_link_libraries(recording-render-state-tests PRIVATE srt_dubber_core)
target_include_directories(recording-render-state-tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME recording-render-state-tests COMMAND recording-render-state-tests)

# Effect dispatcher integration tests (fakes in tests/audio/ replace real audio headers)
add_executable(effect-dispatcher-tests
  tests/effect_dispatcher_test.cpp
  src/core/effect_dispatcher.cpp
)
target_link_libraries(effect-dispatcher-tests PRIVATE srt_dubber_core)
target_include_directories(effect-dispatcher-tests PRIVATE
  ${CMAKE_SOURCE_DIR}/tests   # stubs (tests/audio/) shadow src/audio/
  ${CMAKE_SOURCE_DIR}/src
)
add_test(NAME effect-dispatcher-tests COMMAND effect-dispatcher-tests)

# Assemble flow tests
add_executable(assemble-flow-tests tests/assemble_flow_test.cpp)
target_link_libraries(assemble-flow-tests PRIVATE srt_dubber_core)
target_include_directories(assemble-flow-tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME assemble-flow-tests COMMAND assemble-flow-tests)

# Take processing and mux command tests
add_executable(take-pipeline-tests tests/take_pipeline_test.cpp)
target_link_libraries(take-pipeline-tests PRIVATE srt_dubber_lib)
target_include_directories(take-pipeline-tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME take-pipeline-tests COMMAND take-pipeline-tests)

# Review flow tests
add_executable(review-flow-tests tests/review_flow_test.cpp)
target_link_libraries(review-flow-tests PRIVATE srt_dubber_core)
target_include_directories(review-flow-tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME review-flow-tests COMMAND review-flow-tests)

# Alignment tests (text normalization, forced alignment, SRT writer, anchors)
add_executable(align-tests tests/align_test.cpp)
target_link_libraries(align-tests PRIVATE srt_dubber_core)
target_include_directories(align-tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME align-tests COMMAND align-tests)

# Cue manifest tests (YAML subset, markdown/deck/srt source extraction)
add_executable(manifest-tests tests/manifest_test.cpp)
target_link_libraries(manifest-tests PRIVATE srt_dubber_core)
target_include_directories(manifest-tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME manifest-tests COMMAND manifest-tests)

# AppSession router state machine tests
add_executable(app-session-tests tests/app_session_test.cpp)
target_link_libraries(app-session-tests PRIVATE srt_dubber_core)
target_include_directories(app-session-tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME app-session-tests COMMAND app-session-tests)

# Speak: alignment and take selection over the 18 validation scenarios
add_executable(speak-scenarios-tests tests/speak_scenarios_test.cpp)
target_link_libraries(speak-scenarios-tests PRIVATE srt_dubber_lib)
target_include_directories(speak-scenarios-tests PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/tests)
add_test(NAME speak-scenarios-tests COMMAND speak-scenarios-tests)

# Speak: cut points and clip extraction on rendered audio
add_executable(speak-segmenter-tests tests/speak_segmenter_test.cpp)
target_link_libraries(speak-segmenter-tests PRIVATE srt_dubber_lib)
target_include_directories(speak-segmenter-tests PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/tests)
add_test(NAME speak-segmenter-tests COMMAND speak-segmenter-tests)

# Speak: extraction pipeline, fixtures and persistence
add_executable(speak-extract-tests tests/speak_extract_test.cpp)
target_link_libraries(speak-extract-tests PRIVATE srt_dubber_lib)
target_include_directories(speak-extract-tests PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/tests)
add_test(NAME speak-extract-tests COMMAND speak-extract-tests)

# Speak: live position tracking
add_executable(speak-live-tests tests/speak_live_test.cpp)
target_link_libraries(speak-live-tests PRIVATE srt_dubber_lib)
target_include_directories(speak-live-tests PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/tests)
target_compile_definitions(speak-live-tests PRIVATE SPEAK_FIXTURES_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures")
add_test(NAME speak-live-tests COMMAND speak-live-tests)

# Prints the Speak caption view at chosen reading positions (manual verification)
add_executable(speak-screen-preview tools/speak_screen_preview.cpp)
target_link_libraries(speak-screen-preview PRIVATE srt_dubber_lib)
target_include_directories(speak-screen-preview PRIVATE ${CMAKE_SOURCE_DIR}/src)

# Feeds a WAV through the live engine like the microphone would (manual verification)
add_executable(speak-live-harness tools/speak_live_harness.cpp)
target_link_libraries(speak-live-harness PRIVATE srt_dubber_lib)
target_include_directories(speak-live-harness PRIVATE ${CMAKE_SOURCE_DIR}/src)

# Writes the S01..S18 scenario fixtures (audio, truth and transcript) for manual runs
add_executable(speak-fixtures tools/speak_fixtures.cpp)
target_link_libraries(speak-fixtures PRIVATE srt_dubber_lib)
target_include_directories(speak-fixtures PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/tests)

# Multi-screen app harness (nav + all screen machines, no audio/TUI)
add_executable(app-harness tools/app_harness.cpp)
target_link_libraries(app-harness PRIVATE srt_dubber_core nlohmann_json::nlohmann_json)
target_include_directories(app-harness PRIVATE ${CMAKE_SOURCE_DIR}/src)

# Integration test: app-harness shell script
configure_file(
  ${CMAKE_SOURCE_DIR}/tests/app_harness_test.sh
  ${CMAKE_BINARY_DIR}/app_harness_test.sh
  @ONLY
  NEWLINE_STYLE UNIX
)
if(WIN32)
  add_test(
    NAME app-harness-integration
    COMMAND bash app_harness_test.sh ./$<CONFIG>/app-harness.exe
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
  )
else()
  add_test(
    NAME app-harness-integration
    COMMAND bash app_harness_test.sh $<TARGET_FILE:app-harness>
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
  )
endif()
