# Codex Dialogue 0052 — Uniform chunk scheduling and Plugin Off audition

**Date:** 2026-12-28 SGT (Asia/Singapore)  
**Project:** pkConv under _PKFX_AgentCoded  
**Starting commit:** 3045ed686fbba167d6e700ad37b19604f9370ed1  
**Scope:** Split Static Uniform partition accumulation at block sizes 2K and above; allow audition playback while Plugin On is off; test and build locally. No Max or desktop app was opened.

## User task prompt

> Stay in _PKFX_AgentCoded. Read pkConv/AGENTS.md and pkConv/Codex_Handoff/CodexDialog0050.md. Preserve my current working changes. Implement the two changes below and build a local test VST3.
>
> ### 1. Spread Static Uniform processing across 16 chunks at 2K and above
>
> Apply this to either stage when its Convolution Type is **Static**, Block Processing is **Uniform**, and the selected Block Size is **2,048, 4,096, 8,192 or 16,384 samples**. Use the current engine at **1,024 samples and below**. The scope of this scheduling change is Static Uniform. Use the existing controls, choices and defaults.
>
> Keep the selected size B for every input block and every kernel partition, from the start of the kernel through the full tail. Use a 2B-point FFT. The 16-way split applies to the partition multiply-and-add work.
>
> Spread the contributions from older input blocks over **16 balanced chunks** while the current input block is filling. Skip empty chunks for short kernels. When the current block completes, calculate its FFT, add its contribution through the first kernel partition, and finish the inverse FFT and overlap-add in time for the existing output deadline. Schedule by sample count so this also works with host callback sizes other than 64.
>
> Preserve the existing Uniform latency, sample alignment, gain and channel mapping. Use the existing off-thread preparation and engine replacement paths. Keep allocations, locks and file I/O out of the audio callback. Check that Block Size changes across the 1K/2K threshold still take effect in both directions during playback.
>
> ### 2. Allow kernel audition with Plugin Off
>
> The small blue Play/Pause buttons should work with the top-right **Plugin On** switch in either position. With the switch off, keep both convolution stages bypassed and run the existing audition transport and renderer. Cover both the early-return path when convolution latency is zero and the bypass path when there is convolution latency.
>
> Use the same audition output, level, speed, pitch and PlayHome behavior as before. Starting one kernel still stops the other. Switching Plugin On or Off during an audition should let playback continue from the current position. When audition stops, return to the normal output for the current switch position. Use the existing buttons and layout.
>
> ### Verify and build
>
> Run the existing processor tests. Compare the new Uniform output with the original Uniform engine at the same block size, checking onset, latency and the complete convolution tail. Check audition with Plugin Off in both latency cases, and verify dry passthrough when audition is idle.
>
> Use the long Messiaen kernel to time **2K and 16K** before and after under matching conditions at **44.1 kHz with 64-sample callbacks**. Report average callback time, worst individual callback, and worst four consecutive callbacks combined. Include the FFT work in those timings and say how the four-callback total compares with the **5.8 ms** I/O-256 interval.
>
> Build the local **arm64 Release VST3** and record its path, verified build timestamp and test results in the next handoff. I’ll test in Max. Leave the changes local and uncommitted.

## Starting state and preservation

Read AGENTS.md and CodexDialog0050.md. Starting HEAD was 3045ed6 on main. Existing untracked CodexDialog0051.md, _diagnostics-messiaen/, and the supplied Messiaen test folder were preserved. No Git commit or push was made for this task. GUI files were not changed.

## Implementation

### Static Uniform

Added a local SlicedUniformConvolver in PluginProcessor.cpp. Kernel partitions retain the selected B from the beginning to the tail; the FFT size is 2B. The class is prepared on the existing kernel worker path and installed through the existing replacement lifecycle for Static Uniform block sizes B ≥ 2,048. Uniform B ≤ 1,024 and Non-Uniform behavior retain their previous engine paths.

The class keeps precomputed impulse spectra, an input-spectrum ring, overlap state, and scratch buffers preallocated. During each current input block, it distributes nonempty older-input partition contributions across up to 16 balanced chunks at sample-count-derived offsets. At block completion it calculates the current input FFT, adds the current-input/first-kernel-partition product, then runs the inverse FFT and overlap-add. This preserves the existing B-sample Uniform convolution latency and full-tail partitioning. The same process method supports callback sizes other than 64 samples.

### Audition with Plugin Off

Extracted the existing renderer into renderAuditionBlock and call it after the bypass/limiter path when Plugin On is off, and after the normal processing/limiter path when Plugin On is on. The Plugin Off zero-convolution-latency early return now checks for requested/current/pending audition work before returning. Convolution remains bypassed with Plugin Off; audition still uses the existing transport, interpolation, gains/fades and PlayHome state.

