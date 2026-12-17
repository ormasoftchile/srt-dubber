# srt-dubber

Record your own voice-over for SRT-subtitled videos. One take per subtitle slot, automatic timing alignment and normalization, final mux into MP4.

## Requirements

| Dependency | Notes |
|---|---|
| CMake ≥ 3.20 | Build system |
| C++26 compiler | clang++ 17+, g++ 14+, or Visual Studio 2022 17.10+ |
| Git and `patch` | CMake downloads and patches FTXUI during configuration |
| ffmpeg + ffprobe | Runtime dependency; both must be on `PATH` |
| miniaudio.h | Place in `vendor/` (see [vendor/README.md](vendor/README.md)) |

The first CMake configure also needs internet access to download FTXUI and
nlohmann/json.

## Build on Linux

On Debian or Ubuntu:

```sh
sudo apt update
sudo apt install cmake g++ ffmpeg git curl patch
```

Then, from the repository root:

```sh
# 1. Download miniaudio (one-time)
curl -L https://raw.githubusercontent.com/mackron/miniaudio/0.11.21/miniaudio.h \
     -o vendor/miniaudio.h

# 2. Configure and build
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

The binary lands at `build/srt-dubber`.

## Build on macOS

Install Xcode Command Line Tools, CMake, and ffmpeg:

```sh
xcode-select --install
brew install cmake ffmpeg
```

Then run the same configure and build commands shown for Linux. macOS already
provides Git, curl, and `patch` with the Command Line Tools.

## Build on Windows

For a native build, install Visual Studio 2022 with the **Desktop development
with C++** workload, Git for Windows, and ffmpeg. Then run this from PowerShell:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\build-windows.ps1
```

The script locates Visual Studio's bundled CMake, enables Git's `patch` tool,
downloads miniaudio when needed, and builds `build/Release/srt-dubber.exe`.
Docker-based cross-compilation is also available; see
[Windows development](docs/windows-dev.md).

## Debug build

Debug builds enable AddressSanitizer and UndefinedBehaviorSanitizer on
non-MSVC compilers. Use a separate build directory so release and debug
artifacts do not get mixed:

```sh
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug
cmake --build build-debug --parallel
```

## Usage

```sh
# Record narration and assemble it into the source video
srt-dubber input.srt input.mp4

# Record without a video; assembly will require restarting with a video path
srt-dubber input.srt

# Select a non-default microphone
srt-dubber --list-devices
srt-dubber --device 2 input.srt input.mp4

# Customize countdown beat duration (default is 650ms per beat; 0 disables countdown)
srt-dubber --countdown-ms 500 input.srt input.mp4

# Preserve matching takes after updating subtitle text or timing
srt-dubber --resync updated.srt

# Process and measure every take without fitting the current SRT slots
srt-dubber --prepare input.srt

# Assemble an existing project after the final video timing is known
srt-dubber --assemble input.srt input.mp4

# Split one continuous recording into per-subtitle takes (see below)
srt-dubber --extract-takes input.srt recording.wav
```

The application opens an interactive session:

1. Press `r` to enter the recording screen. Each SRT entry is one narration
  slot; use `r` to record, `s` to stop, `n`/`b` to navigate, and `p` to play
  the current take.
2. Press `v` from the session screen to review or redo recorded takes.
3. Press `a` to assemble. Raw takes are trimmed, normalized, and sped up by at
  most 8% when needed to fit their SRT slots. If a take still overflows, the
  output timeline is extended with a held video frame and silent source audio.
  Assembly checks the video frame count and end time after inserting holds and
  after muxing, and reports FFmpeg warnings even if FFmpeg exits successfully.
4. Assembly places every take at its SRT start time and mixes the new
  voice-over with source audio, shifting later narration by any inserted holds
  and preserving video-item audio from Deckpilot. A limiter prevents clipping.
  Videos without audio continue to work.

The source video is not played inside the recording TUI.

### Narrate the whole script in one go (Speak)

Press `s` on the session screen. srt-dubber starts recording and shows your subtitles as a caption-style
teleprompter that follows what you say: the line you are reading stays on a fixed reading line, words you
have already said turn soft blue, and the next word to read is highlighted in cyan. The status line shows the
recording time, the current clip, the take number, overall progress and whether the recogniser is following you.

- Read naturally across subtitle boundaries. Your pace is never forced to match the SRT timestamps.
- Made a mistake? Say **"sorry"** and start the clip again. The teleprompter jumps back to the start of that
  clip and shows `↺`. If you simply start a clip over without saying anything, that is noticed too. The failed
  attempt and the word "sorry" are left out of the final take.
- Press `enter` (or `f`) when you are done. srt-dubber recognises the recording, cuts one take per subtitle
  and fills them into the project. When you reach the end of the script the screen says so. `q` asks for
  confirmation first, because leaving skips the processing; the recording is kept in `<name>-speak/pending/`.

After processing, the review list (`v`) shows each clip as **accepted**, **review** (check it) or **missing**.
If some clips already had a take you recorded earlier, srt-dubber asks whether to replace them (`enter`) or keep
them (`n`); replaced takes are never lost: the old take and the project file are copied to `takes/previous`.
Press `r` in the review list to re-record any single clip by hand. Then assemble (`a`) as usual.

Speak needs the Vosk runtime and a model once (see below). Without them the recording still works, but the
teleprompter cannot follow you and processing will tell you what is missing.

### Extract takes from one continuous recording

