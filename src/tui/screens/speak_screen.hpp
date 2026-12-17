#pragma once

#include "core/project.hpp"
#include "audio/recorder.hpp"
#include "tui/screen_action.hpp"
#include "tui/navigate.hpp"

#include "ftxui/component/component_base.hpp"
#include "ftxui/component/screen_interactive.hpp"

namespace tui {

/// Screen 5 — narrate the whole script in one continuous recording.
///
/// The script is shown as a speech-following teleprompter (words highlight as they are
/// spoken, the view scrolls with the reading position, saying "sorry" restarts the clip
/// being read). Keys: [enter/f] finish and process  [q] leave (the recording is kept).
/// Finishing cuts the recording into one take per subtitle and fills the project.
ftxui::Component make_speak_component(
    core::Project& project,
    AudioRecorder& recorder,
    ftxui::ScreenInteractive& screen,
    NavigateFunc navigate);

} // namespace tui
