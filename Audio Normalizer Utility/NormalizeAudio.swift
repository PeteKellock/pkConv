import AVFoundation
import AudioToolbox
import Foundation

private let audioExtensions: Set<String> = ["wav", "aif", "aiff"]
private let chunkFrames: AVAudioFrameCount = 65_536

private struct SourcePair: Hashable {
    let sourceName: String
    let destinationName: String
}

private struct AudioInfo {
    let peak: Float
    let frames: AVAudioFramePosition
    let sampleRate: Double
    let channels: UInt32
    let bitDepth: Int
    let fileType: AudioFileTypeID
    let channelLayoutTag: UInt32?
}

private struct PlannedFile {
    let pair: SourcePair
    let sourceURL: URL
    let destinationURL: URL
    let relativePath: String
    let byteCount: Int64
    let modifiedAt: Date?
    let audioInfo: AudioInfo
    let settings: [String: Any]
}

private func fail(_ message: String) -> Never {
    fputs("ERROR: \(message)\n", stderr)
    exit(1)
}

private func fourCC(_ value: AudioFileTypeID) -> String {
    let bytes = [UInt8((value >> 24) & 0xff), UInt8((value >> 16) & 0xff),
                 UInt8((value >> 8) & 0xff), UInt8(value & 0xff)]
    return String(bytes: bytes, encoding: .macOSRoman) ?? String(value)
}

private func audioFileType(at url: URL) throws -> AudioFileTypeID {
    var file: AudioFileID?
    let openStatus = AudioFileOpenURL(url as CFURL, .readPermission, 0, &file)
    guard openStatus == noErr, let file else {
        throw NSError(domain: NSOSStatusErrorDomain, code: Int(openStatus),
                      userInfo: [NSLocalizedDescriptionKey: "Cannot inspect audio container: \(url.path)"])
    }
    defer { AudioFileClose(file) }
    var fileType: AudioFileTypeID = 0
    var size = UInt32(MemoryLayout<AudioFileTypeID>.size)
    let status = AudioFileGetProperty(file, kAudioFilePropertyFileFormat, &size, &fileType)
    guard status == noErr else {
        throw NSError(domain: NSOSStatusErrorDomain, code: Int(status),
                      userInfo: [NSLocalizedDescriptionKey: "Cannot read audio container type: \(url.path)"])
    }
    return fileType
}

private func inspectAudio(_ url: URL) throws -> (AudioInfo, [String: Any]) {
    let file = try AVAudioFile(forReading: url)
    let format = file.processingFormat
    guard format.commonFormat == .pcmFormatFloat32,
          format.channelCount > 0,
          format.sampleRate.isFinite,
          file.length > 0,
          let channels = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: chunkFrames)?.floatChannelData
    else {
        throw NSError(domain: "AudioNormalizer", code: 1,
                      userInfo: [NSLocalizedDescriptionKey: "Unsupported or empty decoded audio: \(url.path)"])
    }

    let channelCount = Int(format.channelCount)
    let buffer = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: chunkFrames)!
    var peak: Float = 0
    var position: AVAudioFramePosition = 0
    while position < file.length {
        let requested = AVAudioFrameCount(min(Int64(chunkFrames), file.length - position))
        try file.read(into: buffer, frameCount: requested)
        let readCount = Int(buffer.frameLength)
        guard readCount > 0, let samples = buffer.floatChannelData else {
            throw NSError(domain: "AudioNormalizer", code: 2,
                          userInfo: [NSLocalizedDescriptionKey: "Audio ended before its declared duration: \(url.path)"])
        }
        for channel in 0..<channelCount {
            for frame in 0..<readCount {
                let sample = samples[channel][frame]
                guard sample.isFinite else {
                    throw NSError(domain: "AudioNormalizer", code: 3,
                                  userInfo: [NSLocalizedDescriptionKey: "Non-finite decoded sample: \(url.path)"])
                }
                peak = max(peak, abs(sample))
            }
        }
        position += AVAudioFramePosition(readCount)
    }

    let settings = file.fileFormat.settings
    guard let bitDepth = settings[AVLinearPCMBitDepthKey] as? Int else {
        throw NSError(domain: "AudioNormalizer", code: 4,
                      userInfo: [NSLocalizedDescriptionKey: "Audio bit depth is not available: \(url.path)"])
    }
    let info = AudioInfo(peak: peak, frames: file.length, sampleRate: file.fileFormat.sampleRate,
                         channels: file.fileFormat.channelCount, bitDepth: bitDepth,
                         fileType: try audioFileType(at: url),
                         channelLayoutTag: file.fileFormat.channelLayout?.layoutTag)
    _ = channels
    return (info, settings)
}