Tests cover Plugin Off with Static convolution latency, audition continuing across Plugin On/Off changes, switching audition from one loaded stage to the other, returning to latency-aligned dry passthrough after stopping, and Dynamic mode's zero convolution-latency early-return case followed by immediate idle passthrough.

## Verification

### Existing processor tests

Command: ctest --test-dir build/arm64-release --output-on-failure

Result: **1/1 passed**, 25.92 seconds. This includes the existing processor suite plus the added audition and 1K/2K playback-switch checks. The 1K→2K and 2K→1K changes both reached the requested engine and latency during playback.

### Messiaen output equivalence

An opt-in processor harness (PKCONV_MESSIAEN_WAV and PKCONV_UNIFORM_TIMING) loads the actual 44.1 kHz Messiaen WAV and measures the original JUCE Uniform engine before the change and the sliced engine afterward, using the same 64-sample callbacks and WAV as input. It also uses a low-level stereo impulse to compare each sliced Uniform configuration against JUCE's original Convolution::Latency(B) engine with the same normalized full kernel.

| B | Plugin/reference onset | Reported plug-in latency | Maximum absolute output difference | RMS difference | Final-quarter tail peak |
|---:|---:|---:|---:|---:|---:|
| 2,048 | 2,766 / 2,546 samples | 2,268 samples | 2.04636×10⁻¹² | 7.14115×10⁻¹⁴ | 2.35971×10⁻⁶ |
| 16,384 | 17,102 / 16,882 samples | 16,604 samples | 1.81899×10⁻¹² | 8.09823×10⁻¹⁴ | 2.35971×10⁻⁶ |

Plugin onset is exactly the JUCE onset plus the existing 220-sample limiter latency. The full 132-second kernel tail was compared, and both checks passed.

### Callback timing

Processor-harness results at **44.1 kHz / 64 samples**, with the Messiaen WAV as kernel and input. Timings include the processor path, earlier work, partition FFTs, scheduled chunks, current partition product, inverse FFT and overlap-add. The reference timing was captured before the implementation; the new timing used the same harness and settings after.

| Uniform B | Before: average | Before: worst callback | Before: worst four | After: average | After: worst callback | After: worst four |
|---:|---:|---:|---:|---:|---:|---:|
| 2,048 | 184.342 µs | 8.271 ms | 8.279 ms | 244.382 µs | 671.916 µs | 1.307 ms |
| 16,384 | 25.266 µs | 15.066 ms | 15.078 ms | 32.599 µs | 861.125 µs | 1.423 ms |

Compared with the approximate **5.805 ms** I/O-256 interval, the new worst four-callback total is about **22.5%** at 2K and **24.5%** at 16K. Average load increased by about 60 µs at 2K and 7.3 µs at 16K; worst individual callback and four-callback totals fell substantially.

These are processor-harness measurements, not Max or interface deadline measurements. I did not launch Max.

## Build

Final build command: cmake --build build/arm64-release --config Release --target pkConv_processor_tests --parallel 4

The test target depends on and built the local Release VST3.

- Artifact: build/arm64-release/pkConv_artefacts/Release/VST3/pkConv.vst3
- Executable architecture: arm64
- codesign --verify --deep --strict: passed
- Refreshed build timestamp: **2026-12-28 16:31:04 SGT**
- Generated BuildTimestamp.h and embedded executable string agree.
- Executable modification time: **2026-12-28 16:31:33 SGT**
- git diff --check: passed.

## Final Git state

Current uncommitted changes are in PluginProcessor.cpp, PluginProcessor.h, and tests/ProcessorTests.cpp. Existing publication handoff CodexDialog0051.md, the Messiaen files and _diagnostics-messiaen/ remain untouched. Build output remains under ignored build/.

## User-visible progress messages

