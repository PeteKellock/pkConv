# pkConv Audio Normalizer

`NormalizeAudio.swift` peak-normalizes the supported WAV and AIFF-family files from the two pkConv kernel collections. It recursively preserves each relative directory path, appends `_N` before the original extension, and writes only to the two designated normalized folders under `z_Kernels`.

Run it from the pkConv project root:

```sh
swift -module-cache-path /private/tmp/pkconv-swift-module-cache "Audio Normalizer Utility/NormalizeAudio.swift" --process
```

Run with `--preflight` to audit without writing, or `--process` to proceed. Before writing, it checks that both output folders already exist and are empty, validates every candidate source file, and checks all output paths for collisions. Silent audio is copied unchanged. It then verifies output readability, duration, sample rate, format, bit depth, channel layout, and peak level. Logs and Swift module-cache files should remain outside all `z_` and `zz_` folders.
