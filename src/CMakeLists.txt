add_library(srt_dubber_lib STATIC
  speech/text.cpp
  speech/vosk.cpp
  speak/aligner.cpp
  speak/selector.cpp
  speak/segmenter.cpp
  speak/wav_io.cpp
  speak/extract.cpp
  speak/refine.cpp
  speak/live_follower.cpp
  speak/live_engine.cpp
  speak/pipeline.cpp
  speak/apply.cpp
  speak/extract_cli.cpp
  srt/parser.cpp
  srt/writer.cpp
  core/project.cpp
  core/resync.cpp
  core/recording_flow.cpp
  core/assemble_flow.cpp
  core/effect_dispatcher.cpp
  core/review_flow.cpp
  core/review_effect_dispatcher.cpp
  core/app_session.cpp
  align/text_normalize.cpp
  align/aligner.cpp
  align/anchors.cpp
  align/language.cpp
  align/yaml_lite.cpp
  align/manifest.cpp
  align/vosk_asr.cpp
  align/align_flow.cpp
  audio/recorder.cpp
  audio/player.cpp
  ffmpeg/processor.cpp
  ffmpeg/take_pipeline.cpp
  ffmpeg/assembler.cpp
  tui/app.cpp
  tui/screens/session_screen.cpp
  tui/screens/recording_screen.cpp
  tui/screens/review_screen.cpp
  tui/screens/assemble_screen.cpp
  tui/screens/speak_screen.cpp
  tui/teleprompter.cpp
)

target_link_libraries(srt_dubber_lib PUBLIC
  ftxui::screen
  ftxui::dom
  ftxui::component
  nlohmann_json::nlohmann_json
)

target_compile_definitions(srt_dubber_lib PUBLIC
  SRT_DUBBER_VERSION="${PROJECT_VERSION}"
)

target_include_directories(srt_dubber_lib PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/vendor
)

# Platform audio backends
if(APPLE)
  target_link_libraries(srt_dubber_lib PUBLIC
    "-framework CoreAudio"
    "-framework AudioToolbox"
    "-framework CoreFoundation"
  )
elseif(WIN32)
  target_link_libraries(srt_dubber_lib PUBLIC winmm ole32)
elseif(UNIX)
  target_link_libraries(srt_dubber_lib PUBLIC pthread dl m)
endif()