1. “I’ll read the project rules and the prior implementation handoff, then inspect the current working tree and the Uniform/audition paths. I’ll preserve the uncommitted publication handoff and all local recordings/scratch, and keep this build uncommitted.”
2. “The existing bypass branch explains the audition issue: zero-latency Plugin Off returns before audition command handling, while the latency case bypasses and continue’s before the audition renderer. I’ll preserve both bypass paths and invoke the existing renderer in each. Before changing Uniform, I’ve added a reproducible 2K/16K timing harness so I can capture the original engine’s baseline at the requested settings.”
3. “The original-engine timing run is processing the full WAV through 64-sample callbacks at 2K and 16K. It’s an offline processor harness, so it is taking longer than the shorter standard test suite; I’m keeping the two measurements sequential to avoid competing for CPU.”
4. “The baseline harness measured the original Uniform engine at 2K as 184 µs average, 8.271 ms worst callback, and 8.279 ms worst four callbacks; at 16K it measured 25.3 µs average, 15.066 ms worst, and 15.078 ms worst four. I’ve now added the Uniform scheduler and extracted the audition renderer so Plugin Off can reach it in both latency paths. Next I’m compiling and checking the behavior.”
5. “The full-kernel Uniform comparison is underway, beginning with 2K. The custom engines precompute every partition away from the audio callback, so setup is slower for this 132-second kernel; the harness will still time only the 64-sample processing callbacks after preparation completes.”
6. “The 2K comparison’s sample data already matches JUCE at near float precision (max error 1.82×10⁻¹²). The assertion exposed a harness expectation error: at 44.1 kHz the limiter adds 220 samples, not 240, and this WAV begins with roughly 498 near-silent samples. I’m correcting the test to compare measured onset against JUCE and to use the actual 220-sample limiter latency.”
7. “The full Messiaen comparisons now pass for both sizes: at 2K and 16K, the new Uniform path matches JUCE to about 2×10⁻¹² maximum error, with matching measured onset and latency and a nonzero final-quarter tail. The harness also measured the new callback timings. I’ve added explicit playback switch coverage across the 1K/2K boundary in both directions, and am running the expanded processor suite, including the Plugin Off audition cases.”
8. “The expanded processor suite passed, including the Plugin Off audition checks and playback switches down/up across 1K/2K. The final artifact is verified as arm64 and signed; its embedded timestamp matches the generated header. I’m recording the before/after timings and verification results in the next handoff, leaving all code and handoff changes uncommitted as requested.”

## Tool and error record

The available session did not provide a raw session-record export. This handoff includes the complete task prompt, progress messages, relevant commands/results and exact final response, but does not reproduce every polling output byte-for-byte.

- Read pkConv/AGENTS.md, CodexDialog0050.md, current source, tests and Git state.
- Captured baseline with the opt-in Messiaen timing harness before changing the processor.
- Added the first Uniform class and initially ran the equivalence check. That first check reported near-exact sample agreement but failed its onset/latency assertion because the harness assumed a 240-sample limiter at 44.1 kHz and treated the WAV's leading quiet samples as a late onset. Corrected the expected limiter to 220 and measured plugin onset against JUCE's measured onset.
- One source patch did not apply because its context did not match; no source changed from that failed patch. Applied smaller targeted patches afterward.
- Final output equivalence, after-timing harness, processor suite, arm64 architecture, codesign, timestamp and whitespace checks all passed.

## Exact final response

Implemented the two requested changes locally:

- Static Uniform at 2K, 4K, 8K and 16K now spreads older-partition accumulation across up to 16 balanced chunks while retaining B-sized partitions, 2B FFTs, existing latency and full-tail output. Block sizes at 1K and below keep the current engine.
- Kernel audition now continues with Plugin On off, including the zero-convolution-latency early-return case. Bypass, audition transport, PlayHome and idle output behavior are covered.

**Verification:** the processor suite passed 1/1. The full Messiaen comparison against JUCE passed at 2K and 16K with maximum differences below 2.1×10⁻¹²; onset, latency and the complete tail matched. Playback block-size changes across 1K/2K passed in both directions.

**Processor-harness timing, 44.1 kHz / 64 samples:**

| B | Before average / worst / worst four | After average / worst / worst four |
|---:|---:|---:|
| 2K | 184.3 µs / 8.271 ms / 8.279 ms | 244.4 µs / 672 µs / 1.307 ms |
| 16K | 25.3 µs / 15.066 ms / 15.078 ms | 32.6 µs / 861 µs / 1.423 ms |

The new four-callback totals are about 22.5% and 24.5% of the 5.805 ms I/O-256 interval. Average work rose; callback peaks fell substantially. These harness figures do not measure Max’s device deadline.

The local arm64 Release VST3 is [pkConv.vst3](/Volumes/PRIMARY/PRIMARY%20My%20Media/Sononaut/PKFX/_PKFX_AgentCoded/pkConv/build/arm64-release/pkConv_artefacts/Release/VST3/pkConv.vst3). Verified embedded build timestamp: **2026-12-28 16:31:04 SGT**.

Changes remain local and uncommitted. This handoff is [CodexDialog0052.md](/Volumes/PRIMARY/PRIMARY%20My%20Media/Sononaut/PKFX/_PKFX_AgentCoded/pkConv/Codex_Handoff/CodexDialog0052.md).

