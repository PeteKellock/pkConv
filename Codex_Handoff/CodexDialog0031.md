# Codex Dialogue 0031

**Date:** 2026-12-24 SGT.

## User prompt

> In pkConv, when a Max patch opens and a saved kernel file is missing, leave that stage empty and show `Missing kernel: <full path and filename>` in its waveform panel. Wrap the path if needed. Keep the message visible even if the editor opens after the restore finishes. Show the error independently for each stage.
>
> Keep the saved path so reopening the patch can retry it. Clear the message when the stage is explicitly cleared or a valid replacement finishes loading. Make no other changes.
>
> Build the local arm64 Release VST3 and report its timestamp. Skip tests and host verification. I’ll verify it in Max. Leave the change uncommitted.

## Dialogue and tool record

**Assistant progress:** Inspected existing restore error flow and waveform editor. Added independent stored per-stage load errors and had each waveform query/display its stage’s error. Empty stages draw the full error using JUCE fitted text with wrapping; error is queried during stage display update so it remains visible if the editor opens after restoration. Errors clear when a non-missing clear or successful replacement payload updates the snapshot. Missing restore retains the existing saved path. Per-stage request-version check prevents a stale restore from publishing the error after a newer request.

**Files changed for this request:** `PluginProcessor.cpp`, `PluginProcessor.h`, `PluginEditor.cpp`, `PluginEditor.h`. Existing changes in the worktree were preserved. No tests or Max host verification were run, per request.

**Build command:** `cmake --build build/arm64-release --target pkConv_VST3 --parallel 4` — succeeded (`[100%] Built target pkConv_VST3`).

**Checks:** Generated header and executable both contain `2026-12-24 18:12:32`; `lipo -archs` reports `arm64`; `git diff --check` passed. Worktree remains uncommitted.

## Exact final response

Added a persistent missing-kernel message to each waveform panel. The stage stays empty, its full saved path is retained for retry, and the error clears after explicit clear or successful replacement. The stage messages are independent and wrap within the panel.

- **Build:** [pkConv.vst3](</Volumes/PRIMARY/PRIMARY My Media/Sononaut/PKFX/_PKFX_AgentCoded/pkConv/build/arm64-release/pkConv_artefacts/Release/VST3/pkConv.vst3>) (arm64 Release)
- **Timestamp:** `2026-12-24 18:12:32` SGT, verified in the generated header and binary.
- **Verification:** Build succeeded; `git diff --check` passed. No tests or host checks run, as requested.
- **Git:** Uncommitted; existing local changes preserved.
