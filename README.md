# srt-dubber

Record your own voice-over for SRT-subtitled videos. One take per subtitle slot, automatic timing alignment and normalization, final mux into MP4.

## Requirements

| Dependency | Notes |
|---|---|
| CMake ≥ 3.20 | Build system |
| C++26 compiler | clang++ 17+, g++ 14+, or Visual Studio 2022 17.10+ |
| Git and `patch` | CMake downloads and patches FTXUI during configuration |
| ffmpeg + ffprobe | Runtime dependency; both must be on `PATH` |
| Vosk model | For `--align` only; downloaded automatically on first use (or `scripts/Get-VoskModel.ps1`) |
| miniaudio.h | Place in `vendor/` (see [vendor/README.md](vendor/README.md)) |

The first CMake configure also needs internet access to download FTXUI,
nlohmann/json, and the Vosk runtime (for `--align`).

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

# Time the cues of a script against a video's audio (see below)
srt-dubber --align script.srt episode.mp4

# ...or assemble the cue script from an episode's materials first
srt-dubber --consolidate cue-manifest.yaml

# Process and measure every take without fitting the current SRT slots
srt-dubber --prepare input.srt

# Assemble an existing project after the final video timing is known
srt-dubber --assemble input.srt input.mp4
```

The application opens an interactive session:

1. Press `r` to enter the recording screen. Each SRT entry is one narration
  slot; use `r` to record, `s` to stop, `n`/`b` to navigate, and `p` to play
  the current take.
2. Press `v` from the session screen to review or redo recorded takes.
3. Press `a` to assemble. Raw takes are trimmed, normalized, and sped up by at
  most 8% when needed to fit their SRT slots. If a take still overflows, the
  output timeline is extended with a held video frame and silent source audio.
4. Assembly places every take at its SRT start time and mixes the new
  voice-over with source audio, shifting later narration by any inserted holds
  and preserving video-item audio from Deckpilot. A limiter prevents clipping.
  Videos without audio continue to work.

The source video is not played inside the recording TUI.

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

### Timing subtitles from a recording (`--align`)

`--align` answers a different question: the cue texts are already known, but
the video's timeline is not. Feed it a video (or audio file) plus the cue
texts in spoken order — input times are ignored — and it generates a timed
SRT from the audio itself:

```sh
# cue-manifest.yaml lists the cue sources in edit order (see below)
srt-dubber --align cue-manifest.yaml episode.mp4

# a plain SRT with the cue texts works too (times don't matter)
srt-dubber --align script.srt episode.mp4

# pin known cue timings (e.g. demo cues assembled from recorded takes)
srt-dubber --align script.srt episode.mp4 --anchors known-timings.srt

# explicit output path and speech model
srt-dubber --align script.srt episode.mp4 --output final.srt --model path/to/vosk-model
```

How it works: ffmpeg extracts mono 16 kHz audio, [Vosk](https://alphacephei.com/vosk)
transcribes it with word timestamps (a ~40 MB English model runs fine on CPU),
and a global forced alignment maps the known cue texts onto the recognized
words. Ad-libs, skipped words, and recognition slips are tolerated; cues with
no matching speech are interpolated between their neighbours and reported as
warnings — a run of unmatched cues usually means that material was cut from
the edit or the order drifted. Cue texts are preserved verbatim — only the
times change.

The output defaults to `<input>-timed.srt`. With `--anchors` (or `anchors:
true` manifest sources), cues whose normalized text matches an anchor reuse
the anchor's times exactly (useful when part of the video already has known
timings, such as Deckpilot recordings timed from take durations), and large
differences between measured and anchored times are reported as drift
warnings.

### Cue manifests

A cue manifest assembles the cue script from the materials an episode is
already written in, so it never has to be hand-consolidated into one SRT.
Sources are listed in final edit order:

```yaml
# cue-manifest.yaml
language: english               # speech language; default is english
sources:
  - path: whiteboard-1.md
    section: Spoken track        # only this markdown section
  - path: prompter-1.md          # each paragraph is one cue
  - path: demo-1.deck.yaml       # DeckPilot sidecar cues, in order
  - path: clip-subs.srt
    anchors: true                # also import its times as anchors
  - text: "A handwritten bridging cue."
```

Supported source kinds: Markdown (paragraphs; headings skipped; `section:`
filters to a `## <section>` block), DeckPilot sidecars (`items[].cues[]`),
SRT (cue texts, optionally `anchors: true`), and inline `text:` cues. Paths
are relative to the manifest; each source sets exactly one of `path:` or
`text:`. The editorial repo's `episode-srt` skill
(`.github/skills/episode-srt/`) authors these manifests from an episode's
`script.md` segment map.

`language` selects the speech model (names or codes work: `english`/`en`,
`spanish`/`es`, `german`, `french`, `italian`, `portuguese`, `russian`,
`turkish`, `ukrainian`, `dutch`, `chinese`, `japanese`, `hindi`, `persian`).
When the language's model is not installed yet, `--align` downloads it
one-time from [alphacephei.com/vosk/models](https://alphacephei.com/vosk/models)
into `%LOCALAPPDATA%\srt-dubber\models` (`~/.local/share/srt-dubber/models`
elsewhere). `--language` on the command line overrides the manifest, and
`--model <dir>` always wins over both (no auto-download).

Preview the assembled cue list (placeholder times, reviewable and
hand-editable) before aligning:

```sh
srt-dubber --consolidate cue-manifest.yaml
```

The speech model is searched in `--model`, `VOSK_MODEL_PATH`,
`%LOCALAPPDATA%\srt-dubber\models`, `%LOCALAPPDATA%\VirtualOverlay\models`
(the virtual-overlay prompter's models work as-is), `./models`, and next to
the executable. Missing models are downloaded automatically as described
above; `scripts/Get-VoskModel.ps1` remains available for manual installs.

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
  srt/          SRT parser and writer
  core/         Project state (types, load/save)
  align/        Forced alignment (text normalization, cue timing, manifests, Vosk ASR)
  audio/        miniaudio recorder & player
  ffmpeg/       ffmpeg/ffprobe wrappers (processor, assembler)
  tui/          FTXUI screens (session, recording, review, assemble)
main.cpp        Thin CLI dispatcher
vendor/
  miniaudio.h   Single-header audio library (not in git)
  vosk/         Vosk C API header and license texts (runtime fetched by CMake)
```

Dependencies fetched automatically by CMake FetchContent:
- [FTXUI](https://github.com/ArthurSonzogni/FTXUI) — TUI framework (pinned commit)
- [nlohmann/json v3.11.3](https://github.com/nlohmann/json) — project.json serialization
- [Vosk](https://github.com/alphacep/vosk-api) — speech recognition runtime for `--align`
