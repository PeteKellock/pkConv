# Codex Dialogue 0049

**Date:** 2026-12-28 SGT (Asia/Singapore)  
**Scope:** Recommendation on reducing the Static Non-Uniform long-tail callback burst. Read-only inspection; no tests or edits to implementation.

## User task prompt

> Read `pkConv/AGENTS.md` and the consolidated diagnostic in `pkConv/Codex_Handoff/CodexDialog0048.md`. Take the diagnosis as the working assumption: the 16K late-tail section concentrates enough work in one callback to cause breakup at Max I/O 256. I don’t want to run further diagnostic tests before deciding what to change.
>
> Inspect the current implementation and recommend the **smallest practical fix** that preserves the full kernel and the low initial latency of Static Non-Uniform. Assess whether changing the final section from **16K to 8K** is likely to reduce the worst callback enough, given that it also increases the number of partitions. Compare that with spreading the late-tail work across callbacks or moving it off the audio thread. Identify what the existing JUCE engine lets us do and what would require custom code.
>
> Give me one recommendation, why you’d try it first, and the main trade-off for CPU, latency or implementation complexity. This is a recommendation only. Do not run further tests, open Max, edit code or rebuild.

## Chronological work record

### Start and instructions

**Assistant progress:** “I’ll read the project instructions and consolidated handoff, then inspect the Non-Uniform section layout and JUCE convolution API/source. I’ll keep this read-only and base the recommendation on the existing implementation.”

Read `pkConv/AGENTS.md` and `pkConv/Codex_Handoff/CodexDialog0048.md`. Git was on `main` at `df0a2ae`; pre-existing modified editor/processor/test files and untracked handoffs 0042–0048 plus the supplied test folder were preserved. No Git operations changed them.

**Assistant progress:** “The current code uses one fixed-latency JUCE engine per section and calls each section engine from the audio callback. I’m checking the exact JUCE block-completion loop and calculating the tail partition counts; that determines whether 8K would actually shrink the burst.”

### Source findings

Read `pkConv/PluginProcessor.cpp` lines 18–20, 445–503, 1322–1376 and the matching JUCE sources in `JUCE/modules/juce_dsp/frequency/juce_Convolution.cpp` and `.h`.

- pkConv sections start at `{0, 512, 2048, 8192, 32768}` and use fixed engine blocks `{64, 256, 1024, 4096, 16384}`. It creates one `juce::dsp::Convolution::Latency` engine per non-empty section and calls every section’s `engine.process()` from `processPayload()` on the audio thread.
- JUCE’s fixed-latency engine uses `fftSize = 2 * blockSize` for these block sizes. On completing a block, `processSamplesWithAddedLatency()` loops over all impulse segments and calls `convolutionProcessingAndAccumulate()` synchronously before returning.
- JUCE’s `Convolution::NonUniform` API is documented as a two-stage head/tail algorithm. Its tail engine still accumulates all its partitions when its block completes; it does not expose a budget for distributing that work across callbacks.
- JUCE’s background `ConvolutionMessageQueue` is used for engine construction/loading. It does not move normal `process()` work off the calling thread.

For the actual WAV in the diagnostic, total length is 5,824,512 frames. The section beginning at 32,768 has 5,791,744 frames.

| Tail block | FFT size | JUCE segment count, `floor(N / blockSize) + 1` | Approx. bin products per completion |
|---|---:|---:|---:|
| 16,384 | 32,768 | 354 | 354 × 16,384 = 5,799,936 |
| 8,192 | 16,384 | 708 | 708 × 8,192 = 5,799,936 |

The main complex partition-accumulation work per completion is therefore approximately unchanged at 8K; the smaller FFT reduces some transform cost but doubles the partition-loop count. Completion cadence also doubles from about 371.5 ms to 185.8 ms, so tail CPU per second is expected to increase roughly twofold. The worst callback is not expected to halve. The prior rough 321-segment count does not match this actual 132.075-second file; the source calculation gives 354.

Changing only the final section block size should leave the plug-in’s low initial latency governed by the first 64-sample section, with its later-section delay alignment recalculated. It does not address the synchronous accumulated work.

## Recommendation

