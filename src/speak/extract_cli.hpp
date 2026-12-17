#pragma once

namespace speak {

// srt-dubber --extract-takes <input.srt> <recording.wav> [--vosk-dir DIR] [--model DIR] [--audit] [--retranscribe]
int run_extract_takes(int argc, char* argv[]);

} // namespace speak
