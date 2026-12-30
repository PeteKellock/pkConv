# pkConv — Dynamic convolution redesign and shared Static controls

Implement and build the next local macOS arm64 Release VST3 for listening in Max. This is the actual implementation build. I am attaching the approved Keep Tails v3 mockup.

## 1. Scope and how to proceed

Start from my current pkConv working tree. The inspected baseline is commit `a66f985`, “Long-kernel audio breakup fixed for both modes with Max I/O Vector >= 64”. Check the actual branch, HEAD and working tree, read `pkConv/AGENTS.md` and the latest handoff, and preserve my existing work and local test files. Handoff `CodexDialog0053.md` records the recent long-kernel and waveform-label work. This request authorizes the later Dynamic and compression work that the original project milestone deferred.

Keep the session at the project parent, `_PKFX_AgentCoded`. Use `git -C pkConv` for Git and paths under `pkConv` for implementation, tests, build output and handoff. Follow the existing C++17, JUCE and CMake setup. Use the sibling JUCE checkout as the existing dependency. Keep this task within the project and the available local toolchain, respecting the protected-folder rules in `AGENTS.md`.

Go ahead with the ordinary local edits, tests and build under your existing permissions. If an implementation detail is open, choose a sensible, reversible first-listening option, carry on, and flag what you chose in the handoff. Recover from local build and test failures where possible. If a genuine permissions or dependency blocker remains, identify it precisely and complete the independent work you can. I want to listen before making further design decisions.

Deliver the built plug-in and the source changes locally with the changes uncommitted. I will load the VST3 and do the listening in Max.

## 2. Scope of the audio changes and controls

Redesign Dynamic convolution and add the shared controls to **both Static and Dynamic**. Keep the current Static Uniform and Non-Uniform convolution engines, including the work that resolved long-kernel breakup. Apply the new shared processing around those engines. At neutral shared settings, Static should reproduce the current output, latency and behavior. Preserve independent settings and kernel files for both stages, the existing Serial and Parallel routing, global Dry/Wet, Plugin On, DSP Load and output limiter.

| Control | Applicability | Range and first-listening default |
| --- | --- | --- |
| Decay | Static and Dynamic, kernel | 0.00–1.00, default 1.00, exact bypass at 1.00 |
| Band Freq | Static and Dynamic, kernel | 50 Hz–8 kHz, logarithmic, default 1 kHz |
| Band Gain | Static and Dynamic, kernel | −30 to +30 dB, default 0 dB, coupled internally to Q |
| Pitch | Static and Dynamic, kernel | −24 to +24 semitones, whole semitone steps, default 0 |
| Comp Ratio | Static and Dynamic, stage wet output | 1:1–100:1, default 1:1, exact bypass at 1:1 |
| Window size | Dynamic | Integer block count from 1 through the limit in section 4, default nearest to 100 ms |
| Progress | Dynamic | −4× to +4×, default 1×, exact zero, use the existing fine rate resolution |
| Scatter | Dynamic | 0.00–1.00, default 0.00 |
| Overlap | Dynamic | 0–50%, default 25%, show whole percentages |
| Keep Tails | Dynamic | Off by default, see the two behaviors in section 5 |

Keep the current default Convolution Mode and global Block Size selection for a new instance. Use 1K and 2K as the priority Dynamic listening and test settings. The Block Size menu keeps its existing choices from 64 through 16K samples. Dynamic always uses **uniform partitions of the selected size B** from that menu. Both Dynamic stages read the same global B and retain independent window counts and other settings. The top Block Processing choice continues to select the engine for Static stages. Enable Block Size whenever either stage is Dynamic or the existing Static Uniform condition calls for it. With both stages Static and Block Processing set to Non-Uniform, keep the menu disabled and retain its selection.

## 3. Shared kernel processing and compression

### Kernel source and processing order

Start from the existing decoded, sample-rate-converted kernel and its normal load normalization. Keep the current normalization policy and apply it once. Use the resulting base kernel as the source for each parameter rebuild. Apply **Pitch → Band EQ → Decay**, then use the whole processed kernel for Static or select an excerpt for Dynamic. Preserve the level differences introduced by the controls and the differences in level from one part of the kernel to another. Use this single calibration, with unity extra gain for Dynamic slices in this build. Preserve the original waveform display and the blue button’s audition of the original file, including audition with Plugin Off.

