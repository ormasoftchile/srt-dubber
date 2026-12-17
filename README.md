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
  speech/       text normalisation and Vosk recognition (adapted from Virtual Overlay)
  speak/        alignment, take selection, cutting and persistence for --extract-takes
  tui/          FTXUI screens (session, recording, review, assemble)
main.cpp        Thin CLI dispatcher
vendor/
  miniaudio.h   Single-header audio library (not in git)
  vosk/         Vosk C API header and license texts (runtime fetched by CMake)
```

Dependencies fetched automatically by CMake FetchContent:
- [FTXUI](https://github.com/ArthurSonzogni/FTXUI) — TUI framework (pinned commit)
- [nlohmann/json v3.11.3](https://github.com/nlohmann/json) — project.json serialization

Speech recognition (`--extract-takes`) loads the [Vosk](https://alphacephei.com/vosk) runtime (Apache-2.0) at run
time; it is not bundled and is installed by `scripts/Get-Vosk.ps1`. Parts of `src/speech/` are adapted from
Virtual Overlay, which adapted them from [TalkPrompter](https://github.com/Sven-Bo/talkprompter)
(MIT, Copyright (c) 2026 Sven Bosau, Bosau Digital LLC); the notice is kept in the file headers.