private func enumerateFiles(_ root: URL) throws -> [URL] {
    let keys: [URLResourceKey] = [.isRegularFileKey, .isSymbolicLinkKey]
    guard let enumerator = FileManager.default.enumerator(at: root,
            includingPropertiesForKeys: keys, options: [], errorHandler: { url, error in
                fputs("Cannot enumerate \(url.path): \(error)\n", stderr)
                return false
            }) else { return [] }
    var result: [URL] = []
    for case let url as URL in enumerator {
        let values = try url.resourceValues(forKeys: Set(keys))
        if values.isSymbolicLink == true { continue }
        if values.isRegularFile == true { result.append(url) }
    }
    return result.sorted { $0.path < $1.path }
}

private func renamedRelativePath(_ relative: String) -> String {
    let name = (relative as NSString).lastPathComponent as NSString
    let ext = name.pathExtension
    let stem = name.deletingPathExtension
    let renamed = ext.isEmpty ? "\(stem)_N" : "\(stem)_N.\(ext)"
    let parent = (relative as NSString).deletingLastPathComponent
    return parent.isEmpty || parent == "." ? renamed : (parent as NSString).appendingPathComponent(renamed)
}

private func canonicalPath(_ url: URL) -> String {
    url.standardizedFileURL.path.precomposedStringWithCanonicalMapping.lowercased()
}

private func ensureDestinationEmpty(_ url: URL) throws {
    var isDirectory: ObjCBool = false
    guard FileManager.default.fileExists(atPath: url.path, isDirectory: &isDirectory), isDirectory.boolValue else {
        fail("Destination folder must already exist: \(url.path)")
    }
    let contents = try FileManager.default.contentsOfDirectory(atPath: url.path)
    guard contents.isEmpty else {
        fail("Destination is not empty; no files were written: \(url.path)")
    }
}

private func preflight(_ root: URL, pairs: [SourcePair]) throws -> ([PlannedFile], [SourcePair: Int]) {
    var plan: [PlannedFile] = []
    var skipped: [SourcePair: Int] = [:]
    var plannedPaths = Set<String>()

    for pair in pairs {
        let sourceRoot = root.appendingPathComponent("z_Kernels", isDirectory: true)
            .appendingPathComponent(pair.sourceName, isDirectory: true)
        let destinationRoot = root.appendingPathComponent("z_Kernels", isDirectory: true)
            .appendingPathComponent(pair.destinationName, isDirectory: true)
        var sourceIsDirectory: ObjCBool = false
        guard FileManager.default.fileExists(atPath: sourceRoot.path, isDirectory: &sourceIsDirectory),
              sourceIsDirectory.boolValue else {
            fail("Source folder is missing: \(sourceRoot.path)")
        }
        try ensureDestinationEmpty(destinationRoot)

        let files = try enumerateFiles(sourceRoot)
        skipped[pair] = 0
        for source in files {
            let ext = source.pathExtension.lowercased()
            guard audioExtensions.contains(ext) else {
                skipped[pair, default: 0] += 1
                continue
            }
            let relative = String(source.path.dropFirst(sourceRoot.path.count + 1))
            let outputRelative = renamedRelativePath(relative)
            let output = destinationRoot.appendingPathComponent(outputRelative)
            let key = canonicalPath(output)
            guard plannedPaths.insert(key).inserted else {
                fail("Output-name collision detected before writing: \(output.path)")
            }
            guard !FileManager.default.fileExists(atPath: output.path) else {
                fail("Output already exists; no files were written: \(output.path)")
            }
            let (info, settings) = try inspectAudio(source)
            let attributes = try FileManager.default.attributesOfItem(atPath: source.path)
            let size = (attributes[.size] as? NSNumber)?.int64Value ?? -1
            let modified = attributes[.modificationDate] as? Date
            plan.append(PlannedFile(pair: pair, sourceURL: source, destinationURL: output,
                                    relativePath: relative, byteCount: size, modifiedAt: modified,
                                    audioInfo: info, settings: settings))
        }
    }
    return (plan, skipped)
}

