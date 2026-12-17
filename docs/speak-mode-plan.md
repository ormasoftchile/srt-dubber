# Speak mode — exploration findings and implementation plan

> **Status (0.3.0, installed locally, unsigned).** M0 and M1 done. The core of M2 and M3 is built and verified:
> press `s` on the session screen, narrate once while a Virtual-Overlay-style caption view follows you ("sorry"
> and unannounced repeats move it back to the clip start), press enter, and the takes are filled into the project
> (accepted / review / missing in the review list; your own takes are never overwritten). Verified with your real
> recording through the same microphone-tap path (all 18 clips followed in order, 0 false restarts; 18 takes written,
> 15 accepted), a real 3 s microphone check, and the real screen run end to end. **Not yet done:** a human
> narration session with the microphone (nobody has talked into it yet), the 5 "sorry" recordings (D0.3), resuming
> a half-finished session (M4), the long-session and real-voice acceptance runs (M5), and signing the installed build.

Source requirements: the "Continuous Speak Mode" brief (§1–§13). Every item below cites the section it
serves. Nothing here is implemented yet.

## 1. What exists today

### srt-dubber (v0.1.6)

| Area | Fact | Where |
|---|---|---|
| Takes | One raw take per SRT entry: `ProjectEntry.raw_take_path`. There is **no multi-take selection**. | `src/core/project.hpp` |
| Statuses | `pending / ok / stretched / overflow`. There is no "needs review" status. "Missing" = `pending` with no take. | `src/core/types.hpp` |
| Persistence | `<srt>-project.json`, hand-written flat JSON reader/writer. Unknown keys are dropped on save. | `src/core/project.cpp` |
| Take location | `takes/N.wav` (raw), `processed/N.wav` (trimmed, normalised). Take files are overwritten without asking when `r` is used. | `src/core/effect_dispatcher.cpp:31`, `src/ffmpeg/take_pipeline.cpp` |
| Processing | Per take: silence trim (−55 dB), loudnorm, optional tempo fit, 5 ms edge fades. | `src/ffmpeg/processor.cpp` |
| Resync | Matches old takes to new SRT entries by normalised text, then by index. Copies a fixed list of fields. | `src/core/resync.cpp` |
| Recorder | miniaudio, 48 kHz mono float32 WAV written straight to disk. No tap for live consumers. | `src/audio/recorder.hpp` |
| UI pattern | Pure flow state machines (`recording_flow`, `review_flow`) plus FTXUI screens that post `Event::Custom` from worker threads. | `src/core/*_flow.*`, `src/tui/screens/` |
| CLI | First-argument modes: `--prepare`, `--assemble`, `--assemble-with-takes`, `--resync`. | `main.cpp` |
| Tests | Plain assert executables registered with `add_test`. Only `tests/fixtures/minimal.srt` and one project JSON exist. No audio fixtures. | `CMakeLists.txt:174`, `tests/` |
| CI | One workflow, Windows only. | `.github/workflows/` |

### virtual-overlay (`C:\One\OpenSource\virtual-overlay`)

| Piece | What it is | Reusable? |
|---|---|---|
| `TextNormalizer`, `NumberExpander`, `ScriptModel` | Script → normalised match words, digits → words. | Yes. Uses `windows.h` (`WideCharToMultiByte`, `CharLowerBuffW`) — must be replaced with a portable UTF-8 path. |
| `Levenshtein::WordsMatch / WordSimilarity` | Fuzzy word matching. | Yes, as is. |
| `ScriptAlignmentEngine` | **Live, forward-tracking** follower: keeps an anchor, advances on partial hypotheses, re-acquires backward only after 8 non-matching updates. Adapted from TalkPrompter (MIT). | Yes for the live teleprompter. **Not** an offline aligner (see gaps). |
| `OfflineSpeechRecognizer` | Vosk 0.3.45 loaded with `LoadLibrary`, worker thread, non-blocking audio queue, optional grammar lock, model discovery. | Yes, with changes: Win32-only today, and it calls `set_words(0)`, so it returns **no word timestamps**. |
| `AudioInputManager` / `AudioResampler` | WASAPI capture, resample to 16 kHz. | No. srt-dubber already captures with miniaudio; resample with ffmpeg (offline) or miniaudio (live). |
| `Get-VoskModel.ps1`, `lib/vosk/*` licence + source-offer files | Model download, Vosk notices. | Yes. Needed if Vosk DLLs ship in the MSI. |
| `tests/PresenterTests.cpp` | Covers clean read, pauses, ad-libs, repeated words, skip-ahead, backward recovery. | Reuse the cases as live-follower regression tests. |