Prepare changed kernels off the audio thread. Use the existing worker and installation pattern where practical. Coalesce rapid changes and apply the latest applicable result for the correct stage, kernel and sample rate. Keep playing valid prepared audio while a replacement is being prepared. Use a safe transition when replacing the complete prepared kernel. The ordinary per-window overlap behavior in section 5 still applies within a running Dynamic configuration.

### Decay

Apply a gain curve across the full processed kernel. **1.00 is a true bypass**, including the last sample. At active settings, the gain starts at 1 and ends at 0. At 0.50 it is an exact straight line. Below 0.50 it falls increasingly early, with the fastest setting effectively down within about the first millisecond. Above 0.50 it holds on increasingly late, with settings just below bypass concentrating the drop near the end. Preserve the amplitude of a one-sample kernel. Handle very short kernels sensibly and keep the curve finite.

Use the mirrored power curves discussed. With u the fractional time through the kernel from 0 to 1 and s the slider value, use `p = pMax ^ abs(2*s - 1)`. For s up to 0.50 the gain is `(1-u)^p`. Above 0.50 and below 1.00 it is `1-u^p`. Use the logarithmic exponent mapping so motion through the slider is useful on both long and short kernels. For calibration, a reasonable starting convention is for the earliest curve to reach approximately 0.01 amplitude at about 1 ms, shortening that reference interval for a kernel whose own duration is very short. Mirror this at the late end. For example, for a reference time that is a fraction q of the kernel duration, `pMax = log(0.01) / log(1-q)`. Give 1.00 a definite endpoint so the displayed bypass setting corresponds to the actual bypass. Report the short-kernel convention and calibration in the handoff.

### Band Freq and Band Gain

Use a peaking bell EQ on the kernel. Band Freq selects the centre frequency and Band Gain controls both the gain in dB and the width. At 0 dB, bypass the EQ exactly. A mild boost has a broad shape. A strong boost has a narrow, resonant peak. Mirror this behavior for cuts, from a broad dip to a narrow notch. Use a smooth logarithmic Q mapping based on the absolute gain in dB. Use `Q = 0.7 * (8 / 0.7) ^ (abs(gainDb) / 30)` as the starting law. This gives roughly Q 1.1 at 6 dB, 2.4 at 15 dB and 8 at 30 dB, in either direction. Keep Q internal and show only dB. Give the Band Gain slider finer travel around 0 dB. Handle the filter’s valid frequency limit at the actual host rate.

### Pitch

Shift the pitch of the **whole kernel** at a fixed output sample count and duration. This must work for both modes, with matched timing and stereo alignment of the two kernel channels. Use the semitone relationship `2 ^ (semitones / 12)` for the frequency ratio. Use an exact bypass at 0. Choose the simplest suitable duration-preserving technique that can be built with the locally available setup. Prepare it off the audio thread, then take Dynamic excerpts from that result. Preserve the source timing rather than cutting off or zero-padding an ordinary speed-changed resample to fake duration preservation. Report the method and any audible or performance limitations you anticipate for long files or ±24 st.

### Comp Ratio

Apply a compressor to each stage’s wet signal after convolution and any Dynamic crossfade or tail summation, before passing that stage’s result onward through the existing routing. Use −24 dBFS threshold, a soft knee, 5 ms attack, 100 ms release and stereo-linked gain reduction as first-listening settings. Choose and report the detector and exact knee width. Use unity make-up gain and zero added compressor lookahead. At 1:1 use a true bypass. Give lower ratios more slider travel, with logarithmic ratio mapping a reasonable starting point. Keep the existing global output limiter in its existing place.

## 4. Dynamic window length, readout and kernel selection

### Window size and block size