The recommended practical fix is to keep the short sections and 32K tail start, but implement **bounded late-tail partition accumulation spread across callbacks**, writing contributions into a preallocated output ring with sufficient lookahead. This is the first approach to pursue because it targets worst-case callback time while preserving the full IR and existing initial latency. It requires custom scheduling and accumulation code: JUCE does not expose partial partition execution or a callback work budget. The main trade-off is implementation complexity and preallocated state; total CPU work remains similar or may rise slightly, while peak callback work falls.

Changing 16K to 8K is not recommended as the first fix because the partition products per completion remain approximately equal and happen twice as often. Moving the late tail off the audio thread would also require custom worker scheduling, lock-free input/output buffering, and a deadline-safe handoff; it is more complex and less deterministic than slicing the work on the audio thread.

### Final status

This was a recommendation-only pass. No tests were run, Max was not opened, and no source or build files were edited or rebuilt. The new handoff is the only added file; no commit was made.

## Exact final response

## Recommendation

I would **not try 16K → 8K as the fix**. It preserves the current low initial latency, but JUCE’s actual partition math gives little reason to expect the worst callback to shrink enough.

For this 132.075-second WAV, the final section is 5,791,744 samples long, starting at sample 32,768. JUCE’s fixed-latency engine uses an FFT twice the block size and accumulates every impulse partition when an input block completes. That gives:

| Tail block | FFT size | JUCE segments | Segment products per completion |
|---|---:|---:|---:|
| 16K | 32K | 354 | 354 × 16,384 |
| 8K | 16K | 708 | 708 × 8,192 |

The product count is essentially the same per burst. At 8K, those bursts would happen twice as often, about every **186 ms**, and tail CPU per second would rise roughly twofold. Smaller FFT overhead might lower an individual peak somewhat, but the long partition-accumulation loop would remain. The 8K change is therefore unlikely to reliably bring the callback below the 256-buffer budget.

I recommend **custom, bounded slices of the late-tail partition accumulation across callbacks**, leaving the current short sections and the 32K section start in place. The late taps naturally have time before their output is due, so the scheduler can spread the work into a preallocated output ring while preserving the full kernel and low initial latency. Average CPU will be similar or somewhat higher; the main gain is a lower worst callback. The trade-off is substantially more DSP and state-management complexity.

JUCE’s `Convolution::Latency` accepts a block size, but its processing code performs the whole partition loop synchronously when that block fills ([JUCE convolution processing](/Volumes/PRIMARY/PRIMARY%20My%20Media/Sononaut/PKFX/_PKFX_AgentCoded/JUCE/modules/juce_dsp/frequency/juce_Convolution.cpp:321)). Its built-in `NonUniform` option is a two-stage head/tail arrangement; it does not expose a per-callback partition-work budget ([JUCE API](/Volumes/PRIMARY/PRIMARY%20My%20Media/Sononaut/PKFX/_PKFX_AgentCoded/JUCE/modules/juce_dsp/frequency/juce_Convolution.h:140)). Moving processing off the audio thread would also need custom scheduling and lock-free buffering: JUCE’s background queue handles engine preparation, while pkConv calls each engine’s `process()` from the callback ([pkConv section processing](/Volumes/PRIMARY/PRIMARY%20My%20Media/Sononaut/PKFX/_PKFX_AgentCoded/pkConv/PluginProcessor.cpp:1322)).

## Current user follow-up

**User:** “Report this in the handoff!”

**Assistant progress:** “I’ll add this recommendation and the supporting JUCE partition-count analysis to `pkConv/Codex_Handoff/CodexDialog0049.md`, preserving the existing files and current source changes.”

**Exact final response:** “Handoff: [CodexDialog0049.md](/Volumes/PRIMARY/PRIMARY My Media/Sononaut/PKFX/_PKFX_AgentCoded/pkConv/Codex_Handoff/CodexDialog0049.md). It records the recommendation and partition-count analysis. No tests were run and no source or build files were changed.”

## Capture limitations

No raw session-record export was available. This handoff retains the full user task, progress messages, essential source findings/calculations and exact final response. The tool outputs were partly truncated in the live session and are summarized here; it is not a byte-for-byte transcript of every tool result.