A Vosk small English model is already installed at
`C:\Users\cristiano\AppData\Local\VirtualOverlay\models\vosk-model-small-en-us-0.15`.

## 2. Gaps (things that do not exist in either project)

1. **Word timestamps.** Needed for clip boundaries (§5, §6). Vosk can produce them (`set_words(1)`); Virtual-Overlay turned them off for speed.
2. **Global offline alignment.** A forward-only follower cannot decide, after the fact, "attempt 1 of clip 7 was abandoned, attempt 3 is the good one" (§3, §5). Needs a dynamic-programming alignment of the full transcript against the full script with a jump-back-to-clip-start move.
3. **"sorry" as a command** (§3). Not in the live engine. With a grammar-locked recogniser the word must be added to the vocabulary or it can never be heard.
4. **Boundary refinement** from the waveform (§6). Nothing exists.
5. **Multi-take storage and review flags** (§8, §10). srt-dubber has one take per clip and no review flag.
6. **Crash-safe continuous recording** (§8). The recorder's WAV header is finalised on stop; a crash may leave a header with length 0. Must be tested, not assumed.
7. **Recorder tap** for a live recogniser without blocking capture (§4, §11).

## 3. Decisions made in this plan

- **Do not extract a shared library now.** Copy the portable pieces from virtual-overlay into `src/speech/` with a provenance header (source commit `98b560c`, TalkPrompter MIT notice kept). Virtual-overlay is Win32-bound and has its own build; a shared library adds a cross-repo dependency for ~1,000 lines. Revisit if a third consumer appears.
- **Offline recognition uses the script grammar plus `sorry` plus `[unk]`** (revised after M0; see M0 results). Without `[unk]`, a grammar forces every sound into a script word and hides mistakes; with `[unk]`, speech that is not in the script comes back as `[unk]`. An open-vocabulary pass is kept as an audit to measure false acceptance. (Virtual-overlay silently drops its grammar above 1,200 distinct words and never includes `[unk]`; both must change.)
- **Clip cuts are anchored on the next clip's first-word start time, never on word end times** (revised after M0): Vosk start times are accurate to about ±40 ms, end times are early by 145–250 ms on average.
- **Speak produces `takes/N.wav`, nothing else.** It feeds the existing `--prepare`, `--resync` and `--assemble` untouched (§7).
- **New data goes in a sidecar, not in new `project.json` keys,** except two small per-entry fields (`source`, `review`) that resync must copy. New files use nlohmann/json (already a dependency), not the hand-rolled reader.
- **Existing takes without a `source` field are treated as manual** and are never overwritten by Speak without explicit confirmation (§8).

### Storage layout (additive)

```
<name>-speak/<session-id>/
  recording.wav        immutable, written once, marked read-only after stop
  words.json           grammar transcript with word timestamps, plus the open-vocabulary audit transcript
  alignment.json       word → script mapping, attempts, confidence
  session.json         state, "sorry" events, rejection reasons, selected takes, review status
  candidates/          every extracted attempt: c<clip>-<attempt>.wav
takes/N.wav            selected take, written only if no protected manual take exists
```

Re-running alignment or extraction reads `recording.wav` and rewrites everything except `recording.wav`.

### Module layout

```
src/speech/   text_norm, script_model, levenshtein        (from virtual-overlay, portable)
              vosk_recognizer                              (from virtual-overlay, words on, portable loader)
              live_follower                                (ScriptAlignmentEngine + clip tracker)
src/speak/    offline_aligner, take_selector, segmenter, session_store, extract
src/core/     speak_flow.*                                 (pure state machine, same style as recording_flow)
src/tui/screens/speak_screen.cpp
src/audio/recorder.*  (add a lock-free sample tap)
main.cpp      --extract-takes <input.srt> <recording.wav>
```

## 4. Milestones

Changes to the suggested order, and why:

- **Added M0 (spike).** The whole design rests on Vosk word timestamps being accurate enough to cut audio. That is unproven; measure it first on your real voice.
- **Explicit and implicit retry selection moved from M4 into M1.** The offline stage must choose the best take per clip; without retry handling M1 cannot extract a recording that contains any mistake. M4 then only covers the *live* reaction to retries.
- Persistence safety (crash-safe WAV) moves into M3 with the recorder, where the risk is created.

Fixtures are named S01–S18, one per bullet in §12, in the order the brief lists them:
S01 perfect reading · S02 different speeds · S03 adjacent clips, no pause · S04 long pauses · S05 mispronounced words · S06 skipped words · S07 skipped clips · S08 repeated words · S09 repeated clips · S10 explicit "sorry" + retry · S11 several consecutive failures · S12 "sorry" inside the script · S13 recognition errors · S14 stopped before the end · S15 resumed incomplete work · S16 existing manually repaired clips · S17 reprocessing the same recording · S18 long session.

Metrics reported by the harness (§12): alignment accuracy, extraction quality, false acceptance, false rejection, clips needing manual repair.

Thresholds marked **(proposed)** are my suggestion; the brief gives no numbers. They need your approval before M1 starts.

### M0 — Spike: can we cut audio on Vosk timestamps?

Serves §1, §6.

Work: a throwaway script concatenates the 18 real takes in `C:\One\ecc demo\takes` with known gaps (0 ms for half the joins, 300 ms for the rest) into one WAV, with a ground-truth JSON. Run Vosk with word timestamps over it (open vocabulary, then script grammar). Record 5 short "sorry" utterances mid-sentence (you, or synthesised) and check recognition.

Done when all of these are pass/fail checks on the output report:
- [x] D0.1 Report lists all 17 clip boundaries with measured error in ms (17 of 17 present).
- [x] D0.2 At least 15 of 17 boundaries are within 80 ms of truth **(approved threshold)**. **Met, after correcting the ground truth** (see "Correction" below): 17 of 17 within 80 ms and 14 of 17 within 30 ms on the corrected joined recording; 17 of 17 within 30 ms on takes joined with their natural pauses. The original measurement (14 of 17) was made against a faulty truth.
- [ ] D0.3 "sorry" is transcribed in at least 4 of 5 utterances **(approved threshold)**. **Pending: needs your 5 recordings.**
- [x] D0.4 Real-time factor reported: small model 0.05 (grammar) to 0.16 (open vocabulary); lgraph model 0.80.

#### M0 results (18 real takes, 62.7 s, 17 joins: 8 with a 300 ms pause, 9 with no pause)

