# pkConv — Version 0 Design Specification

## Purpose and scope

Build a macOS JUCE VST3 plug-in called **pkConv**, described as **Twin Convolver**. The plug-in processes audio through two independently loaded convolution stages in series. The first build implements **Static mode only**: each kernel is used in full as a fixed impulse response.

The longer-term idea includes dynamic convolution, with a moving window, forward or reverse linear movement, random jumps, pitch control and demanding smoothness requirements. Those features are intentionally deferred. Do not add Dynamic mode, placeholder controls or speculative architecture in the first build. Pete will return to dynamic-mode decisions later.

The project should follow pkVowels closely in GUI look and feel, code architecture and style, state/build conventions, and later documentation/commenting style, except where this specification directs otherwise or a technical constraint requires a documented deviation. Inspect the actual current pkVowels source and record the revision used; do not infer exact values from screenshots.

## Signal flow

Use two independent convolution stages in series:

`Input → Convolution 1 → Convolution 2 → Wet/Dry mix → linked stereo soft limiter → Output`

- Each stage processes the output of the preceding stage. Do not add parallel routing.
- The Wet/Dry control blends the original input with the fully processed output of both stages. Use the same 0% fully dry / 100% fully wet convention and linear blend as pkVowels, after verifying its actual implementation.
- A stage with no loaded kernel or a cleared kernel passes its input through unchanged, allowing either stage to be used alone. Confirm the safest implementation against JUCE and the existing project.
- The final limiter follows the Wet/Dry mix and limits both channels with linked attenuation so stereo balance is preserved.
- The Plugin On control should match pkVowels’ appearance and behavior. Verify its actual bypass semantics and make the complete plug-in safely bypass when off.

## Controls

| Control | Count | Units and behavior |
| --- | ---: | --- |
| Plugin On | 1 | Same appearance and behavior as pkVowels; enabled/disabled plug-in processing. |
| Wet/Dry | 1 | Independent blend, displayed as percent wet; 0% fully dry and 100% fully processed wet. |
| Load Kernel | 2 | One button per stage; opens a file chooser for that stage’s kernel. |
| Clear Kernel | 2 | One separate button per stage; clears only that stage’s loaded kernel. |
| Kernel filename | 2 | Read-only filename shown below that stage’s Load Kernel button. |
| Kernel waveform | 2 | Read-only waveform display for the loaded kernel, titled Kernel 1 or Kernel 2. |
| DSP Load | 1 | Read-only display matching pkVowels’ appearance and measurement behavior where suitable. |

There is no mode selector in the first build: both stages operate in Static mode. Do not add Save/Load Preset buttons or a custom preset-file workflow unless Pete requests them. The first-build state requirement is host session save/restore, described below.

## Static kernel processing

Each kernel is convolved in full, as a fixed impulse response. The assessment and implementation should prefer JUCE’s partitioned frequency-domain convolution for the expected long kernels, after checking the exact JUCE version and implementation. Do not use direct time-domain convolution for multi-second kernels without measured evidence that it meets CPU requirements.

### File formats, rates and lengths

- Initial formats: WAV and AIFF, including `.aif` and `.aiff` as accepted by the chosen reader. Do not add MP3, FLAC or other formats in this version.
- Accept mono and stereo kernel files. The assessment must specify channel mapping for mono kernels and host layouts; if no established pkVowels/JUCE convention resolves it, ask Pete before choosing behavior.
- Typical source rates are 44.1 kHz and 48 kHz, but ideally accept other valid sample rates and resample to the host’s active rate. Report any limitations and the resampling path.
- Kernels should support practical arbitrary durations, with a target lower limit around 1 ms (or as short as safely practical) and a target maximum of at least 30 seconds. Report realistic memory/CPU limits rather than claiming unbounded support.
- Loading, decoding, resampling and preparing a new kernel must not block or allocate in the real-time audio callback. A failed load must leave the currently active kernel intact.

### Energy normalization and output level

- Normalize each loaded kernel by energy using one scalar gain for that kernel (unit-energy/L2 normalization).
- For stereo, derive one shared scalar from the more energetic channel so left/right balance is preserved; never normalize the channels independently.
- Handle silent and near-silent kernels safely. Do not divide by zero or apply extreme gain to near-silence. Establish and document the zero/near-zero threshold and fallback.
- Inspect whether the actual JUCE convolution settings perform normalization, resampling, trimming or latency compensation by default. Avoid applying energy normalization twice. Use an explicit normalization step or a verified equivalent and document which one is used.
- Add a soft limiter at the end of the signal path, after Wet/Dry mixing. It must keep output sample values within a ±1.0 ceiling, preserve stereo balance through linked attenuation, and avoid obvious distortion under ordinary use. Select an appropriate algorithm after examining JUCE support, latency and real-time safety; verify the ceiling and listening behavior. Do not add compression in this version.
- Process internally in floating point. Floating-point audio can exceed full scale; do not rely on the host or output conversion to enforce the ceiling.