`--extract-takes` follows the script through a recording of the whole narration and cuts out one candidate take
per subtitle (this is what the `s` screen runs after you finish). You can read naturally across subtitle boundaries, repeat a passage, or say "sorry" and start the
passage again; the rejected attempt and the word "sorry" are left out of the extracted take. Recognition runs
locally with [Vosk](https://alphacephei.com/vosk) (Windows only for now). Add `--apply` to also fill the
takes into the project, as the `s` screen does.

One-time setup (downloads the Vosk runtime and a ~40 MB English model into `%LOCALAPPDATA%\srt-dubber`):

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Get-Vosk.ps1
```

Then:

```sh
srt-dubber --extract-takes narration.srt recording.wav
```

The recording must be a WAV file. Convert other formats with `ffmpeg -i in.m4a -c:a pcm_f32le recording.wav`.
Options: `--vosk-dir DIR` and `--model DIR` to use another Vosk install or model, `--audit` to also store an
open-vocabulary transcript, `--no-refine` to skip the second recognition pass, `--retranscribe` to ignore the
saved transcript.

The command recognises the speech twice. The first pass hears the whole recording against the whole script. Clips
whose words were all heard are left alone; every other clip is recognised again on its own part of the recording
against only its own words, which is more accurate. Each clip then ends up as:

| Status | Meaning |
|---|---|
| accepted | an attempt that reads the whole clip was found and its cuts fall in quiet audio |
| needs review | the best attempt has unrecognised or extra words, or a cut lands inside speech. The review list (`v`) says why; press `p` to listen and `o` to mark it ok |
| missing | the clip was not read, or every attempt was rejected |

Known limit: a single skipped or misread word in a long clip can still be accepted, because it is within normal
recognition noise.

Everything is stored beside the SRT in `<name>-speak/<recording hash>/`:

```
recording.wav     the original recording, copied once and kept read-only
words.json        recognised words with timestamps (and the first-pass transcript)
alignment.json    attempts per clip and the detected "sorry" commands
session.json      per-clip status, per-attempt verdict and reason, cut times
candidates/       one WAV per attempt: c<subtitle index>-<n>.wav
```

Running the command again on the same recording reuses the saved transcript and produces identical results.

### Deckpilot handoff

Deckpilot Auto-Record owns a narration-first handoff. It runs these stages
automatically; the only interactive step is recording and reviewing each take:

```sh
srt-dubber narration.srt
srt-dubber --prepare narration.srt
# Deckpilot captures the presentation using the measured take durations,
# then replaces the provisional SRT timestamps with the capture timestamps.
srt-dubber --resync narration.srt
srt-dubber --assemble narration.srt presentation.mp4
```

`--prepare` trims and normalizes the takes without tempo-fitting them to the
provisional cue slots. Their processed durations therefore remain authoritative
for presentation pacing. `--resync` preserves matching takes after Deckpilot
writes the final timing, and `--assemble` produces `output/narration-dubbed.mp4`.

For deterministic automation, pre-recorded takes named by SRT index can be
imported and assembled without opening the TUI:

```sh
srt-dubber --assemble-with-takes session-ID.srt session-ID.mp4 fixture-takes/
```

This command is intended for tests and scripted workflows. Normal narration
still uses the interactive microphone-recording flow.

Remote microphone quality is controlled by the remote desktop client and the
local input device. If redirected audio is narrowband, record PCM WAV takes on
the local computer, name them `1.wav`, `2.wav`, and so on by subtitle index,
then copy the directory to the remote computer and use `--assemble-with-takes`.
This avoids remote microphone compression.

### Recording quality

Microphone capture uses 48 kHz mono 32-bit floating-point WAV on the raw take
path. Playback and processed takes use 48 kHz audio, and final MP4 audio is
encoded as 256 kbps AAC. A few remote-desktop and Bluetooth drivers may still
limit or resample the input signal; in that case, selecting the microphone
directly or recording locally produces the closest quality to the source device.

## Output layout

Files are created beside the input SRT:

```
input-project.json   recording state and take metadata
takes/               raw recordings (N.wav per subtitle)
processed/           trimmed/normalized takes; standard assembly may slot-fit them
output/
  voiceover.wav      assembled narration track
  <name>-dubbed.mp4  source video with the voice-over audio
```

## Project state

`<srt-name>-project.json` tracks recording status per subtitle slot and is
written beside the input SRT. It is `.gitignore`d — do not commit it.

## Architecture

```
src/
  srt/          SRT parser
  core/         Project state (types, load/save)
  audio/        miniaudio recorder & player
  ffmpeg/       ffmpeg/ffprobe wrappers (processor, assembler)
  speech/       text normalisation and Vosk recognition (adapted from Virtual Overlay)
  speak/        alignment, take selection, cutting and persistence for --extract-takes
  tui/          FTXUI screens (session, recording, review, assemble)
main.cpp        Thin CLI dispatcher
vendor/
  miniaudio.h   Single-header audio library (not in git)
```

Dependencies fetched automatically by CMake FetchContent:
- [FTXUI](https://github.com/ArthurSonzogni/FTXUI) — TUI framework (pinned commit)
- [nlohmann/json v3.11.3](https://github.com/nlohmann/json) — project.json serialization

Speech recognition (`--extract-takes`) loads the [Vosk](https://alphacephei.com/vosk) runtime (Apache-2.0) at run
time; it is not bundled and is installed by `scripts/Get-Vosk.ps1`. Parts of `src/speech/` are adapted from
Virtual Overlay, which adapted them from [TalkPrompter](https://github.com/Sven-Bo/talkprompter)
(MIT, Copyright (c) 2026 Sven Bosau, Bosau Digital LLC); the notice is kept in the file headers.