Use W = n × B samples, with n an integer count. The left end is one block. Offer every integer count up to the current maximum. At host sample rate fs, take the largest power-of-two sample budget C that is at most two seconds. The maximum count is `max(1, min(999, floor(C / B)))`. For example, C = 65,536 samples at 44.1 kHz, giving maxima of 128 at 512, 64 at 1K and 32 at 2K. The 999 limit takes precedence at small block sizes. Use the active host sample rate to calculate both the range and the duration.

For a fresh setting, choose the allowed count nearest 100 ms. When B changes, preserve the previous effective duration as closely as the new block grid permits by rounding to the nearest new count and clamping. Handle host sample-rate changes on the same duration-preserving principle. Keep the UI and engine in sync when applying a new configuration. For example, four 1K blocks and two 2K blocks give the same duration at the same sample rate.

Show count and duration in one compact right-aligned readout, with exactly two decimal places in seconds and no spaces. Examples are `4(0.09s)` at 1K and `64(1.49s)` at 44.1 kHz. Use exactly three dashes for an out-of-range field. The count display covers 1–999 and the duration display covers actual durations from 0.01 through 9.99 seconds. For example, a legal one-block window shorter than 10 ms shows `1(---)` and remains usable. Use the existing readout space and keep the track length. A tight fit is acceptable here.

### Progress, scatter and legal starts

Give each stage an independent sequential cursor. For a processed kernel of L samples with L at least W, valid starts run from 0 through L−W inclusive, and each excerpt has W samples. When L is shorter than W, use the full kernel at start zero and use internal padding as needed for the convolution while retaining the nominal window timing. An empty stage follows its existing empty-stage behavior.

At Scatter 0, move the cursor by **Progress × W** on each update. At +1×, take successive adjacent slices during a forward scan. +0.5× moves half a window, +2× skips ahead two widths, and 0× holds. Negative values reverse the order of selection, with each selected slice still read forwards. Retain fractional cursor progress between updates and use a legal integer sample index for the actual slice. Start a fresh forward scan at zero and a fresh reverse scan at the last legal start. On a step past the forward or reverse boundary, restart at the opposite legal endpoint. A direction change during a running scan can use the current cursor for continuity.

At Scatter 1.00, choose a fresh uniform random legal start for every update, independent of Progress. In between, keep the underlying sequential cursor and add an independent zero-centred random offset for each choice. Let the offset span grow with Scatter cubed and wrap the result in the legal-start range. Use the full legal span for the scale, for example a maximum offset magnitude of half that span times Scatter cubed. Keep the random offset out of the sequential cursor itself. Retain fine sample positions for Progress and Scatter. Uniform block size governs convolution partitions and nominal window length. It does not round chosen kernel start positions to a block boundary.

## 5. Dynamic overlap and the Keep Tails toggle

Keep **Overlap continuously selectable from 0% to 50% in both settings**, with 25% by default. Let F be the overlap or fade length in samples, obtained by rounding Overlap × W and keeping it within zero through half the window. Use complementary raised-cosine gains whose sum is one throughout the transition. For normalized fade progress t, the rising gain is `0.5 - 0.5*cos(pi*t)` and the falling gain is its complement. Handle zero and one-sample fades sensibly. Equal signals should retain their level through a fade.

### Keep Tails Off — follow the moving kernel

Keep the live input continuous and choose a new W-sample kernel slice every W samples. During the transition, compute the old and new wet outputs on the same live input and the history each needs. Apply the complementary fade to these **wet outputs after convolution**, starting at the scheduled transition. With zero Overlap, switch at that boundary. Overlap changes the fade duration and the update interval remains W. With identical kernels, the effect should behave like a held convolution across updates. With different kernels, sound already ringing changes character during the fade.

### Keep Tails On — give each input frame its own kernel

Form W-sample frames of the live input with hop **H = W − F**. Choose one kernel slice per frame. Apply complementary raised-cosine gains to the **live input samples** shared between adjacent frames. Where a frame has no overlapping partner, give that input its full weight. Convolve each weighted frame with its own kernel and add the complete linear convolution outputs at their correct stream offsets. Preserve the whole tail, including after a newer frame starts, and use each frame’s original kernel treatment through its tail. Multiple tails can coexist. At zero Overlap, input frames are adjacent, and their convolution tails can still overlap in the output. With identical kernels, the framed and summed output should reduce to the held convolution after latency alignment.