private func writeNormalized(_ entry: PlannedFile) throws {
    let info = entry.audioInfo
    if info.peak == 0 {
        try FileManager.default.createDirectory(at: entry.destinationURL.deletingLastPathComponent(),
                                                withIntermediateDirectories: true)
        try FileManager.default.copyItem(at: entry.sourceURL, to: entry.destinationURL)
        return
    }

    let attributes = try FileManager.default.attributesOfItem(atPath: entry.sourceURL.path)
    let size = (attributes[.size] as? NSNumber)?.int64Value ?? -1
    let modified = attributes[.modificationDate] as? Date
    guard size == entry.byteCount, modified == entry.modifiedAt else {
        throw NSError(domain: "AudioNormalizer", code: 5,
                      userInfo: [NSLocalizedDescriptionKey: "Source changed after preflight: \(entry.sourceURL.path)"])
    }

    try FileManager.default.createDirectory(at: entry.destinationURL.deletingLastPathComponent(),
                                            withIntermediateDirectories: true)
    let needsAIFFContainerRestore = fourCC(info.fileType) == "AIFF"
    let intermediate = URL(fileURLWithPath: "/private/tmp/pkconv-normalized-\(UUID().uuidString).aifc")
    let writeURL = needsAIFFContainerRestore ? intermediate : entry.destinationURL
    defer { if needsAIFFContainerRestore { try? FileManager.default.removeItem(at: intermediate) } }

    do {
        let reader = try AVAudioFile(forReading: entry.sourceURL)
        let format = reader.processingFormat
        let buffer = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: chunkFrames)!
        let writer = try AVAudioFile(forWriting: writeURL, settings: entry.settings,
                                     commonFormat: .pcmFormatFloat32, interleaved: false)
        let gain = 1.0 / Double(info.peak)
        var position: AVAudioFramePosition = 0
        while position < reader.length {
            let requested = AVAudioFrameCount(min(Int64(chunkFrames), reader.length - position))
            try reader.read(into: buffer, frameCount: requested)
            let frames = Int(buffer.frameLength)
            guard frames > 0, let samples = buffer.floatChannelData else {
                throw NSError(domain: "AudioNormalizer", code: 6,
                              userInfo: [NSLocalizedDescriptionKey: "Failed to decode during normalization: \(entry.sourceURL.path)"])
            }
            for channel in 0..<Int(format.channelCount) {
                for frame in 0..<frames {
                    samples[channel][frame] = Float(Double(samples[channel][frame]) * gain)
                }
            }
            try writer.write(from: buffer)
            position += AVAudioFramePosition(frames)
        }
    }

    if needsAIFFContainerRestore {
        let bitFormat: String
        if info.bitDepth == 8 {
            bitFormat = "I8"
        } else if (entry.settings[AVLinearPCMIsFloatKey] as? NSNumber)?.boolValue == true {
            bitFormat = "BEF\(info.bitDepth)"
        } else {
            bitFormat = "BEI\(info.bitDepth)"
        }
        let process = Process()
        process.executableURL = URL(fileURLWithPath: "/usr/bin/afconvert")
        process.arguments = [intermediate.path, "-o", entry.destinationURL.path,
                             "-f", "AIFF", "-d", bitFormat]
        let errors = Pipe()
        process.standardError = errors
        try process.run()
        process.waitUntilExit()
        if process.terminationStatus != 0 {
            let errorText = String(data: errors.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? "(no stderr)"
            throw NSError(domain: "AudioNormalizer", code: Int(process.terminationStatus),
                          userInfo: [NSLocalizedDescriptionKey: "afconvert could not restore the source AIFF container for \(entry.sourceURL.path): \(errorText)"])
        }
    }
}