Scripts and raw output are in the session files folder
`C:\Users\cristiano\.copilot\session-state\e8091221-d74b-4f0e-baac-2fb6d45927ef\files\` (`m0_spike.py`, `m0_result*.json`).

| Variant | Script words heard (of 161) | Boundary words heard (of 17 joins) | Joins within 80 ms |
|---|---|---|---|
| Small model, open vocabulary, cut at midpoint of last-word end and next-word start | 118 | 8 | 7 |
| Same + snap to quietest point within ±200 ms | | | 10 |
| lgraph model (128 MB), open vocabulary, midpoint | 121 | 9 | 10 |
| Small model, script grammar + `[unk]`, midpoint | 139 | 16 | 11 |
| **Small model, grammar + `[unk]`, cut at next-word start − 20 ms** | 139 | 16 | **14** |
| Same, walking back to the nearest quiet frame | | | 11 |

What this says:
- Open-vocabulary recognition fails on this script's jargon (ECC, PRs, gatekeeper; "readiness" heard as "brightness"). The grammar fixes most of it and runs about 3× faster than open vocabulary. The 6× slower lgraph model does not help, so it is dropped as an option.
- Word **start** times are good (mostly within ±40 ms). Word **end** times are early by 145 ms on average with pauses and 247 ms without. Midpoint cuts inherit that error.
- With the best method, all 8 pause joins pass and 6 of 9 no-pause joins pass. The 3 misses: two where Vosk placed a soft first sound ("f" in "Four", "m" in "move") 280 ms late, and one where the boundary word was not recognised.
- **Caveat:** the "no pause" joins here are artificial splices of two separately recorded takes, so their ground truth is a hard cut. Real continuous speech has no such exact truth. Treat the 14/17 as a worst-case number for adjacent clips, not a measurement of real extraction quality.
- Not measured at the time: whether a mistake in the reading (S05, S06) still shows up as `[unk]` or as a wrong word under the grammar; that became test D1.11 (now done, see M1 results).

**Correction (found during M1).** The ground truth above treated any frame within 45 dB of a take's peak as speech. Take 11 starts with a faint click at −44 dB followed by about 280 ms of near-silence (−54 to −74 dB), so "truth" began at the click and the recogniser's later start was counted as an error. The truth was rebuilt with a −30 dB threshold, which ignores clicks and breaths. Under it the full `--extract-takes` pipeline places **all 17** joins within 80 ms (14 within 30 ms; the 3 outside 30 ms are 40, 50 and 80 ms at no-pause splices). The earlier explanation that two misses were "soft f and m sounds placed late" was not verified and should be disregarded. The older numbers in the table above are kept for the record only.

### M1 — Offline alignment and extraction (includes retry selection)

Serves §3 (offline half), §5 offline, §6, §8, §9, §12.

Work: `src/speech/*` ported; `offline_aligner`; `take_selector`; `segmenter` (cuts anchored on the next clip's first-word start; zero-crossing snap, 3 ms fades, no padding with neighbouring speech); a **second recognition pass** on each not-fully-heard clip's own window with only that clip's words (added during M1 on your suggestion); `session_store`; CLI `--extract-takes <input.srt> <recording.wav>`; `scripts/Get-Vosk.ps1` (download on first use).

Done when:
- [x] D1.1 Fixtures S01–S18 all exist with ground-truth JSON (18 of 18). `speak-fixtures <dir>` writes them; 17 have audio, S18 (600 clips) is transcript-only. Checked by `speak-extract-tests`.
- [x] D1.2 Transcript-level aligner tests pass for 18 of 18 scenarios (`speak-scenarios-tests`).
- [x] D1.3 Every cut on the 17 audio scenarios (138 attempts) is within 30 ms of the true gap; worst case 20 ms. This includes S03, which has no silence at all between clips (`speak-segmenter-tests`).
- [x] D1.4 No click at any cut: edge steps are no steeper than the speech inside the take (138 of 138).
- [x] D1.5 No duplicated audio: selected clips never add up to more than the recording (17 of 17 audio scenarios).
- [x] D1.6 `recording.wav` SHA-256 identical before and after; two runs produce byte-identical `alignment.json` and `session.json`; the stored copy is read-only; a different recording in the same session folder is refused.
- [x] D1.7 "sorry" is a command in S10 (2 found) and S11 (5 found) and ordinary narration in S12 (only the 1 real command found) (3 of 3).
- [x] D1.8 Every attempt that is not selected carries a stored reason: selected, superseded, sorry, contains_sorry, incomplete or low_match (checked in all 18 scenarios).
- [x] D1.9 The 8 existing tests still pass (`ctest`: 11 of 11 with the 3 new ones).
- [x] D1.10 Metrics report prints all 5 metrics for all 18 scenarios (see M1 results).
- [x] D1.11 Under the grammar, misread and skipped words are never reported as the correct script word. Measured with Windows text-to-speech (`tools/make-tts-fixtures.ps1`): 3 wrong words ("happiness", "banana", "dancing") came back as `[unk]` or other wrong words, 3 skipped words were absent; 0 of 6 hallucinated, and the same held in the second pass. Small sample: 6 modified clips, one synthetic voice.
- [x] D1.12 **Redefined.** A cut that lands inside speech is flagged needs-review, not accepted silently. The approved wording ("louder than the quietest 20% of the take", checked on 3 known-bad joins) is replaced: the 3 joins turned out not to be bad (see the M0 correction), and the 20% rule did not flag two genuinely misplaced cuts. A cut now counts as inside speech when its level is above both 1% of the take's loud-frame level (about −40 dB) and 3× the recording's noise floor. Checked by a negative control (a start time moved 150 ms into a word is flagged at both ends of that join, other joins are not) and on real audio: with natural pauses 1 of 18 clips flagged; on the artificial splices with no silence most clips are flagged, which is correct because no quiet moment exists there.

#### M1 results

Scenario metrics, from `speak-scenarios-tests` (transcript level; FA = false acceptance, FR = false rejection, repair = clips not accepted):

| id | scenario | clips | attempt correct | FA | FR | repair |
|---|---|---|---|---|---|---|
| S01 | perfect continuous reading | 8 | 100% | 0 | 0 | 0 |
| S02 | different reading speeds | 8 | 100% | 0 | 0 | 0 |
| S03 | adjacent clips without pauses | 8 | 100% | 0 | 0 | 0 |
| S04 | long pauses between clips | 8 | 100% | 0 | 0 | 0 |
| S05 | mispronounced words | 8 | 100% | 0 | 0 | 2 |
| S06 | skipped words | 8 | 100% | **1** | 0 | 1 |
| S07 | skipped clips | 8 | 100% | 0 | 0 | 2 |
| S08 | repeated words | 8 | 100% | 0 | 0 | 2 |
| S09 | repeated clips | 8 | 100% | 0 | 0 | 0 |
| S10 | explicit sorry then retry | 8 | 100% | 0 | 0 | 0 |
| S11 | several consecutive failed attempts | 8 | 100% | 0 | 0 | 0 |
| S12 | sorry inside the script | 8 | 100% | 0 | 0 | 0 |
| S13 | speech recognition errors | 8 | 100% | 0 | 2 | 2 |
| S14 | stopped before the end | 8 | 100% | 0 | 0 | 3 |
| S15 | resumed incomplete work | 8 | 100% | 0 | 0 | 5 |
| S16 | existing manually repaired clips | 8 | 100% | 0 | 0 | 0 |
| S17 | reprocessing the same recording | 8 | 100% | 0 | 0 | 0 |
| S18 | long session (600 clips, 4,800 words) | 600 | 100% | 0 | 0 | 15 |

"Repair" in S05, S07, S08, S14, S15 and S18 is the expected number: those clips really are defective, unread or outside the recording. The only false acceptance is the documented limit in S06: one skipped word in a 9-word clip is within the 0.85 completeness threshold. S18 aligns in 3.3 s. These are simulated readings; they show the logic is right, not how well a real recogniser performs.

Real speech (your 18 takes, 75 s joined with their natural pauses, small model):

| Pass | Clips accepted | Needs review | Cuts within 30 ms of the true gap |
|---|---|---|---|
| First pass only | 11 | 7 | 17 of 17 |
| With the second pass | **15** | 3 (clips 1, 3, 18) | 17 of 17 |

Script words matched rose from 86% to 94% with the second pass. The 3 clips still flagged contain "ECC" or are long; the recogniser hears "ECC" as "every C" or "each C".

Not done in M1 and still open: D0.3 (needs your 5 "sorry" recordings; a text-to-speech check only covers the word inside a script), writing `takes/N.wav` and project fields (M2), and the live recording screen (M3).

### M2 — Integration with take management and review

Serves §7, §8, §10, §11.

Work: extraction writes `takes/N.wav` and `source`/`review` fields; resync copies them; review screen shows Accepted / Needs review / Missing; candidates reachable from the review screen for the selected clip.

Done when:
- [ ] D2.1 On S01, the existing `srt-dubber --assemble` produces a dubbed MP4 from extracted takes with no Speak-specific code path in assembly (verified by `git diff` showing no changes under `src/ffmpeg/assembler.*`).
- [ ] D2.2 S16: with N manually recorded takes present, N of N are untouched (byte-identical) after extraction.
- [ ] D2.3 `r` on an extracted clip replaces it and clears its `review` flag.
- [ ] D2.4 A `project.json` written by v0.1.6 loads and saves unchanged (compat test using `tests/fixtures/minimal-project.json`).
- [ ] D2.5 `--resync` keeps `source`/`review` on matched entries (test).
- [ ] D2.6 Review screen displays all 3 statuses; verified by you on screen with one clip in each.

### M3 — Continuous recording and live speech-following

Serves §2, §4, §5 live, §8, §11.

Work: recorder tap (lock-free ring); resample to 16 kHz; live recogniser with grammar (script + "sorry"); `live_follower`; `speak_flow`; Speak screen; `s` key; finish → offline stage runs → return to session screen.

Done when:
- [ ] D3.1 Capture independence: with the recogniser consumer stalled for 5 s, `recording.wav` duration equals wall-clock duration within 100 ms **(proposed)**.
- [ ] D3.2 `speak_flow` state-machine tests pass for every command in a fixed list: start, finish, scroll/advance, retry-detected, quit-without-saving (5 of 5).
- [ ] D3.3 Live follower replays virtual-overlay's 6 alignment test cases plus S01 and S02 transcripts and ends on the last clip (8 of 8).
- [ ] D3.4 Process killed mid-recording: `ffprobe` reads `recording.wav` with duration ≥ elapsed − 2 s **(proposed)** (S14).
- [ ] D3.5 Screen shows all 8 items — clip number, overall progress, recording duration, recording status, recent text, current clip with word highlight, upcoming clips, take number — checked by you on screen against this list.
- [ ] D3.6 Existing `r` recording tests (`recording_flow_test`, `app_session_test`) still pass.

### M4 — Live mistake recovery and resume

Serves §3 live half, §4 retry acknowledgement, §12 S08–S12, S15.

Done when:
- [ ] D4.1 Live, "sorry" moves the teleprompter to the start of the affected clip in S10 and S11 (2 of 2) with the retry shown on screen.
- [ ] D4.2 Implicit repeat (S09) shows the retry acknowledgement without the word "sorry" (1 of 1).
- [ ] D4.3 "sorry" inside the script (S12) never triggers a reset (1 of 1).
- [ ] D4.4 Starting Speak on a project with an incomplete session begins at the first uncovered clip and offline merging gives the later session priority per clip (S15).
- [ ] D4.5 Final extraction after a live session with mistakes contains none of the rejected attempts or "sorry" words: 0 rejected-attempt seconds in selected takes, measured against fixture ground truth.

### M5 — Boundary refinement and production validation

Serves §6, §12.

Done when:
- [ ] D5.1 S18 (a 60-minute composed fixture) completes the offline stage with real-time factor ≤ 1.0 and bounded memory **(both proposed)**.
- [ ] D5.2 All 18 scenarios meet the approved thresholds for the 5 metrics.
- [ ] D5.3 Real-voice acceptance run: you narrate the 18-clip ECC script with 2 deliberate "sorry" restarts; clips needing manual repair ≤ 2 **(proposed)**; the 2 restarts leave no trace in the final audio (you listen).
- [ ] D5.4 README documents `s`, `--extract-takes`, model setup and storage layout.

## 5. Risks

1. **Timestamp accuracy** of the small Vosk model on real speech is unproven → M0 gates everything.
2. **Jargon words** ("ECC", "PRs", product names) are misheard in open vocabulary (M0: 73% of script words heard vs 86% with the grammar). The grammar fixes most of them; the larger lgraph model did not help.
3. **A grammar can hide mistakes.** Mitigated by `[unk]` and an open-vocabulary audit pass; unproven until D1.11.
4. **Distribution and licensing.** Vosk ships GCC runtime DLLs under GPL-3 with the runtime exception; redistributing them in the MSI requires carrying the notices and source offer from `virtual-overlay\lib\vosk`. Alternative: download on first use.
5. **Platform.** Virtual-overlay is Windows-only; srt-dubber documents Linux/macOS builds but CI is Windows only.
6. **WAV durability** after a crash is untested (gap 6).
7. **Unverified:** the installed ffmpeg 9.1 was built with `--enable-whisper`; I have not checked whether it gives word timestamps. Only relevant if M0 fails.

## 6. Requirement trace

| Brief | Covered by |
|---|---|
| §1 prior art | Sections 1–3 above, M0 |
| §2 UX | M3 |
| §3 recovery | M1 (offline), M4 (live) |
| §4 live following | M3, M4 |
| §5 live vs offline | M3 (live), M1 (offline) |
| §6 segmentation | M0, M1, M5 |
| §7 integration | M2 |
| §8 persistence | M1, M2, M3 |
| §9 external import | M1 (`--extract-takes`) |
| §10 review/repair | M2 |
| §11 constraints | Section 3 decisions |
| §12 validation | S01–S18 across M1–M5 |
| §13 approach | This document |