Keep **Progress × W per update** in this mode. At 25% overlap, new frames start after 0.75W, so 1× takes adjacent kernel slices at 1⅓× real-time scan speed. Place frame starts and fades at the intended sample times even when H falls inside a B-sample processing block or is shorter than B. Preserve the overlap percentage in either case. These are the two crossfade behaviors for this listening build. The internal FFT overlap-add mechanics are independent of the Overlap slider.

Keep the selected Window size, Progress, Scatter and Overlap values when toggling Keep Tails. Make it possible to compare the two behaviors while playing. Choose and report a safe transition for changing this toggle or rebuilding a running configuration, including how outstanding tails are handled at such configuration changes.

## 6. Real-time processing, latency and saved state

Use the existing real-time-safe paths where appropriate. Precompute or prepare expensive data off the audio thread and transfer ownership safely. Bound the work and memory required for overlapping frames and tails, including when both stages are Dynamic. Keep allocation, blocking, locks, file I/O and expensive kernel preparation away from processing callbacks. Choose a safe bounded behavior for a missed preparation deadline and flag it in the handoff. Handle rapid control edits, clearing or replacing a kernel, host sample-rate and buffer-size changes and bypass. Preserve the earlier long-kernel Static scheduling improvements.

Aim for block-based streaming in both Dynamic variants. Avoid requiring a whole extra W-sized live buffer if a practical partitioned implementation can deliver equivalent output. Align the two settings for meaningful listening comparisons and report actual latency and any differences. Preserve correct host latency reporting, dry/wet alignment and stage alignment in mixed Static/Dynamic setups. Account for the serial cascade and the latency of the two parallel branches, including the existing limiter. Keep plugin identity, mono/stereo behavior and raw audition routing consistent with the current plug-in.

Persist the new settings independently for both stages through the existing plug-in state and Max patch workflow. Keep the kernel file paths and existing restore behavior, with neutral defaults for missing new parameters. Preserve compatible parameter IDs where practical. Read old Dynamic Window values as milliseconds and convert to the nearest legal new count once B and fs are known. Carry the old Speed value into Progress, and map Linear to Scatter 0 and Random to Scatter 1 where present. Preserve earlier Dynamic Pitch values where they were audible. An older Static patch can contain a previously inactive Dynamic Pitch value, so migrate it to neutral audible Pitch in its Static stage. This preserves the old Static sound at the new defaults. Choose a clear state versioning and parameter strategy if needed and report the mapping. Keep newly saved settings stable through restore and through Static/Dynamic mode changes.

## 7. GUI layout

Use the attached approved v3 mockup for the geometry and the current pkConv editor and LookAndFeel for the actual font, scale, colors and control drawing. Keep the existing editor size and limits, equal stage widths, top controls and header geometry, kernel file controls, time annotations and audition controls. The mockup’s older Window text and disabled Block Size display are superseded by the readout and menu behavior above.

Rename **Convolution Type** to **Convolution Mode** and keep its Static / Dynamic pair immediately below each waveform, in the existing segmented style. Replace the Movement label and Linear / Random buttons with the agreed lower controls. Use these two columns per stage with corresponding rows vertically aligned.

| Row | Left column | Right column |
| --- | --- | --- |
| 1 | Decay | Window size |
| 2 | Band Freq | Progress |
| 3 | Band Gain | Scatter |
| 4 | Pitch | Overlap |
| 5 | Comp Ratio | Keep Tails |

The left column remains active in both modes. In Static, dim and disable the complete right column including labels, slider tracks, thumbs, readouts and the toggle, while keeping its settings. In Dynamic, enable it. Use the approved labels and plain right-aligned value text. Examples for the other controls are `1.00`, `1 kHz`, `0 dB`, `+0 st`, `1:1`, `1.00×`, `0.00` and `25%`.