## Editor and waveform displays

Use pkVowels as the design reference for shared appearance and behavior. The supplied pkConv-v0 mockup is a layout concept, not a source of exact pixel geometry. Read dimensions, fonts, colors, spacing, common control behavior and drawing conventions from the actual pkVowels source.

- Use the same overall editor size as pkVowels for the initial build, unless the actual layout or a documented technical constraint makes that impractical. The GUI has two equal side-by-side halves, each enclosed by a border for one convolution stage.
- Keep the controls near the top and leave the large area below available for future growth. GUI refinement can happen later; do not prematurely shrink or overfill the first layout.
- Match pkVowels in every applicable detail for the title (`pkConv`), description (`Twin Convolver`), build timestamp, Plugin On toggle, Dry/Wet slider and percentage readout, and DSP Load display.
- Put each Load Kernel button and its Clear Kernel button in its stage area. Display that stage’s kernel filename immediately below Load Kernel, using only the filename, not the full path. Long filenames must be shortened without colliding with other controls.
- Display the waveform in the lower part of each stage half. Label the displays exactly **Kernel 1** and **Kernel 2**. Show the two channels separately for stereo audio and an appropriate single-channel waveform for mono audio.
- Label the horizontal waveform axis in seconds (and milliseconds where useful) with readable vertical gridlines/tick labels, typically about five to ten across the displayed duration. Keep all waveform drawing and file analysis off the audio thread.
- Do not add other GUI elements unless required for operation. If a missing element seems necessary, explain why and ask Pete before adding it.

## Presets and host state

There is no custom preset-file UI or factory preset set specified for the first build. Do not add one without approval.

Host session state must safely preserve the Plugin On and Wet/Dry values and enough information to restore each stage’s kernel. The assessment must establish whether long kernels should be embedded in host state or referenced externally, including portability, state-size and host-compatibility implications. Propose the strategy before implementation if the choice materially affects reliability. Store the last-used kernel folder if an established pkVowels/pkDist pattern is suitable. Never perform file I/O, decoding or heavy preparation in the audio callback during state restore.

Use a unique pkConv plug-in identity and stable host parameter IDs for host-automatable controls, plus distinct state/preset identifiers so pkConv can coexist with pkVowels and pkDist. Follow pkVowels’ parameter/state conventions where applicable, but do not invent unrequested user-facing parameters.

## Manual and first-build checks

The initial project brief permits deferring the user manual and extensive source commenting until the code is complete or nearly complete. Keep this deferral in force for the first build unless Pete updates it. When documentation/commenting is requested later, model it closely on the corresponding pkVowels materials.

Before implementation, perform a read-only assessment of the repository, actual build configuration, current pkVowels source, shared JUCE version and permitted kernel inventory. Do not inspect `zz_TEMP`. Report any decisions required before coding, including:

- Exact JUCE convolution APIs and defaults for normalization, resampling, latency, channel mapping, background preparation and safe kernel replacement.
- Practical kernel length, memory and CPU considerations for two simultaneous convolvers.
- The channel mapping for mono kernels and mono/stereo host layouts.
- A safe host-state strategy for restoring external kernels.
- The limiter design and how its linked stereo ceiling will be verified.
- The exact VST3 build target, output path, architecture and release packaging process.

After the assessment is reviewed, build and verify the first Release arm64 VST3. The first-build checks should include:

- WAV and AIFF load, clear, failed-load preservation and host-state restore for each independent stage.
- Correct serial signal flow, including either stage alone, both stages, and both stages empty.
- Source-rate conversion, mono/stereo mapping and channel balance.
- Energy normalization applied once, including silent and near-silent kernels.
- Wet/Dry endpoints and Plugin On bypass behavior.
- Output sample ceiling of ±1.0 and linked stereo limiter behavior.
- Kernel display and waveform axis fit at short and long practical durations.
- Real-time safety during kernel loading/replacement and host reconfiguration.
- CPU and memory behavior with two long kernels, plus verification of the final Release arm64 VST3 artifact.

Report the exact build target, configuration, architecture, compile/link result, artifact location, checks performed, and any checks that still require Pete’s host testing or listening.