private func verify(_ entry: PlannedFile) throws -> Float {
    let (actual, _) = try inspectAudio(entry.destinationURL)
    let expected = entry.audioInfo
    guard actual.frames == expected.frames,
          actual.sampleRate == expected.sampleRate,
          actual.channels == expected.channels,
          actual.bitDepth == expected.bitDepth,
          actual.fileType == expected.fileType,
          actual.channelLayoutTag == expected.channelLayoutTag else {
        throw NSError(domain: "AudioNormalizer", code: 7,
                      userInfo: [NSLocalizedDescriptionKey: "Audio metadata changed: \(entry.destinationURL.path)"])
    }
    if expected.peak == 0 {
        guard actual.peak == 0 else {
            throw NSError(domain: "AudioNormalizer", code: 8,
                          userInfo: [NSLocalizedDescriptionKey: "Silent source was not preserved: \(entry.destinationURL.path)"])
        }
    } else {
        let precision = pow(2.0, 1.0 - Double(expected.bitDepth))
        guard Double(actual.peak) >= 1.0 - precision * 1.5,
              Double(actual.peak) <= 1.0 + precision * 1.5 else {
            throw NSError(domain: "AudioNormalizer", code: 9,
                          userInfo: [NSLocalizedDescriptionKey: "Normalized peak outside source-format precision (\(actual.peak)): \(entry.destinationURL.path)"])
        }
    }
    return actual.peak
}

private let fileManager = FileManager.default
private let root = URL(fileURLWithPath: fileManager.currentDirectoryPath, isDirectory: true)
private let pairs = [SourcePair(sourceName: "PK-IRs", destinationName: "PK Kernels Normalized"),
             SourcePair(sourceName: "Trash 2 Impulses", destinationName: "T2 Kernels Normalized")]
private let mode = CommandLine.arguments.dropFirst().first ?? ""
if mode == "--help" {
    print("Usage: swift -module-cache-path /private/tmp/pkconv-swift-module-cache \"Audio Normalizer Utility/NormalizeAudio.swift\" --preflight|--process")
    exit(0)
}
guard mode == "--preflight" || mode == "--process" else {
    fail("Choose --preflight to audit without writing, or --process to normalize after preflight.")
}

do {
    // Complete the full source decode, destination-empty check, and collision check before writing anything.
    let (plan, skipped) = try preflight(root, pairs: pairs)
    guard !plan.isEmpty else { fail("No supported audio files were found; nothing was written.") }
    print("Preflight passed: \(plan.count) readable audio files; both destinations are empty; no output-name collisions.")
    for pair in pairs {
        let files = plan.filter { $0.pair.sourceName == pair.sourceName }
        var types: [String: Int] = [:]
        for file in files { types[file.sourceURL.pathExtension.lowercased(), default: 0] += 1 }
        print("\(pair.sourceName): \(files.count) audio files by extension \(types); skipped non-audio \(skipped[pair, default: 0]).")
    }
    if mode == "--preflight" { exit(0) }

    var gains: [Double] = []
    var silent: [String] = []
    var completed = 0
    for entry in plan {
        try writeNormalized(entry)
        if entry.audioInfo.peak == 0 {
            silent.append("\(entry.pair.sourceName)/\(entry.relativePath)")
        } else {
            gains.append(1.0 / Double(entry.audioInfo.peak))
        }
        completed += 1
        if completed % 100 == 0 || completed == plan.count {
            print("Wrote \(completed)/\(plan.count) audio copies.")
        }
    }

    var verifiedBySource: [String: Int] = [:]
    for entry in plan {
        _ = try verify(entry)
        verifiedBySource[entry.pair.sourceName, default: 0] += 1
    }
    for pair in pairs {
        print("Verified \(verifiedBySource[pair.sourceName, default: 0]) outputs in \(pair.destinationName).")
    }
    let minimumGain = gains.min() ?? 1.0
    let maximumGain = gains.max() ?? 1.0
    let minimumDB = 20.0 * log10(minimumGain)
    let maximumDB = 20.0 * log10(maximumGain)
    print(String(format: "Gain range: %.9g–%.9g linear (%.3f–%.3f dB).", minimumGain, maximumGain, minimumDB, maximumDB))
    if silent.isEmpty {
        print("Silent files: none.")
    } else {
        print("Silent files copied unchanged (\(silent.count)):")
        for name in silent { print("  \(name)") }
    }
    print("All output files were readable and preserved frame count, sample rate, container type, bit depth, channel count, and channel layout.")
} catch {
    fail(error.localizedDescription)
}