Use the outer insets and tight central gap in the v3 reference, putting the recovered horizontal space into longer tracks. In each column align labels, visible tracks and right-aligned values as a grid. Measure the longest label and widest typical signed value with the real fonts and allow roughly 4–6 px of visible clearance where feasible, allowing for thumb radius and LookAndFeel offsets. Keep the Window size exception above for its compact longer readout. Centre a thin low-contrast divider between the **right edge of the left-column values** and the **left edge of the right-column labels**. Limit it to the slider rows.

Put the single **Keep Tails** switch below Overlap on the Comp Ratio row. Match the **Plugin On** switch’s actual style and size with the shared drawing code. Align the visible K in Keep Tails directly below the O in Overlap. Place the **centre of the knob in its Off position** directly below the centre of the right-column slider thumbs at minimum. Scatter at 0.00 is the visual check. Use the actual rendered slider and switch coordinates for this alignment while keeping the label anchored.

Keep the bottom row close to the stage border as in v3, with a small clear margin for the full controls. Pack the five rows tightly and evenly, align them across both stages, and bring the Convolution Mode row down close above them. Give the remaining height above it to the waveforms. Preserve the waveform top and widths and keep the time labels and audition buttons clear of the controls. In the supplied 1692 × 930 reference the graph bottoms are about y=744, the mode centres about y=766, the row centres about y=798, 823, 848, 873 and 899, and the bottom stage border about y=916. Use these as proportions, with the current editor’s real scaling and geometry. Check the default and minimum editor sizes.

## 8. Verification, local build and handoff

Run the existing processor suite. Add focused coverage for the redesign where the suite would otherwise miss a regression. Update tests that explicitly assumed the old Dynamic controls or scheduling, retaining their useful assertions. At minimum, verify the following in a practical test set.

- Neutral shared controls reproduce the current Static output in Uniform and Non-Uniform, including timing, gain and routing. Check Decay endpoints and bypass, gain and Q coupling for boost and cut, pitch direction and unchanged kernel duration, and compressor bypass and action above threshold.
- Window quantization, bounds and display work at representative rates and block sizes, including 512, 1K and 2K at 44.1 kHz, the 999 cap, changing block size, and the three-dash fallback. Check short kernels and that kernel selection stays in bounds for forward, reverse, held and scattered settings.
- Check both Keep Tails behaviors at 0%, 25% and 50%, including a one-block window. Use a held kernel to check unity across transitions and impulse inputs near changes to check the expected treatment of the old tail. Check at least one hop that crosses the internal processing block grid. Verify consistent output with varied host callback sizes.
- Check mixed Static/Dynamic stages and two Dynamic stages in the existing routing, plus state round-trip and old-patch migration, raw audition and bypass. Check the GUI against the v3 reference, especially right-column dimming, the mixed-mode Block Size menu, the divider and Off knob alignment.
- If feasible within the local test setup, check representative processor timing at 44.1 kHz with short host buffers, including 64 samples, and at Dynamic 1K and 2K. Exercise both variants and a demanding overlap or window case. Distinguish processor test results from actual Max and interface playback. Use synthetic fixtures or the existing authorized local test material and keep it local.

Use the established Release arm64 build directory after checking its configuration. From the project parent, the expected build and suite commands are

```sh
cmake --build pkConv/build/arm64-release --config Release --target pkConv_processor_tests --parallel 4
ctest --test-dir pkConv/build/arm64-release --output-on-failure
```

Confirm that the VST3 target compiled and linked, verify arm64 and the local bundle signature, and use the normal build-timestamp target. Verify the new Singapore-time timestamp in both `generated/BuildTimestamp.h` and the actual VST3 executable. The expected bundle is `pkConv/build/arm64-release/pkConv_artefacts/Release/VST3/pkConv.vst3`. Report its verified full path.

Write the next numbered handoff using the archive standard in `pkConv/AGENTS.md`. Include build evidence, tests, latency and performance observations, and a clearly marked list of **decisions made during implementation for Pete to evaluate**. Cover the pitch method and its limitations, any meaningful DSP or GUI trade-off, state migration, and behavior on configuration changes. Flag any remaining limitation and checks still for my Max listening session. Give me the working local build so I can audition before deciding what to refine.
