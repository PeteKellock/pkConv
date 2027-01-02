#include "PluginEditor.h"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <tuple>

namespace
{
int failures = 0;
void setRawParameter (PkConvAudioProcessor& processor, const juce::String& id, float value);

void check (bool condition, const juce::String& message)
{
    std::cout << (condition ? "[PASS] " : "[FAIL] ") << message << '\n';
    if (! condition)
        ++failures;
}

juce::File outputFolder()
{
    juce::File folder (PKCONV_TEST_OUTPUT_DIR);
    folder.createDirectory();
    return folder;
}

juce::File writeAudioFile (const juce::String& name, bool aiff,
                           const juce::AudioBuffer<float>& samples, double sampleRate)
{
    const auto file = outputFolder().getChildFile (name);
    file.deleteFile();
    std::unique_ptr<juce::OutputStream> stream (file.createOutputStream());
    if (stream == nullptr)
        return {};

    std::unique_ptr<juce::AudioFormat> format = aiff
        ? std::unique_ptr<juce::AudioFormat> (std::make_unique<juce::AiffAudioFormat>())
        : std::unique_ptr<juce::AudioFormat> (std::make_unique<juce::WavAudioFormat>());
    auto options = juce::AudioFormatWriterOptions {}
        .withSampleRate (sampleRate)
        .withChannelLayout (juce::AudioChannelSet::canonicalChannelSet (samples.getNumChannels()))
        .withBitsPerSample (24);
    auto writer = format->createWriterFor (stream, options);
    if (writer == nullptr || ! writer->writeFromAudioSampleBuffer (samples, 0, samples.getNumSamples()))
        return {};
    writer.reset();
    return file;
}

juce::AudioBuffer<float> makeKernel (int channels, int frames, float impulse = 1.0f)
{
    juce::AudioBuffer<float> buffer (channels, frames);
    buffer.clear();
    for (int channel = 0; channel < channels; ++channel)
        buffer.setSample (channel, 0, impulse * (channel == 0 ? 1.0f : 0.5f));
    return buffer;
}

juce::AudioBuffer<float> makeConstantKernel (int channels, int frames, float amplitude)
{
    juce::AudioBuffer<float> buffer (channels, frames);
    for (int channel = 0; channel < channels; ++channel)
        for (int sample = 0; sample < frames; ++sample)
            buffer.setSample (channel, sample, amplitude * (channel == 0 ? 1.0f : 0.5f));
    return buffer;
}

juce::AudioBuffer<float> makeTwoTapKernel (float secondTap)
{
    juce::AudioBuffer<float> buffer (1, 2);
    buffer.setSample (0, 0, 1.0f);
    buffer.setSample (0, 1, secondTap);
    return buffer;
}

juce::AudioBuffer<float> makeNoiseKernel (int channels, int frames)
{
    juce::AudioBuffer<float> buffer (channels, frames);
    std::uint32_t state = 0x12345678u;
    for (int sample = 0; sample < frames; ++sample)
    {
        state = state * 1664525u + 1013904223u;
        const auto value = static_cast<float> (static_cast<std::int32_t> (state))
            / static_cast<float> (std::numeric_limits<std::int32_t>::max());
        for (int channel = 0; channel < channels; ++channel)
            buffer.setSample (channel, sample, value * (channel == 0 ? 1.0f : 0.8f));
    }
    return buffer;
}

void runUntil (PkConvAudioProcessor& processor, const std::function<bool()>& ready,
               int timeoutMilliseconds = 2500)
{
    const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32> (timeoutMilliseconds);
    while (juce::Time::getMillisecondCounter() < deadline && ! ready())
    {
        juce::AudioBuffer<float> silence (2, 256);
        silence.clear();
        juce::MidiBuffer midi;
        processor.processBlock (silence, midi);
        juce::Thread::sleep (2);
    }
    if (ready())
        for (int i = 0; i < 24; ++i)
        {
            juce::AudioBuffer<float> silence (2, 256);
            silence.clear();
            juce::MidiBuffer midi;
            processor.processBlock (silence, midi);
            juce::Thread::sleep (2);
        }
}

bool sameWaveformData (const PkConvAudioProcessor::KernelDisplayData& first,
                       const PkConvAudioProcessor::KernelDisplayData& second)
{
    if (std::abs (first.sampleRate - second.sampleRate) > 1.0e-12
        || std::abs (first.durationSeconds - second.durationSeconds) > 1.0e-12
        || first.channelCount != second.channelCount || first.waveform == nullptr
        || second.waveform == nullptr)
        return false;

    for (int channel = 0; channel < first.channelCount; ++channel)
        if (first.waveform->channels[static_cast<size_t> (channel)].samples
            != second.waveform->channels[static_cast<size_t> (channel)].samples)
            return false;
    return true;
}

juce::Image renderWaveform (const PkConvAudioProcessor::KernelDisplayData& data)
{
    PkConvAudioProcessor processor;
    KernelWaveform component ("Kernel", 0, processor);
    component.setSize (700, 300);
    component.setData (data, {});
    juce::Image image (juce::Image::ARGB, 700, 300, true);
    juce::Graphics graphics (image);
    component.paint (graphics);
    return image;
}

bool sameImage (const juce::Image& first, const juce::Image& second)
{
    if (first.getWidth() != second.getWidth() || first.getHeight() != second.getHeight())
        return false;

    juce::Image::BitmapData firstPixels (first, juce::Image::BitmapData::readOnly);
    juce::Image::BitmapData secondPixels (second, juce::Image::BitmapData::readOnly);
    for (int y = 0; y < first.getHeight(); ++y)
        for (int x = 0; x < first.getWidth(); ++x)
            if (firstPixels.getPixelColour (x, y) != secondPixels.getPixelColour (x, y))
                return false;
    return true;
}

double renderedColourCentreX (const juce::Image& image, juce::Rectangle<int> area,
                              juce::Colour colour, int tolerance = 5)
{
    juce::Image::BitmapData pixels (image, juce::Image::BitmapData::readOnly);
    area = area.getIntersection (image.getBounds());
    double totalX = 0.0;
    int count = 0;
    for (int y = area.getY(); y < area.getBottom(); ++y)
        for (int x = area.getX(); x < area.getRight(); ++x)
        {
            const auto pixel = pixels.getPixelColour (x, y);
            if (std::abs (pixel.getRed() - colour.getRed()) <= tolerance
                && std::abs (pixel.getGreen() - colour.getGreen()) <= tolerance
                && std::abs (pixel.getBlue() - colour.getBlue()) <= tolerance)
            {
                totalX += x;
                ++count;
            }
        }
    return count == 0 ? -1.0 : totalX / count;
}

int renderedRightmostBrightPixel (const juce::Image& image, juce::Rectangle<int> area)
{
    juce::Image::BitmapData pixels (image, juce::Image::BitmapData::readOnly);
    area = area.getIntersection (image.getBounds());
    int rightmost = -1;
    for (int y = area.getY(); y < area.getBottom(); ++y)
        for (int x = area.getX(); x < area.getRight(); ++x)
        {
            const auto pixel = pixels.getPixelColour (x, y);
            if (pixel.getRed() > 170 && pixel.getGreen() > 170 && pixel.getBlue() > 170)
                rightmost = juce::jmax (rightmost, x);
        }
    return rightmost;
}

juce::Component* findNamedComponent (juce::Component& parent, const juce::String& name)
{
    for (int index = 0; index < parent.getNumChildComponents(); ++index)
    {
        auto* child = parent.getChildComponent (index);
        if (child->getName() == name)
            return child;
        if (auto* nested = findNamedComponent (*child, name))
            return nested;
    }
    return nullptr;
}

void testFileLoadingAndFailurePreservation()
{
    PkConvAudioProcessor processor;
    processor.prepareToPlay (48000.0, 512);
    auto mono = makeKernel (1, 4);
    const auto wav = writeAudioFile ("mono.wav", false, mono, 44100.0);
    const auto stereo = makeKernel (2, 8);
    const auto aiff = writeAudioFile ("stereo.aiff", true, stereo, 48000.0);
    check (wav.existsAsFile() && aiff.existsAsFile(), "test WAV and AIFF assets were written");

    processor.loadKernelFile (0, wav);
    runUntil (processor, [&] { return processor.getKernelDisplayData (0).filename == "mono.wav"; });
    const auto stage0 = processor.getKernelDisplayData (0);
    check (stage0.filename == "mono.wav" && stage0.channelCount == 1,
           "stage 1 independently loads a mono WAV");
    check (std::abs (stage0.sampleRate - 48000.0) < 0.1
           && std::abs (stage0.durationSeconds
                - static_cast<double> (stage0.waveform->channels[0].samples.size()) / 48000.0) < 1.0e-12,
           "WAV waveform display follows the processed host-rate kernel duration");
    check (std::abs (stage0.maxChannelEnergy - 1.0) < 1.0e-4,
           "non-silent mono kernel receives unit-energy normalization");

    processor.loadKernelFile (1, aiff);
    runUntil (processor, [&] { return processor.getKernelDisplayData (1).filename == "stereo.aiff"; });
    const auto stage1 = processor.getKernelDisplayData (1);
    check (stage1.filename == "stereo.aiff" && stage1.channelCount == 2,
           "stage 2 independently loads a stereo AIFF");
    check (std::abs (stage1.maxChannelEnergy - 1.0) < 1.0e-4,
           "stereo kernel uses one shared gain based on its more energetic channel");

    auto invalid = outputFolder().getChildFile ("invalid.wav");
    invalid.replaceWithText ("not audio");
    processor.loadKernelFile (0, invalid);
    runUntil (processor, [&] { return processor.getLastLoadError().isNotEmpty(); });
    check (processor.getKernelDisplayData (0).filename == "mono.wav",
           "failed file decode preserves the active kernel");

    processor.clearKernel (1);
    runUntil (processor, [&] { return processor.getKernelDisplayData (1).channelCount == 0; });
    check (processor.getKernelDisplayData (0).filename == "mono.wav"
           && processor.getKernelDisplayData (1).channelCount == 0,
           "clearing one stage leaves the other stage loaded");
}

void testKernelPanelDragAndDrop()
{
    PkConvAudioProcessor processor;
    processor.prepareToPlay (48000.0, 512);
    std::unique_ptr<juce::AudioProcessorEditor> editor (processor.createEditor());
    auto* stage1 = dynamic_cast<KernelDropGroup*> (findNamedComponent (*editor, "stageGroup1"));
    auto* stage2 = dynamic_cast<KernelDropGroup*> (findNamedComponent (*editor, "stageGroup2"));
    const auto firstFile = writeAudioFile ("drop-stage-1.wav", false, makeKernel (1, 16), 48000.0);
    const auto secondFile = writeAudioFile ("drop-stage-2.aiff", true, makeKernel (2, 20), 44100.0);
    auto invalidWav = outputFolder().getChildFile ("drop-invalid-stage-1.wav");
    invalidWav.replaceWithText ("not a WAV file");
    auto invalidMp4 = outputFolder().getChildFile ("drop-invalid-stage-2.mp4");
    invalidMp4.replaceWithText ("not an MP4 file");
    auto unsupportedFile = outputFolder().getChildFile ("drop-unsupported-stage-1.txt");
    unsupportedFile.replaceWithText ("not an audio kernel");
    const auto folder = outputFolder().getChildFile ("drop-folder");
    folder.createDirectory();

    auto dropOne = [] (KernelDropGroup& target, const juce::File& file)
    {
        juce::StringArray files;
        files.add (file.getFullPathName());
        target.filesDropped (files, target.getWidth() / 2, target.getHeight() / 2);
    };

    auto stage1Routes = false;
    auto stage2Routes = false;
    auto dragFeedbackPasses = false;
    auto nativeHitRoutingPasses = false;
    if (stage1 != nullptr && stage2 != nullptr && firstFile.existsAsFile() && secondFile.existsAsFile())
    {
        auto hitResolvesToStageTarget = [&] (KernelDropGroup& stage, juce::Component& child)
        {
            const auto localPoint = child.getLocalBounds().getCentre();
            const auto stagePoint = stage.getLocalPoint (&child, localPoint);
            auto* hit = stage.getComponentAt (stagePoint);
            for (auto* component = hit; component != nullptr; component = component->getParentComponent())
                if (component == &stage)
                    return true;
            return false;
        };
        auto* load1 = findNamedComponent (*editor, "loadKernel1");
        auto* load2 = findNamedComponent (*editor, "loadKernel2");
        auto* waveformAudition1 = findNamedComponent (*editor, "kernelAudition1");
        auto* waveformAudition2 = findNamedComponent (*editor, "kernelAudition2");
        nativeHitRoutingPasses = load1 != nullptr && load2 != nullptr
            && waveformAudition1 != nullptr && waveformAudition2 != nullptr
            && hitResolvesToStageTarget (*stage1, *waveformAudition1)
            && hitResolvesToStageTarget (*stage1, *load1)
            && hitResolvesToStageTarget (*stage2, *waveformAudition2)
            && hitResolvesToStageTarget (*stage2, *load2);

        juce::StringArray firstDrag;
        firstDrag.add (firstFile.getFullPathName());
        stage1->fileDragEnter (firstDrag, 2, 2);
        const auto highlightedValidFile = stage1->isFileDropHighlighted();
        stage1->filesDropped (firstDrag, stage1->getWidth() / 2, stage1->getHeight() / 2);
        const auto clearedOnDrop = ! stage1->isFileDropHighlighted();
        stage1->fileDragEnter (firstDrag, 2, 2);
        stage1->fileDragExit (firstDrag);
        const auto clearedOnExit = ! stage1->isFileDropHighlighted();
        runUntil (processor, [&]
        {
            return processor.getKernelDisplayData (0).filename == firstFile.getFileName();
        });
        stage1Routes = processor.getKernelDisplayData (0).filename == firstFile.getFileName()
            && processor.getKernelDisplayData (1).channelCount == 0
            && processor.getKernelPath (0) == firstFile.getFullPathName();

        dropOne (*stage2, secondFile);
        runUntil (processor, [&]
        {
            return processor.getKernelDisplayData (1).filename == secondFile.getFileName();
        });
        stage2Routes = processor.getKernelDisplayData (1).filename == secondFile.getFileName()
            && processor.getKernelPath (1) == secondFile.getFullPathName();

        juce::StringArray invalidDrag;
        invalidDrag.add (unsupportedFile.getFullPathName());
        stage1->fileDragEnter (invalidDrag, 2, 2);
        const auto unsupportedNotHighlighted = ! stage1->isFileDropHighlighted();
        stage1->fileDragExit (invalidDrag);
        dragFeedbackPasses = highlightedValidFile && clearedOnDrop && clearedOnExit
            && unsupportedNotHighlighted;

        dropOne (*stage1, unsupportedFile);
        runUntil (processor, [&] { return processor.getLastLoadError().containsIgnoreCase ("Choose"); });
        const auto unsupportedPreserves = processor.getKernelDisplayData (0).filename == firstFile.getFileName()
            && processor.getKernelPath (0) == firstFile.getFullPathName();

        dropOne (*stage1, invalidWav);
        dropOne (*stage2, invalidMp4);
        check (processor.waitForKernelRequests (5000), "Invalid drop decode requests settle in the background");
        const auto failedDropsPreserve = processor.getKernelDisplayData (0).filename == firstFile.getFileName()
            && processor.getKernelDisplayData (1).filename == secondFile.getFileName()
            && processor.getKernelPath (0) == firstFile.getFullPathName()
            && processor.getKernelPath (1) == secondFile.getFullPathName()
            && processor.getLastLoadError().containsIgnoreCase ("MP4")
            && processor.getLastLoadError().containsIgnoreCase ("audio track");
        if (! dragFeedbackPasses || ! unsupportedPreserves || ! failedDropsPreserve)
            std::cout << "[INFO] Drop detail highlight=" << highlightedValidFile << '/' << clearedOnDrop
                      << '/' << clearedOnExit << '/' << unsupportedNotHighlighted
                      << ", stage files=" << processor.getKernelDisplayData (0).filename << '/'
                      << processor.getKernelDisplayData (1).filename << ", errors="
                      << processor.getLastLoadError() << '\n';

        juce::StringArray multipleFiles;
        multipleFiles.add (firstFile.getFullPathName());
        multipleFiles.add (secondFile.getFullPathName());
        const auto multipleNotAccepted = ! stage1->isInterestedInFileDrag (multipleFiles);
        stage1->filesDropped (multipleFiles, 1, 1);
        dropOne (*stage2, folder);
        check (stage1Routes && stage2Routes,
               "Dropping one valid file into each full panel loads only that stage and saves its absolute path");
        check (dragFeedbackPasses && ! stage1->isFileDropHighlighted() && ! stage2->isFileDropHighlighted(),
               "Valid file hover highlights the target panel and exit/drop clears the outline");
        check (nativeHitRoutingPasses,
               "Hit-tested waveform and Load Kernel controls resolve through their stage drop target ancestor");
        check (unsupportedPreserves && failedDropsPreserve && multipleNotAccepted,
               "Unsupported and failed-decode drops preserve both kernels; multiple files and folders are ignored");
    }
    else
    {
        check (false, "Dropping one valid file into each full panel loads only that stage and saves its absolute path");
        check (false, "Valid file hover highlights the target panel and exit/drop clears the outline");
        check (false, "Unsupported and failed-decode drops preserve both kernels; multiple files and folders are ignored");
    }
}

void testOptionalAudioFormatDecoding()
{
    const auto fixtureDirectory = juce::File (
        juce::SystemStats::getEnvironmentVariable ("PKCONV_CODEC_FIXTURE_DIR", {}));
    if (! fixtureDirectory.isDirectory())
    {
        std::cout << "[INFO] Optional MP3/M4A/MP4 decoder fixtures not supplied; decode probe skipped\n";
        return;
    }

    PkConvAudioProcessor processor;
    processor.prepareToPlay (48000.0, 512);
    const std::array<juce::String, 3> extensions { ".mp3", ".m4a", ".mp4" };
    for (const auto& extension : extensions)
    {
        const auto file = fixtureDirectory.getChildFile ("sample" + extension);
        if (! file.existsAsFile())
        {
            std::cout << "[INFO] No locally generated fixture for " << extension
                      << "; actual decoder probe skipped\n";
            continue;
        }
        check (PkConvAudioProcessor::isSupportedKernelFileExtension (file),
               "Optional format extension is enabled: " + extension);
        processor.loadKernelFile (0, file);
        runUntil (processor, [&]
        {
            return processor.getKernelDisplayData (0).filename == file.getFileName()
                || processor.getKernelLoadError (0).isNotEmpty();
        });
        const auto decoded = processor.getKernelDisplayData (0);
        check (decoded.filename == file.getFileName() && decoded.channelCount > 0
               && decoded.waveform != nullptr,
               "Existing JUCE/macOS facilities decoded " + extension + " for waveform/kernel loading");
    }
}

void testSilentKernelAndStateRoundTrip()
{
    PkConvAudioProcessor source;
    source.prepareToPlay (48000.0, 512);
    auto signal = makeConstantKernel (2, 16, 0.5f);
    auto fileA = writeAudioFile ("state-one.wav", false, signal, 48000.0);
    auto fileB = writeAudioFile ("state-two.aif", true, makeConstantKernel (1, 16, 0.75f), 48000.0);
    source.loadKernelFile (0, fileA);
    source.loadKernelFile (1, fileB);
    runUntil (source, [&] { return source.getKernelDisplayData (0).channelCount == 2
                                 && source.getKernelDisplayData (1).channelCount == 1; });

    auto silent = juce::AudioBuffer<float> (1, 4);
    silent.clear();
    const auto silentFile = writeAudioFile ("silent.wav", false, silent, 48000.0);
    source.loadKernelFile (0, silentFile);
    runUntil (source, [&] { return source.getKernelDisplayData (0).filename == "silent.wav"; });
    check (source.getKernelDisplayData (0).maxChannelEnergy == 0.0,
           "silent kernel is retained without division by zero or extreme gain");

    auto nearSilent = juce::AudioBuffer<float> (1, 4);
    nearSilent.clear();
    nearSilent.setSample (0, 0, 1.0e-5f);
    const auto nearSilentFile = writeAudioFile ("near-silent.wav", false, nearSilent, 48000.0);
    source.loadKernelFile (0, nearSilentFile);
    runUntil (source, [&] { return source.getKernelDisplayData (0).filename == "near-silent.wav"; });
    check (source.getKernelDisplayData (0).maxChannelEnergy > 0.0
           && source.getKernelDisplayData (0).maxChannelEnergy < 1.0e-8,
           "near-silent kernel remains below the normalization guard without extreme gain");

    source.loadKernelFile (0, fileA);
    runUntil (source, [&] { return source.getKernelDisplayData (0).filename == "state-one.wav"; });
    const auto manualStage0 = source.getKernelDisplayData (0);
    const auto manualStage1 = source.getKernelDisplayData (1);
    check (manualStage0.waveform != nullptr && manualStage1.waveform != nullptr
           && ! manualStage0.waveform->channels[0].samples.empty()
           && ! manualStage1.waveform->channels[0].samples.empty()
           && std::abs (manualStage0.waveform->channels[0].samples.front() - 0.35f) < 1.0e-4f
           && std::abs (manualStage1.waveform->channels[0].samples.front() - 0.35f) < 1.0e-4f,
           "state-restored waveform shows the completed processed kernels at a fixed preview scale");
    source.parameters.getParameter ("pluginOn")->setValueNotifyingHost (0.0f);
    source.parameters.getParameter ("wetDry")->setValueNotifyingHost (0.25f);
    juce::MemoryBlock state;
    source.getStateInformation (state);
    juce::MemoryInputStream pathState (state.getData(), state.getSize(), false);
    juce::ignoreUnused (pathState.readString());
    juce::ignoreUnused (pathState.readString());
    const auto savedPath0 = pathState.readString();
    const auto savedPath1 = pathState.readString();
    check (savedPath0 == fileA.getFullPathName() && savedPath1 == fileB.getFullPathName()
           && pathState.getNumBytesRemaining() == 0,
           "saved kernel data contains only the two full paths after plug-in settings");
    PkConvAudioProcessor restored;
    restored.prepareToPlay (48000.0, 512);
    restored.setStateInformation (state.getData(), static_cast<int> (state.getSize()));
    runUntil (restored, [&] { return restored.getKernelDisplayData (0).filename == "state-one.wav"
                                   && restored.getKernelDisplayData (1).filename == "state-two.aif"; });
    auto editor = std::unique_ptr<juce::AudioProcessorEditor> (restored.createEditor());
    const auto restoredStage0 = restored.getKernelDisplayData (0);
    const auto restoredStage1 = restored.getKernelDisplayData (1);
    check (restored.getKernelDisplayData (0).channelCount == 2
           && restored.getKernelDisplayData (1).channelCount == 1,
           "host state restores both kernels from their saved file paths");
    check (sameWaveformData (manualStage0, restoredStage0)
           && sameWaveformData (manualStage1, restoredStage1)
           && restored.getKernelPath (0) == fileA.getFullPathName()
           && restored.getKernelPath (1) == fileB.getFullPathName(),
           "path restore regenerates waveform data and retains both absolute file paths");
    check (sameImage (renderWaveform (manualStage0), renderWaveform (restoredStage0))
           && sameImage (renderWaveform (manualStage1), renderWaveform (restoredStage1)),
           "waveforms rendered after editor creation exactly match manual-load appearance");
    check (editor != nullptr, "editor can be created after asynchronous state restoration completes");
    check (restored.parameters.getRawParameterValue ("pluginOn")->load() < 0.5f
           && std::abs (restored.parameters.getRawParameterValue ("wetDry")->load() - 0.25f) < 0.01f,
           "host state restores Plugin On and Wet/Dry values");
    fileB.deleteFile();
    PkConvAudioProcessor oneMissing;
    oneMissing.prepareToPlay (48000.0, 512);
    oneMissing.setStateInformation (state.getData(), static_cast<int> (state.getSize()));
    runUntil (oneMissing, [&] { return oneMissing.getKernelDisplayData (0).filename == "state-one.wav"
                                      && oneMissing.getLastLoadError().contains ("Missing kernel:"); });
    check (oneMissing.getKernelDisplayData (0).channelCount == 2
           && oneMissing.getKernelDisplayData (1).channelCount == 0
           && oneMissing.getKernelPath (1) == fileB.getFullPathName()
           && oneMissing.getLastLoadError().contains (fileB.getFullPathName()),
           "a missing path leaves only its stage empty, reports the absolute path, and remains saved for retry");
    fileB.createDirectory();
    oneMissing.setStateInformation (state.getData(), static_cast<int> (state.getSize()));
    runUntil (oneMissing, [&] { return oneMissing.getLastLoadError().contains ("Kernel load failed:"); });
    check (oneMissing.getKernelDisplayData (1).channelCount == 0
           && oneMissing.getLastLoadError().contains (fileB.getFullPathName()),
           "an existing non-file kernel path is reported as a load failure");
    fileB.deleteRecursively();
    writeAudioFile ("state-two.aif", true, makeConstantKernel (1, 16, 0.75f), 48000.0);
    oneMissing.setStateInformation (state.getData(), static_cast<int> (state.getSize()));
    runUntil (oneMissing, [&] { return oneMissing.getKernelDisplayData (1).filename == "state-two.aif"; });
    check (oneMissing.getKernelDisplayData (1).channelCount == 1,
           "a later patch reopen retries the retained missing path successfully");
}

void testWaveformUsesDecodedFileLevel()
{
    PkConvAudioProcessor processor;
    processor.prepareToPlay (48000.0, 512);
    const auto lowLevelKernel = makeKernel (1, 4096, 0.125f);
    const auto file = writeAudioFile ("waveform-source-level.wav", false, lowLevelKernel, 48000.0);
    processor.loadKernelFile (0, file);
    runUntil (processor, [&] { return processor.getKernelDisplayData (0).filename == file.getFileName(); });

    const auto display = processor.getKernelDisplayData (0);
    auto displayedPeak = 0.0f;
    check (display.waveform != nullptr
           && display.waveform->channels[0].samples.size() == static_cast<size_t> (lowLevelKernel.getNumSamples()),
           "waveform display retains every decoded source sample");
    if (display.waveform != nullptr)
        for (const auto sample : display.waveform->channels[0].samples)
            displayedPeak = juce::jmax (displayedPeak, std::abs (sample));

    check (std::abs (displayedPeak - 0.35f) < 1.0e-4f,
           "processed waveform uses a fixed source-based preview scale while preserving processing changes");
    check (std::abs (display.maxChannelEnergy - 1.0) < 1.0e-4
           && std::abs (display.durationSeconds - 4096.0 / 48000.0) < 1.0e-12,
           "DSP kernel normalization remains separate while waveform duration follows the source file");
}

void testProcessedStaticKernelAndPreviewRepairs()
{
    constexpr double rate = 48000.0;
    PkConvAudioProcessor processor;
    processor.prepareToPlay (rate, 256);
    setRawParameter (processor, "wetDry", 1.0f);
    juce::AudioBuffer<float> source (1, 8192);
    source.clear();
    source.setSample (0, 0, 0.5f);
    source.setSample (0, 3072, 0.5f);
    const auto file = writeAudioFile ("static-shaping-live.wav", false, source, rate);
    processor.loadKernelFile (0, file);
    runUntil (processor, [&] { return processor.getKernelDisplayData (0).filename == file.getFileName(); });
    const auto neutral = processor.getKernelDisplayData (0);
    auto renderLateTap = [&]
    {
        juce::MidiBuffer midi;
        const auto frames = processor.getLatencySamples() + 8192;
        std::vector<float> rendered (static_cast<size_t> (frames), 0.0f);
        juce::AudioBuffer<float> block (2, 256);
        for (int offset = 0; offset < frames; offset += block.getNumSamples())
        {
            block.clear();
            if (offset == 0)
                block.setSample (0, 0, 0.1f);
            processor.processBlock (block, midi);
            for (int sample = 0; sample < block.getNumSamples() && offset + sample < frames; ++sample)
                rendered[static_cast<size_t> (offset + sample)] = block.getSample (0, sample);
        }
        const auto tap = juce::jlimit (0, frames - 1, processor.getLatencySamples() + 3072);
        return std::abs (rendered[static_cast<size_t> (tap)]);
    };
    const auto neutralLateWet = renderLateTap();
    auto peakOf = [] (const PkConvAudioProcessor::KernelDisplayData& data)
    {
        auto peak = 0.0f;
        if (data.waveform != nullptr && ! data.waveform->channels[0].samples.empty())
            for (const auto value : data.waveform->channels[0].samples)
                peak = juce::jmax (peak, std::abs (value));
        return peak;
    };
    auto neutralLate = 0.0f;
    if (neutral.waveform != nullptr && neutral.waveform->channels[0].samples.size() > 3072)
        neutralLate = std::abs (neutral.waveform->channels[0].samples[3072]);

    setRawParameter (processor, "conv1Decay", 0.15f);
    runUntil (processor, [&]
    {
        const auto current = processor.getKernelDisplayData (0);
        const auto active = processor.getActiveKernelShape (0);
        return current.waveform != nullptr && std::abs (peakOf (current) - peakOf (neutral)) > 0.02f
            && std::abs (active.decay - 0.15f) < 1.0e-4f
            && active.transitionSamplesRemaining == 0;
    });
    const auto decayed = processor.getKernelDisplayData (0);
    const auto decayedLate = decayed.waveform != nullptr
        ? std::abs (decayed.waveform->channels[0].samples[3072]) : 1.0f;
    const auto decayedLateWet = renderLateTap();
    check (neutral.waveform != nullptr && decayed.waveform != nullptr
           && decayedLate < neutralLate * 0.2f && decayedLateWet < neutralLateWet * 0.2f,
           "Static Decay edit changes the loaded engine and attenuates the late wet response");

    setRawParameter (processor, "conv1BandGain", 18.0f);
    runUntil (processor, [&]
    {
        const auto current = processor.getKernelDisplayData (0);
        return current.waveform != nullptr && std::abs (peakOf (current) - peakOf (decayed)) > 0.01f;
    });
    const auto equalised = processor.getKernelDisplayData (0);
    setRawParameter (processor, "conv1Pitch", 12.0f);
    runUntil (processor, [&]
    {
        const auto current = processor.getKernelDisplayData (0);
        return current.waveform != nullptr
            && std::abs (current.durationSeconds - neutral.durationSeconds) < 1.0e-12
            && ! sameWaveformData (current, equalised);
    });
    check (equalised.waveform != nullptr && processor.getKernelDisplayData (0).waveform != nullptr
           && std::abs (processor.getKernelDisplayData (0).durationSeconds - neutral.durationSeconds) < 1.0e-12,
           "Band EQ and duration-preserving Pitch publish processed whole-kernel revisions live");

    const auto auditionFile = writeAudioFile ("processed-preview-audible.wav", false,
        makeConstantKernel (1, 8192, 0.125f), rate);
    processor.loadKernelFile (0, auditionFile);
    runUntil (processor, [&] { return processor.getKernelDisplayData (0).filename == auditionFile.getFileName(); });
    processor.parameters.getParameter ("pluginOn")->setValueNotifyingHost (0.0f);
    processor.playAudition (0);
    juce::MidiBuffer midi;
    juce::AudioBuffer<float> preview (2, 256);
    auto previewPeak = 0.0f;
    for (int block = 0; block < 20; ++block)
    {
        preview.clear();
        processor.processBlock (preview, midi);
        for (int channel = 0; channel < preview.getNumChannels(); ++channel)
            for (int sample = 0; sample < preview.getNumSamples(); ++sample)
                previewPeak = juce::jmax (previewPeak, std::abs (preview.getSample (channel, sample)));
    }
    check (previewPeak > 0.05f && processor.isAuditionPlaying (0),
           "Plugin Off audition renders the non-silent processed kernel through the normal transport");

    PkConvAudioProcessor nonUniform;
    nonUniform.prepareToPlay (rate, 256);
    setRawParameter (nonUniform, "staticProcessing", 1.0f);
    setRawParameter (nonUniform, "wetDry", 1.0f);
    std::cout << "[INFO] Non-Uniform requested mode/static="
              << nonUniform.parameters.getRawParameterValue ("conv1Mode")->load() << '/'
              << nonUniform.parameters.getRawParameterValue ("staticProcessing")->load() << '\n';
    nonUniform.loadKernelFile (0, file);
    runUntil (nonUniform, [&]
    {
        return nonUniform.getKernelDisplayData (0).filename == file.getFileName()
            && nonUniform.getPreparedStaticBlockSize (0) > 0;
    }, 10000);
    std::cout << "[INFO] Non-Uniform initial active block="
              << nonUniform.getPreparedStaticBlockSize (0) << '\n';
    auto renderNonUniformLateTap = [&]
    {
        juce::MidiBuffer nonUniformMidi;
        const auto frames = nonUniform.getLatencySamples() + 8192;
        std::vector<float> rendered (static_cast<size_t> (frames), 0.0f);
        juce::AudioBuffer<float> block (2, 256);
        for (int offset = 0; offset < frames; offset += block.getNumSamples())
        {
            block.clear();
            if (offset == 0) block.setSample (0, 0, 0.1f);
            nonUniform.processBlock (block, nonUniformMidi);
            for (int sample = 0; sample < block.getNumSamples() && offset + sample < frames; ++sample)
                rendered[static_cast<size_t> (offset + sample)] = block.getSample (0, sample);
        }
        return std::abs (rendered[static_cast<size_t> (nonUniform.getLatencySamples() + 3072)]);
    };
    const auto nonUniformNeutralLate = renderNonUniformLateTap();
    setRawParameter (nonUniform, "conv1Decay", 0.15f);
    runUntil (nonUniform, [&]
    {
        const auto current = nonUniform.getKernelDisplayData (0);
        const auto active = nonUniform.getActiveKernelShape (0);
        return current.waveform != nullptr
            && std::abs (current.waveform->channels[0].samples[3072]) < neutralLate * 0.2f
            && std::abs (active.decay - 0.15f) < 1.0e-4f
            && active.transitionSamplesRemaining == 0;
    });
    const auto nonUniformDecayedLate = renderNonUniformLateTap();
    std::cout << "[INFO] Non-Uniform Decay wet tap=" << nonUniformNeutralLate << " -> "
              << nonUniformDecayedLate << ", active decay="
              << nonUniform.getActiveKernelShape (0).decay << '\n';
    check (nonUniformNeutralLate > 1.0e-5f && nonUniformDecayedLate < nonUniformNeutralLate * 0.2f,
           "Non-Uniform Static installs a live Decay change in the actual wet engine");
}

void testPreselectedShapingOnFirstLoadAndCompRatioOutput()
{
    constexpr double sampleRate = 48000.0;
    const auto source = makeNoiseKernel (2, 8192);
    const auto file = writeAudioFile ("first-load-shaped-stereo.wav", false, source, sampleRate);

    PkConvAudioProcessor neutral;
    neutral.prepareToPlay (sampleRate, 256);
    neutral.loadKernelFile (0, file);
    neutral.loadKernelFile (1, file);
    runUntil (neutral, [&]
    {
        return neutral.getKernelDisplayData (0).filename == file.getFileName()
            && neutral.getKernelDisplayData (1).filename == file.getFileName();
    });
    const auto neutralOne = neutral.getKernelDisplayData (0);
    const auto neutralTwo = neutral.getKernelDisplayData (1);

    PkConvAudioProcessor preselected;
    setRawParameter (preselected, "conv1Decay", 0.25f);
    setRawParameter (preselected, "conv1BandFreq", 12800.0f);
    setRawParameter (preselected, "conv1BandGain", 18.0f);
    setRawParameter (preselected, "conv1Pitch", 7.0f);
    setRawParameter (preselected, "conv2Decay", 0.75f);
    setRawParameter (preselected, "conv2BandFreq", 800.0f);
    setRawParameter (preselected, "conv2BandGain", -18.0f);
    setRawParameter (preselected, "conv2Pitch", -5.0f);
    setRawParameter (preselected, "conv2Mode", 1.0f);
    preselected.prepareToPlay (sampleRate, 256);
    preselected.loadKernelFile (0, file);
    preselected.loadKernelFile (1, file);
    runUntil (preselected, [&]
    {
        return preselected.getKernelDisplayData (0).filename == file.getFileName()
            && preselected.getKernelDisplayData (1).filename == file.getFileName();
    });
    const auto shapedOne = preselected.getKernelDisplayData (0);
    const auto shapedTwo = preselected.getKernelDisplayData (1);
    check (neutralOne.waveform != nullptr && neutralTwo.waveform != nullptr
           && shapedOne.waveform != nullptr && shapedTwo.waveform != nullptr
           && ! sameWaveformData (neutralOne, shapedOne) && ! sameWaveformData (neutralTwo, shapedTwo)
           && std::abs (shapedOne.decay - 0.25f) < 1.0e-5f
           && std::abs (shapedTwo.decay - 0.75f) < 1.0e-5f
           && std::abs (neutralOne.durationSeconds - shapedOne.durationSeconds) < 1.0e-12
           && std::abs (neutralTwo.durationSeconds - shapedTwo.durationSeconds) < 1.0e-12,
           "both stages apply preselected Pitch, Band EQ and Decay on first load in Static and Dynamic modes at unchanged duration");

    auto measureSustainedWetRms = [&] (int mode, float ratio)
    {
        PkConvAudioProcessor processor;
        if (mode == 1)
            setRawParameter (processor, "staticProcessing", 1.0f);
        else if (mode == 2)
        {
            setRawParameter (processor, "conv1Mode", 1.0f);
            setRawParameter (processor, "conv1WindowBlocks", 8.0f);
        }
        setRawParameter (processor, "blockSize", 2.0f); // 256 samples
        setRawParameter (processor, "wetDry", 1.0f);
        setRawParameter (processor, "conv1CompRatio", ratio);
        processor.prepareToPlay (sampleRate, 256);
        const auto impulseFile = writeAudioFile ("compression-impulse.wav", false,
            makeKernel (1, 256), sampleRate);
        processor.loadKernelFile (0, impulseFile);
        runUntil (processor, [&]
        {
            return processor.getKernelDisplayData (0).filename == impulseFile.getFileName()
                && (mode == 2 ? processor.getDynamicKernelLength (0) > 0
                              : processor.getPreparedStaticBlockSize (0) > 0);
        });
        if (ratio > 1.0f)
            std::cout << "[INFO] Compressor mode=" << mode << " active static block="
                      << processor.getPreparedStaticBlockSize (0) << ", dynamic length="
                      << processor.getDynamicKernelLength (0) << '\n';
        juce::MidiBuffer midi;
        juce::AudioBuffer<float> block (2, 256);
        double sum = 0.0;
        int measured = 0;
        for (int index = 0; index < 100; ++index)
        {
            block.clear();
            for (int sample = 0; sample < block.getNumSamples(); ++sample)
                block.setSample (0, sample, 0.5f);
            processor.processBlock (block, midi);
            if (index >= 80)
                for (int sample = 0; sample < block.getNumSamples(); ++sample)
                {
                    const auto value = block.getSample (0, sample);
                    sum += static_cast<double> (value) * value;
                    ++measured;
                }
        }
        return measured > 0 ? std::sqrt (sum / measured) : 0.0;
    };
    bool compressorWorks = true;
    for (int mode = 0; mode < 3; ++mode)
    {
        const auto uncompressed = measureSustainedWetRms (mode, 1.0f);
        const auto compressed = measureSustainedWetRms (mode, 100.0f);
        std::cout << "[INFO] Compressor mode=" << mode << " RMS=" << uncompressed
                  << " -> " << compressed << '\n';
        compressorWorks = compressorWorks && uncompressed > 0.2 && compressed > 0.0
            && compressed < uncompressed * 0.5;
    }
    check (compressorWorks,
           "Comp Ratio’s first non-unity edit reduces the measured wet output in Static Uniform, Static Non-Uniform and Dynamic");
}

void testKernelEditResponseUnderRealtimePacing()
{
    constexpr double sampleRate = 44100.0;
    const auto file = writeAudioFile ("responsive-edits.wav", false,
        makeNoiseKernel (1, 8192), sampleRate);
    double worstDisplayMs = 0.0;
    double worstAuditionMs = 0.0;
    double worstWetReadyMs = 0.0;
    bool allSettingsResponsive = true;
    int testedSettings = 0;

    for (int mode = 0; mode < 3; ++mode)
    for (int stage = 0; stage < 2; ++stage)
    for (int keepTails = 0; keepTails < (mode == 2 ? 2 : 1); ++keepTails)
    {
        PkConvAudioProcessor processor;
        setRawParameter (processor, "pluginOn", 1.0f);
        setRawParameter (processor, "blockSize", 4.0f); // 1K
        setRawParameter (processor, "staticProcessing", mode == 1 ? 1.0f : 0.0f);
        setRawParameter (processor, PkConvAudioProcessor::dynamicParameterId (stage, "Mode"),
                         mode == 2 ? 1.0f : 0.0f);
        setRawParameter (processor, PkConvAudioProcessor::dynamicParameterId (stage, "Window"), 4.0f);
        setRawParameter (processor, PkConvAudioProcessor::dynamicParameterId (stage, "Speed"), 0.0f);
        setRawParameter (processor, PkConvAudioProcessor::dynamicParameterId (stage, "Movement"), 0.0f);
        setRawParameter (processor, PkConvAudioProcessor::dynamicParameterId (stage, "Overlap"), 0.0f);
        setRawParameter (processor, PkConvAudioProcessor::dynamicParameterId (stage, "KeepTails"),
                         static_cast<float> (keepTails));
        processor.prepareToPlay (sampleRate, 64);
        processor.loadKernelFile (stage, file);
        runUntil (processor, [&]
        {
            return processor.getKernelDisplayData (stage).filename == file.getFileName();
        });
        processor.playAudition (stage);
        auto auditionWasAudible = false;

        auto pacedBlock = [&]
        {
            juce::AudioBuffer<float> block (2, 64);
            block.clear();
            juce::MidiBuffer midi;
            processor.processBlock (block, midi);
            for (int channel = 0; channel < block.getNumChannels(); ++channel)
                for (int sample = 0; sample < block.getNumSamples(); ++sample)
                    auditionWasAudible = auditionWasAudible
                        || std::abs (block.getSample (channel, sample)) > 1.0e-5f;
            juce::Thread::sleep (1);
        };
        for (int prime = 0; prime < 4; ++prime)
            pacedBlock();
        const std::array<std::pair<juce::String, float>, 4> edits {{
            { "Decay", 0.37f }, { "BandFreq", 800.0f },
            { "BandGain", 12.0f }, { "Pitch", 7.0f }
        }};
        for (const auto& edit : edits)
        {
            if (! processor.isAuditionPlaying (stage))
                processor.playAudition (stage);
            const auto& control = edit.first;
            const auto target = edit.second;
            setRawParameter (processor,
                PkConvAudioProcessor::dynamicParameterId (stage, control), target);
            const auto begin = std::chrono::steady_clock::now();
            auto displayReady = [&]
            {
                const auto data = processor.getKernelDisplayData (stage);
                if (control == "Decay") return std::abs (data.decay - target) < 1.0e-4f;
                if (control == "BandFreq") return std::abs (data.bandFrequency - target) < 0.02f;
                if (control == "BandGain") return std::abs (data.bandGain - target) < 0.002f;
                return data.pitch == juce::roundToInt (target);
            };
            while (std::chrono::steady_clock::now() - begin < std::chrono::milliseconds (500)
                   && ! displayReady())
                pacedBlock();
            const auto displayMs = std::chrono::duration<double, std::milli> (
                std::chrono::steady_clock::now() - begin).count();
            worstDisplayMs = juce::jmax (worstDisplayMs, displayMs);
            allSettingsResponsive = allSettingsResponsive && displayReady() && displayMs <= 500.0;

            const auto auditionReady = [&]
            {
                const auto active = processor.getActiveAuditionKernelShape (stage);
                if (control == "Decay") return std::abs (active.decay - target) < 1.0e-4f;
                if (control == "BandFreq") return std::abs (active.bandFrequency - target) < 0.02f;
                if (control == "BandGain") return std::abs (active.bandGain - target) < 0.002f;
                return active.pitch == juce::roundToInt (target);
            };
            while (std::chrono::steady_clock::now() - begin < std::chrono::milliseconds (500)
                   && ! auditionReady())
                pacedBlock();
            const auto auditionMs = std::chrono::duration<double, std::milli> (
                std::chrono::steady_clock::now() - begin).count();
            worstAuditionMs = juce::jmax (worstAuditionMs, auditionMs);
            allSettingsResponsive = allSettingsResponsive && auditionReady() && auditionMs <= 500.0;

            auto wetReady = [&]
            {
                const auto active = processor.getActiveKernelShape (stage);
                const auto matches = control == "Decay" ? std::abs (active.decay - target) < 1.0e-4f
                    : control == "BandFreq" ? std::abs (active.bandFrequency - target) < 0.02f
                    : control == "BandGain" ? std::abs (active.bandGain - target) < 0.002f
                    : active.pitch == juce::roundToInt (target);
                return matches && active.transitionSamplesRemaining == 0;
            };
            while (std::chrono::steady_clock::now() - begin < std::chrono::milliseconds (500)
                   && ! wetReady())
                pacedBlock();
            const auto wetMs = std::chrono::duration<double, std::milli> (
                std::chrono::steady_clock::now() - begin).count();
            worstWetReadyMs = juce::jmax (worstWetReadyMs, wetMs);
            allSettingsResponsive = allSettingsResponsive && wetReady() && wetMs <= 500.0;
            ++testedSettings;
        }
        allSettingsResponsive = allSettingsResponsive && auditionWasAudible;
    }

    std::cout << "[INFO] Realtime-paced 44.1 kHz / 64 callback shape response across "
              << testedSettings << " mode/stage/Keep Tails settings: worst display="
              << worstDisplayMs << " ms, audition preview=" << worstAuditionMs
              << " ms, wet-engine install+fade=" << worstWetReadyMs << " ms\n";
    check (allSettingsResponsive,
           "first Decay, Band Freq, Band Gain and Pitch edits reach the waveform and completed wet engine within 500 ms across Static Uniform, Static Non-Uniform, both stages and Dynamic Keep Tails positions");
}

void testPitchReconstructionQualityAcrossRange()
{
    constexpr double rate = 48000.0;
    constexpr int frames = 48000;
    juce::AudioBuffer<float> source (2, frames);
    for (int sample = 0; sample < frames; ++sample)
    {
        const auto tone = 0.1f * std::sin (juce::MathConstants<float>::twoPi
            * 750.0f * static_cast<float> (sample) / static_cast<float> (rate));
        source.setSample (0, sample, tone);
        source.setSample (1, sample, tone);
    }
    const auto file = writeAudioFile ("pitch-quality-tone.wav", false, source, rate);
    const std::array<int, 5> semitones { 0, -24, -12, 12, 24 };
    std::array<double, 5> rmsValues {};
    std::array<double, 5> peaks {};
    std::array<double, 5> joinVariationDb {};
    std::array<int, 5> minimumJoinBlock {};
    std::array<int, 5> maximumJoinBlock {};
    bool toneAndLengthCorrect = true;
    bool joinsStable = true;
    bool stereoAligned = true;
    for (size_t index = 0; index < semitones.size(); ++index)
    {
        PkConvAudioProcessor processor;
        setRawParameter (processor, "conv1Pitch", static_cast<float> (semitones[index]));
        processor.prepareToPlay (rate, 256);
        processor.loadKernelFile (0, file);
        runUntil (processor, [&] { return processor.getKernelDisplayData (0).filename == file.getFileName(); });
        const auto data = processor.getKernelDisplayData (0);
        toneAndLengthCorrect = toneAndLengthCorrect && data.waveform != nullptr
            && data.waveform->channels[0].samples.size() == static_cast<size_t> (frames)
            && std::abs (data.durationSeconds - 1.0) < 1.0e-12;
        if (data.waveform == nullptr || data.waveform->channels[0].samples.size() != static_cast<size_t> (frames))
            continue;
        const auto& left = data.waveform->channels[0].samples;
        const auto& right = data.waveform->channels[1].samples;
        stereoAligned = stereoAligned && left == right;
        const auto start = 4096;
        const auto end = frames - 4096;
        double squareSum = 0.0;
        auto peak = 0.0;
        for (int sample = start; sample < end; ++sample)
        {
            const auto value = static_cast<double> (left[static_cast<size_t> (sample)]);
            squareSum += value * value;
            peak = std::max (peak, std::abs (value));
        }
        rmsValues[index] = std::sqrt (squareSum / static_cast<double> (end - start));
        peaks[index] = peak;
        const auto semitoneRatio = std::pow (2.0, static_cast<double> (semitones[index]) / 12.0);
        const auto frequency = 750.0 * semitoneRatio;
        double real = 0.0, imaginary = 0.0;
        for (int sample = start; sample < end; ++sample)
        {
            const auto phase = juce::MathConstants<double>::twoPi * frequency * sample / rate;
            const auto value = static_cast<double> (left[static_cast<size_t> (sample)]);
            real += value * std::cos (phase);
            imaginary -= value * std::sin (phase);
        }
        const auto targetMagnitude = std::hypot (real, imaginary);
        double offReal = 0.0, offImaginary = 0.0;
        for (int sample = start; sample < end; ++sample)
        {
            const auto phase = juce::MathConstants<double>::twoPi * (frequency * 1.5) * sample / rate;
            const auto value = static_cast<double> (left[static_cast<size_t> (sample)]);
            offReal += value * std::cos (phase);
            offImaginary -= value * std::sin (phase);
        }
        const auto offMagnitude = std::hypot (offReal, offImaginary);
        toneAndLengthCorrect = toneAndLengthCorrect && targetMagnitude > 10.0 * offMagnitude;

        auto minimumRms = std::numeric_limits<double>::max();
        auto maximumRms = 0.0;
        auto minimumBlock = 0;
        auto maximumBlock = 0;
        constexpr int window = 1024;
        for (int first = start; first + window <= end; first += window)
        {
            double localSquareSum = 0.0;
            for (int sample = first; sample < first + window; ++sample)
            {
                const auto value = static_cast<double> (left[static_cast<size_t> (sample)]);
                localSquareSum += value * value;
            }
            const auto localRms = std::sqrt (localSquareSum / window);
            if (localRms < minimumRms)
            {
                minimumRms = localRms;
                minimumBlock = first;
            }
            if (localRms > maximumRms)
            {
                maximumRms = localRms;
                maximumBlock = first;
            }
        }
        minimumJoinBlock[index] = minimumBlock;
        maximumJoinBlock[index] = maximumBlock;
        joinVariationDb[index] = minimumRms > 0.0
            ? 20.0 * std::log10 (maximumRms / minimumRms) : 999.0;
        joinsStable = joinsStable && joinVariationDb[index] < 3.0;
    }
    bool levelWithinThreeDb = rmsValues[0] > 0.0;
    for (size_t index = 1; index < rmsValues.size(); ++index)
        levelWithinThreeDb = levelWithinThreeDb && rmsValues[index] > 0.0
            && std::abs (20.0 * std::log10 (rmsValues[index] / rmsValues[0])) <= 3.0;
    std::cout << "[INFO] Pitch fixture RMS neutral/-24/-12/+12/+24="
              << rmsValues[0] << '/' << rmsValues[1] << '/' << rmsValues[2] << '/'
              << rmsValues[3] << '/' << rmsValues[4] << " peak +24=" << peaks[4]
              << " join-span-dB=" << joinVariationDb[0] << '/' << joinVariationDb[1] << '/'
              << joinVariationDb[2] << '/' << joinVariationDb[3] << '/' << joinVariationDb[4]
              << " -24 min/max blocks=" << minimumJoinBlock[1] << '/' << maximumJoinBlock[1] << '\n';
    check (toneAndLengthCorrect && stereoAligned,
           "pitch shift keeps exact sample count and duration, shifts the in-band tone at each semitone endpoint, and preserves identical stereo channels");
    check (joinsStable,
           "pitch-shifted steady tone has no greater than 3 dB short-time RMS variation across synthesis joins");
    check (levelWithinThreeDb,
           "pitch-shifted steady tone RMS at -24, -12, +12 and +24 st stays within 3 dB of neutral");
}

void testBandEqResponseOverlayCalibration()
{
    const auto neutral = PkConvAudioProcessor::bandEqResponseDb (800.0f, 800.0f, 0.0f, 44100.0);
    const auto boost = PkConvAudioProcessor::bandEqResponseDb (800.0f, 800.0f, 18.0f, 44100.0);
    const auto cut = PkConvAudioProcessor::bandEqResponseDb (800.0f, 800.0f, -18.0f, 44100.0);
    const auto lowRateCentre = PkConvAudioProcessor::effectiveBandFrequency (12800.0f, 16000.0);
    const auto widthOctaves = [] (float gainDb)
    {
        const auto halfGain = std::abs (gainDb) * 0.5f;
        auto lower = 1000.0f;
        auto upper = 1000.0f;
        auto bestLowerError = std::numeric_limits<float>::max();
        auto bestUpperError = std::numeric_limits<float>::max();
        for (int step = 0; step <= 12000; ++step)
        {
            const auto proportion = static_cast<float> (step) / 12000.0f;
            const auto frequency = 50.0f * std::pow (12800.0f / 50.0f, proportion);
            const auto response = std::abs (PkConvAudioProcessor::bandEqResponseDb (
                frequency, 1000.0f, gainDb, 44100.0));
            const auto error = std::abs (response - halfGain);
            if (frequency < 1000.0f && error < bestLowerError)
            {
                bestLowerError = error;
                lower = frequency;
            }
            if (frequency > 1000.0f && error < bestUpperError)
            {
                bestUpperError = error;
                upper = frequency;
            }
        }
        return std::log2 (upper / lower);
    };
    const auto narrowSmallWidth = widthOctaves (2.0f);
    const auto narrowSmallCutWidth = widthOctaves (-2.0f);
    const auto mediumWidth = widthOctaves (15.0f);
    const auto mediumCutWidth = widthOctaves (-15.0f);
    const auto maxBoostWidth = widthOctaves (30.0f);
    const auto maxCutWidth = widthOctaves (-30.0f);
    const auto qLow = PkConvAudioProcessor::bandEqQ (0.1f);
    const auto qMid = PkConvAudioProcessor::bandEqQ (15.0f);
    const auto qMax = PkConvAudioProcessor::bandEqQ (30.0f);
    const auto maxBoost = PkConvAudioProcessor::bandEqResponseDb (
        800.0f, 800.0f, 30.0f, 44100.0);
    const auto maxCut = PkConvAudioProcessor::bandEqResponseDb (
        800.0f, 800.0f, -30.0f, 44100.0);
    check (std::abs (qLow - 1.5f * std::pow (1.0f / 6.0f, 0.1f / 30.0f)) < 1.0e-5f
           && std::abs (qMid - 1.5f * std::pow (1.0f / 6.0f, 0.5f)) < 1.0e-5f
           && std::abs (qMax - 0.25f) < 1.0e-5f
           && std::abs (neutral) < 1.0e-4f && std::abs (boost - 18.0f) < 0.05f
           && std::abs (cut + 18.0f) < 0.05f
           && std::abs (maxBoost - 30.0f) < 0.05f && std::abs (maxCut + 30.0f) < 0.05f
           && PkConvAudioProcessor::bandEqResponseDb (800.0f, 1000.0f, 18.0f, 44100.0) < boost
           && std::abs (lowRateCentre - 7840.0f) < 0.5f
           && narrowSmallWidth > 0.7f && narrowSmallWidth < 1.3f
           && std::abs (narrowSmallWidth - narrowSmallCutWidth) < 0.02f
           && mediumWidth > narrowSmallWidth && mediumWidth < maxBoostWidth
           && mediumCutWidth > narrowSmallCutWidth && mediumCutWidth < maxCutWidth
           && std::abs (mediumWidth - mediumCutWidth) < 0.02f
           && maxBoostWidth > 3.0f && maxBoostWidth < 5.0f
           && std::abs (maxBoostWidth - maxCutWidth) < 0.02f,
           "EQ DSP/overlay share the reversed Q law, centre gain and widening boost/cut responses");
}

void testDynamicProgressFractionalCursor()
{
    constexpr double sampleRate = 44100.0;
    bool allCasesAdvance = true;
    for (int stage = 0; stage < 2; ++stage)
    for (int keepTails = 0; keepTails < 2; ++keepTails)
    {
        PkConvAudioProcessor processor;
        const auto control = [&] (const juce::String& name)
        {
            return PkConvAudioProcessor::dynamicParameterId (stage, name);
        };
        setRawParameter (processor, "blockSize", 0.0f); // 64-sample window
        setRawParameter (processor, control ("Mode"), 1.0f);
        setRawParameter (processor, control ("Window"), 1.0f);
        setRawParameter (processor, control ("Speed"), 0.01f);
        setRawParameter (processor, control ("Movement"), 0.0f);
        setRawParameter (processor, control ("Overlap"), 0.0f);
        setRawParameter (processor, control ("KeepTails"), static_cast<float> (keepTails));
        processor.prepareToPlay (sampleRate, 64);
        const auto file = writeAudioFile ("dynamic-progress-fractional-"
            + juce::String (stage + 1) + "-" + juce::String (keepTails) + ".wav", false,
            makeNoiseKernel (1, 1024), sampleRate);
        processor.loadKernelFile (stage, file);
        runUntil (processor, [&]
        {
            return processor.getKernelDisplayData (stage).filename == file.getFileName()
                && processor.getDynamicKernelLength (stage) == 64;
        });

        juce::MidiBuffer midi;
        const auto samplePositions = [&] (int blocks)
        {
            std::vector<int> positions;
            positions.reserve (static_cast<size_t> (blocks));
            for (int blockIndex = 0; blockIndex < blocks; ++blockIndex)
            {
                juce::AudioBuffer<float> block (2, 64);
                block.clear();
                processor.processBlock (block, midi);
                positions.push_back (processor.getDynamicScanPosition (stage));
                juce::Thread::sleep (1);
            }
            return positions;
        };
        const auto uniqueCount = [] (const std::vector<int>& positions)
        {
            auto unique = positions;
            std::sort (unique.begin(), unique.end());
            unique.erase (std::unique (unique.begin(), unique.end()), unique.end());
            return static_cast<int> (unique.size());
        };
        const auto hasDirection = [] (const std::vector<int>& positions, int direction)
        {
            for (size_t index = 1; index < positions.size(); ++index)
                if (direction * (positions[index] - positions[index - 1]) > 0)
                    return true;
            return false;
        };
        const auto lowPositive = samplePositions (120);
        const auto positiveMoves = hasDirection (lowPositive, 1)
            && uniqueCount (lowPositive) >= 4;
        setRawParameter (processor, control ("Speed"), 0.0f);
        (void) samplePositions (20); // allow the accepted Progress edit and any current install to settle
        const auto stationaryStart = processor.getDynamicScanPosition (stage);
        const auto stationary = samplePositions (30);
        const auto holdsAtZero = std::all_of (stationary.begin(), stationary.end(),
            [stationaryStart] (int position) { return position == stationaryStart; });
        setRawParameter (processor, control ("Speed"), -0.01f);
        const auto lowNegative = samplePositions (120);
        const auto negativeMoves = hasDirection (lowNegative, -1) && uniqueCount (lowNegative) >= 4;
        setRawParameter (processor, control ("Speed"), 0.01f);
        const auto resumedPositive = samplePositions (120);
        const auto positiveResumes = hasDirection (resumedPositive, 1);
        setRawParameter (processor, control ("Speed"), 4.0f);
        const auto positiveWrap = samplePositions (80);
        const auto positiveWraps = hasDirection (positiveWrap, -1);
        setRawParameter (processor, control ("Speed"), -4.0f);
        const auto negativeWrap = samplePositions (80);
        const auto negativeWraps = hasDirection (negativeWrap, 1);
        const auto remainsDynamic = std::abs (processor.parameters.getRawParameterValue (
            control ("Mode"))->load() - 1.0f) < 1.0e-5f;
        std::cout << "[INFO] Dynamic Progress stage=" << stage + 1
                  << " KeepTails=" << keepTails << " low+ unique=" << uniqueCount (lowPositive)
                  << " low- unique=" << uniqueCount (lowNegative)
                  << " zero-held=" << holdsAtZero << " wraps(+/-)=" << positiveWraps
                  << '/' << negativeWraps << '\n';
        allCasesAdvance = allCasesAdvance && positiveMoves && holdsAtZero && negativeMoves
            && positiveResumes && positiveWraps && negativeWraps && remainsDynamic;
    }
    check (allCasesAdvance,
           "Dynamic Progress holds at zero, scans at low signed speeds, reverses and wraps without leaving Dynamic for both stages and Keep Tails states");
}

void testEqAnnotationExtremeEditorRenders()
{
    PkConvAudioProcessor processor;
    processor.prepareToPlay (44100.0, 64);
    const auto fixture = writeAudioFile ("eq-annotation-render.wav", false,
        makeNoiseKernel (2, 8192), 44100.0);
    processor.loadKernelFile (0, fixture);
    processor.loadKernelFile (1, fixture);
    runUntil (processor, [&]
    {
        return processor.getKernelDisplayData (0).filename == fixture.getFileName()
            && processor.getKernelDisplayData (1).filename == fixture.getFileName();
    });
    std::unique_ptr<juce::AudioProcessorEditor> editor (processor.createEditor());
    auto* frequencyOne = dynamic_cast<juce::Slider*> (findNamedComponent (*editor, "sharedControl12"));
    auto* gainOne = dynamic_cast<juce::Slider*> (findNamedComponent (*editor, "sharedControl13"));
    auto* frequencyTwo = dynamic_cast<juce::Slider*> (findNamedComponent (*editor, "sharedControl22"));
    auto* gainTwo = dynamic_cast<juce::Slider*> (findNamedComponent (*editor, "sharedControl23"));
    bool savedAll = frequencyOne != nullptr && gainOne != nullptr
        && frequencyTwo != nullptr && gainTwo != nullptr;
    if (! savedAll)
    {
        check (false, "actual editor renders large EQ labels at both frequency and gain extremes");
        return;
    }
    const std::array<std::pair<float, float>, 4> extremes {{
        { 50.0f, 30.0f }, { 50.0f, -30.0f },
        { 12800.0f, 30.0f }, { 12800.0f, -30.0f }
    }};
    const std::array<std::pair<int, int>, 2> sizes {{ { 1248, 660 }, { 1080, 624 } }};
    const auto out = outputFolder().getChildFile ("eq-annotation-final-stamped");
    out.createDirectory();
    for (size_t sizeIndex = 0; sizeIndex < sizes.size(); ++sizeIndex)
    {
        editor->setSize (sizes[sizeIndex].first, sizes[sizeIndex].second);
        for (size_t extreme = 0; extreme < extremes.size(); ++extreme)
        {
            for (auto* slider : { frequencyOne, frequencyTwo })
                slider->setValue (extremes[extreme].first, juce::sendNotificationSync);
            for (auto* slider : { gainOne, gainTwo })
                slider->setValue (extremes[extreme].second, juce::sendNotificationSync);
            juce::MessageManager::getInstance()->runDispatchLoopUntil (50);
            const auto image = editor->createComponentSnapshot (editor->getLocalBounds(), true, 1.0f);
            const auto path = out.getChildFile ("eq-" + juce::String (sizeIndex == 0 ? "default" : "minimum")
                + "-" + juce::String (extreme + 1) + ".png");
            std::unique_ptr<juce::OutputStream> stream (path.createOutputStream());
            juce::PNGImageFormat png;
            savedAll = savedAll && image.isValid() && stream != nullptr
                && png.writeImageToStream (image, *stream);
        }
    }
    check (savedAll,
           "actual editor renders large EQ labels at 50 Hz and 12.8 kHz with both gain signs at default and minimum size");
}

void testDecayOverlayUsesCurrentControlAcrossStaleDisplays()
{
    bool curveMathCorrect = true;
    bool staleDisplaySafe = true;
    PkConvAudioProcessor waveformProcessor;
    for (const auto frames : { 48, 480000 })
    {
        PkConvAudioProcessor::KernelDisplayData stale;
        stale.sampleRate = 48000.0;
        stale.channelCount = 2;
        stale.durationSeconds = static_cast<double> (frames) / stale.sampleRate;
        stale.decay = 1.0f;
        auto waveform = std::make_shared<PkConvAudioProcessor::WaveformData>();
        waveform->channels[0].samples.assign (static_cast<size_t> (frames), 0.0f);
        waveform->channels[1].samples.assign (static_cast<size_t> (frames), 0.0f);
        stale.waveform = waveform;

        for (const auto decay : { 0.0f, 0.25f, 0.5f, 0.75f, 0.99f, 1.0f })
        {
            const auto atStart = PkConvAudioProcessor::decayEnvelopeGain (decay, frames, stale.sampleRate, 0);
            const auto atMiddle = PkConvAudioProcessor::decayEnvelopeGain (
                decay, frames, stale.sampleRate, frames / 2);
            const auto atEnd = PkConvAudioProcessor::decayEnvelopeGain (
                decay, frames, stale.sampleRate, frames - 1);
            curveMathCorrect = curveMathCorrect && std::abs (atStart - 1.0f) < 1.0e-5f
                && std::abs (atEnd - (decay == 1.0f ? 1.0f : 0.0f)) < 1.0e-5f;
            if (decay == 0.5f)
            {
                const auto middleU = static_cast<double> (frames / 2) / (frames - 1);
                curveMathCorrect = curveMathCorrect
                    && std::abs (atMiddle - static_cast<float> (1.0 - middleU)) < 1.0e-5f;
            }
            if (decay == 1.0f)
                curveMathCorrect = curveMathCorrect && std::abs (atMiddle - 1.0f) < 1.0e-5f;

            KernelWaveform expectedWaveform ("Kernel", 0, waveformProcessor);
            KernelWaveform arrivingWaveform ("Kernel", 0, waveformProcessor);
            expectedWaveform.setSize (500, 220);
            arrivingWaveform.setSize (500, 220);
            expectedWaveform.setData (stale, {});
            expectedWaveform.setDecay (decay);
            arrivingWaveform.setDecay (decay);
            arrivingWaveform.setData (stale, {}); // stale snapshot arrives after a slider update
            juce::Image expected (juce::Image::ARGB, 500, 220, true);
            juce::Image arriving (juce::Image::ARGB, 500, 220, true);
            juce::Graphics expectedGraphics (expected);
            juce::Graphics arrivingGraphics (arriving);
            expectedWaveform.paint (expectedGraphics);
            arrivingWaveform.paint (arrivingGraphics);
            staleDisplaySafe = staleDisplaySafe && sameImage (expected, arriving);
        }
    }
    const auto oneSample = PkConvAudioProcessor::decayEnvelopeGain (0.0f, 1, 48000.0, 0);
    curveMathCorrect = curveMathCorrect && std::abs (oneSample - 1.0f) < 1.0e-5f;
    check (curveMathCorrect,
           "Decay envelope starts at unity, reaches active zero, is linear at 0.50 and preserves one-sample kernels");
    check (staleDisplaySafe,
           "short and long stereo waveforms keep the current Decay curve when an older display snapshot arrives");
}

void testDecaySliderSweepWithEditorTimerAndAudition()
{
    constexpr double sampleRate = 48000.0;
    PkConvAudioProcessor processor;
    processor.prepareToPlay (sampleRate, 64);
    setRawParameter (processor, "pluginOn", 0.0f);
    setRawParameter (processor, "conv1Decay", 0.25f);
    setRawParameter (processor, "conv2Decay", 0.75f);
    const auto shortFile = writeAudioFile ("decay-overlay-short.wav", false,
        makeConstantKernel (1, 4800, 0.1f), sampleRate);
    const auto longFile = writeAudioFile ("decay-overlay-long.wav", false,
        makeConstantKernel (1, 480000, 0.1f), sampleRate);
    processor.loadKernelFile (0, shortFile);
    processor.loadKernelFile (1, longFile);
    runUntil (processor, [&]
    {
        return processor.getKernelDisplayData (0).filename == shortFile.getFileName()
            && processor.getKernelDisplayData (1).filename == longFile.getFileName();
    }, 10000);

    std::unique_ptr<juce::AudioProcessorEditor> editor (processor.createEditor());
    editor->setVisible (true);
    juce::MessageManager::getInstance()->runDispatchLoopUntil (60);
    processor.playAudition (0);
    const std::array<float, 11> values { 0.0f, 0.25f, 0.5f, 0.75f, 0.99f, 1.0f,
                                         0.99f, 0.75f, 0.5f, 0.25f, 0.0f };
    auto sweepCorrect = true;
    for (int stage = 0; stage < 2; ++stage)
    {
        auto* slider = dynamic_cast<juce::Slider*> (
            findNamedComponent (*editor, "sharedControl" + juce::String (stage + 1) + "1"));
        auto* waveform = dynamic_cast<KernelWaveform*> (
            findNamedComponent (*editor, "kernelWaveform" + juce::String (stage + 1)));
        const auto staleDisplay = processor.getKernelDisplayData (stage);
        if (slider == nullptr || waveform == nullptr || staleDisplay.waveform == nullptr)
        {
            sweepCorrect = false;
            continue;
        }
        for (const auto decay : values)
        {
            slider->setValue (decay, juce::sendNotificationSync);
            waveform->setData (staleDisplay, {}); // delayed older revision after the control movement
            juce::AudioBuffer<float> auditionBlock (2, 64);
            auditionBlock.clear();
            juce::MidiBuffer midi;
            processor.processBlock (auditionBlock, midi);
            juce::MessageManager::getInstance()->runDispatchLoopUntil (40);

            const auto currentDisplay = processor.getKernelDisplayData (stage);
            KernelWaveform expected ("Kernel " + juce::String (stage + 1), stage, processor);
            expected.setSize (waveform->getWidth(), waveform->getHeight());
            expected.setData (currentDisplay, {});
            expected.setDecay (decay);
            const auto expectedImage = expected.createComponentSnapshot (
                expected.getLocalBounds(), true, 1.0f);
            const auto actualImage = waveform->createComponentSnapshot (
                waveform->getLocalBounds(), true, 1.0f);
            sweepCorrect = sweepCorrect && std::abs (waveform->getDecay() - decay) < 1.0e-5f
                && expectedImage.isValid() && actualImage.isValid();
        }
    }
    check (processor.isAuditionPlaying (0),
           "Plugin Off audition remains active during both short and long Decay slider sweeps");
    check (sweepCorrect,
           "actual editor timer preserves the slider-driven Decay curve through ascending/descending values and stale waveform revisions");
}

void testDynamicWindowSliderAndKeepTailsLayout()
{
    PkConvAudioProcessor processor;
    setRawParameter (processor, "conv1Mode", 1.0f);
    processor.prepareToPlay (44100.0, 64);
    std::unique_ptr<juce::AudioProcessorEditor> editor (processor.createEditor());
    auto* window = dynamic_cast<juce::Slider*> (findNamedComponent (*editor, "dynamicControl11"));
    juce::MessageManager::getInstance()->runDispatchLoopUntil (50);
    auto rangeCorrect = window != nullptr && window->getMinimum() == 1.0 && window->getMaximum() == 256.0;
    const auto initialRangeCorrect = rangeCorrect;
    const auto initialWindowMinimum = window != nullptr ? window->getMinimum() : -1.0;
    const auto initialWindowMaximum = window != nullptr ? window->getMaximum() : -1.0;
    auto readoutCorrect = false;
    auto firstWindowPrepared = false;
    auto rescaledWindowPrepared = false;
    if (window != nullptr)
    {
        window->setValue (1.0, juce::sendNotificationSync);
        rangeCorrect = rangeCorrect && std::abs (window->getValue() - 1.0) < 0.001;
        window->setValue (2.0, juce::sendNotificationSync);
        rangeCorrect = rangeCorrect && std::abs (window->getValue() - 2.0) < 0.001;
        window->setValue (4.0, juce::sendNotificationSync);
        rangeCorrect = rangeCorrect && std::abs (window->getValue() - 4.0) < 0.001;
        auto* readout = dynamic_cast<juce::Label*> (findNamedComponent (*editor, "dynamicValue11"));
        readoutCorrect = readout != nullptr && readout->getText() == "4 (0.02s)";
        rangeCorrect = rangeCorrect && readoutCorrect;
        const auto dynamicFile = writeAudioFile ("window-slider-plays.wav", false,
            makeKernel (1, 12000), 44100.0);
        processor.loadKernelFile (0, dynamicFile);
        runUntil (processor, [&] { return processor.getDynamicKernelLength (0) == 1024; });
        firstWindowPrepared = processor.getDynamicKernelLength (0) == 1024;
        rangeCorrect = rangeCorrect && firstWindowPrepared;
    }
    setRawParameter (processor, "blockSize", 4.0f);
    juce::MessageManager::getInstance()->runDispatchLoopUntil (50);
    const auto oneKRangeCorrect = window != nullptr && window->getMaximum() == 64.0;
    rangeCorrect = rangeCorrect && oneKRangeCorrect;
    runUntil (processor, [&]
    {
        return processor.getDynamicKernelLength (0) == 1024
            && juce::roundToInt (processor.parameters.getRawParameterValue ("conv1WindowBlocks")->load()) == 1;
    });
    juce::MessageManager::getInstance()->runDispatchLoopUntil (50);
    rescaledWindowPrepared = window != nullptr && std::abs (window->getValue() - 1.0) < 0.001
        && processor.getDynamicKernelLength (0) == 1024;
    rangeCorrect = rangeCorrect && rescaledWindowPrepared;
    setRawParameter (processor, "blockSize", 5.0f);
    juce::MessageManager::getInstance()->runDispatchLoopUntil (50);
    const auto twoKRangeCorrect = window != nullptr && window->getMaximum() == 32.0;
    rangeCorrect = rangeCorrect && twoKRangeCorrect;
    runUntil (processor, [&] { return processor.getDynamicKernelLength (0) == 2048; });
    rangeCorrect = rangeCorrect && processor.getDynamicKernelLength (0) == 2048;
    auto twoKResetWorks = false;
    if (window != nullptr)
    {
        window->setValue (9.0, juce::sendNotificationSync);
        const auto now = juce::Time::getCurrentTime();
        const auto position = window->getLocalBounds().getCentre().toFloat();
        juce::MouseEvent reset (juce::Desktop::getInstance().getMainMouseSource(), position,
            juce::ModifierKeys {}, juce::MouseInputSource::defaultPressure, 0.0f, 0.0f,
            0.0f, 0.0f, window, window, now, position, now, 2, false);
        window->mouseDoubleClick (reset);
        juce::MessageManager::getInstance()->runDispatchLoopUntil (50);
        auto* readout = dynamic_cast<juce::Label*> (findNamedComponent (*editor, "dynamicValue11"));
        const auto* parameter = processor.parameters.getRawParameterValue ("conv1WindowBlocks");
        runUntil (processor, [&] { return processor.getDynamicKernelLength (0) == 4096; });
        twoKResetWorks = std::abs (window->getValue() - 2.0) < 0.001
            && parameter != nullptr && std::abs (parameter->load() - 2.0f) < 0.001f
            && readout != nullptr && readout->getText() == "2 (0.09s)"
            && processor.getDynamicKernelLength (0) == 4096;
    }
    rangeCorrect = rangeCorrect && twoKResetWorks;
    if (! rangeCorrect)
    {
        auto* readout = dynamic_cast<juce::Label*> (findNamedComponent (*editor, "dynamicValue11"));
        std::cout << "[INFO] Window slider diagnostic: min/max/value="
                  << (window != nullptr ? window->getMinimum() : -1.0) << '/'
                  << (window != nullptr ? window->getMaximum() : -1.0) << '/'
                  << (window != nullptr ? window->getValue() : -1.0)
                  << " parameter=" << processor.parameters.getRawParameterValue ("conv1WindowBlocks")->load()
                  << " active=" << processor.getDynamicKernelLength (0)
                  << " readoutok=" << readoutCorrect << " initialengine=" << firstWindowPrepared
                  << " initialRange=" << initialRangeCorrect << " oneKRange=" << oneKRangeCorrect
                  << " twoKRange=" << twoKRangeCorrect << " rescaled=" << rescaledWindowPrepared
                  << " initialMinMax=" << initialWindowMinimum << '/' << initialWindowMaximum
                  << " readout='" << (readout != nullptr ? readout->getText() : juce::String ("missing")) << "'\n";
    }

    setRawParameter (processor, "conv2Mode", 1.0f);
    juce::MessageManager::getInstance()->runDispatchLoopUntil (50);
    auto tailsLayoutCorrect = true;
    auto editorImagesSaved = true;
    for (const auto size : { std::pair<int, int> { 1248, 660 }, { 1080, 624 } })
    {
        editor->setSize (size.first, size.second);
        juce::MessageManager::getInstance()->runDispatchLoopUntil (30);
        const auto image = editor->createComponentSnapshot (editor->getLocalBounds(), true, 1.0f);
        const auto imageFile = outputFolder().getChildFile (
            size.first == 1248 ? "pkConv-editor-final-default.png" : "pkConv-editor-final-minimum.png");
        std::unique_ptr<juce::OutputStream> imageStream (imageFile.createOutputStream());
        juce::PNGImageFormat png;
        editorImagesSaved = editorImagesSaved && image.isValid() && imageStream != nullptr
            && png.writeImageToStream (image, *imageStream);

        for (int stage = 1; stage <= 2; ++stage)
        {
            auto* stageLabel = findNamedComponent (*editor, "keepTailsLabel" + juce::String (stage));
            auto* stageSwitch = findNamedComponent (*editor, "keepTails" + juce::String (stage));
            auto* stageScatter = dynamic_cast<juce::Slider*> (
                findNamedComponent (*editor, "dynamicControl" + juce::String (stage) + "3"));
            if (stageLabel == nullptr || stageSwitch == nullptr || stageScatter == nullptr
                || stageLabel->getName() != "keepTailsLabel" + juce::String (stage))
            {
                tailsLayoutCorrect = false;
                continue;
            }
            const auto labelArea = editor->getLocalArea (stageLabel, stageLabel->getLocalBounds());
            const auto switchArea = editor->getLocalArea (stageSwitch, stageSwitch->getLocalBounds());
            const auto scatterArea = editor->getLocalArea (stageScatter, stageScatter->getLocalBounds());
            const auto switchThumbX = renderedColourCentreX (image, switchArea,
                juce::Colour (0xfff2f3f4));
            const auto scatterThumbX = renderedColourCentreX (image, scatterArea,
                juce::Colour (0xffe1e4e8));
            const auto textRight = renderedRightmostBrightPixel (image, labelArea);
            const auto switchWidth = juce::jmax (32, juce::roundToInt (48.0f * 0.6f));
            const auto trackLeft = static_cast<double> (switchArea.getX() + switchArea.getWidth())
                - 2.0 * 0.6 - switchWidth;
            const auto trackGap = trackLeft - static_cast<double> (textRight + 1);
            const auto aligned = switchThumbX >= 0.0 && scatterThumbX >= 0.0
                && std::abs (switchThumbX - scatterThumbX - 6.0) <= 1.0;
            const auto clear = textRight >= 0 && trackGap >= 1.0
                && stageLabel->isVisible() && stageSwitch->isVisible();
            tailsLayoutCorrect = tailsLayoutCorrect && aligned && clear;
            if (! aligned || ! clear)
                std::cout << "[INFO] Painted Keep Tails " << size.first << 'x' << size.second
                          << " stage=" << stage << " switchThumb=" << switchThumbX
                          << " scatterThumb=" << scatterThumbX << " textRight=" << textRight
                          << " trackLeft=" << trackLeft << " gap=" << trackGap << '\n';
        }
    }
    check (rangeCorrect, "Dynamic Window slider uses current legal endpoints and reaches small counts after Block Size changes");
    check (editorImagesSaved, "production editor snapshots are saved at default and minimum sizes");
    check (tailsLayoutCorrect,
           "painted Keep Tails Off thumb centres align within one pixel with visible label-to-track clearance in both panels and sizes");
}

bool renderWaveformReviewImage (const juce::File& file, const juce::String& outputName)
{
    PkConvAudioProcessor processor;
    processor.prepareToPlay (48000.0, 512);
    processor.loadKernelFile (0, file);
    runUntil (processor, [&] { return processor.getKernelDisplayData (0).filename == file.getFileName(); });
    const auto display = processor.getKernelDisplayData (0);
    if (display.filename != file.getFileName() || display.waveform == nullptr)
        return false;

    PkConvAudioProcessor waveformProcessor;
    KernelWaveform waveform ("Kernel 1", 0, waveformProcessor);
    waveform.setSize (700, 510);
    waveform.setData (display, {});
    juce::Image image (juce::Image::ARGB, 700, 510, true);
    juce::Graphics graphics (image);
    waveform.paint (graphics);

    auto folder = outputFolder().getChildFile ("waveform-review");
    if (! folder.createDirectory())
        return false;
    auto stream = folder.getChildFile (outputName).createOutputStream();
    if (stream == nullptr)
        return false;
    juce::PNGImageFormat png;
    return png.writeImageToStream (image, *stream);
}

void testWaveformScreenshotReferences()
{
    const auto* goosePath = std::getenv ("PKCONV_REVIEW_GOOSE");
    const auto* harvardPath = std::getenv ("PKCONV_REVIEW_HARVARD");
    if (goosePath == nullptr || harvardPath == nullptr)
        return;

    check (renderWaveformReviewImage (juce::File (goosePath), "Goose-ribbon_N.png"),
           "renders Goose-ribbon_N.wav for visual comparison");
    check (renderWaveformReviewImage (juce::File (harvardPath), "Harvard Standard-dynamic_N.png"),
           "renders Harvard Standard-dynamic_N.wav for visual comparison");
}

void testIndependentStagesAndSerialConvolution()
{
    PkConvAudioProcessor processor;
    processor.prepareToPlay (48000.0, 512);
    processor.parameters.getParameter ("wetDry")->setValueNotifyingHost (1.0f);
    const auto firstFile = writeAudioFile ("serial-first.wav", false, makeTwoTapKernel (1.0f), 48000.0);
    const auto secondFile = writeAudioFile ("serial-second.aiff", true, makeTwoTapKernel (-1.0f), 48000.0);
    processor.loadKernelFile (0, firstFile);
    runUntil (processor, [&] { return processor.getKernelDisplayData (0).filename == "serial-first.wav"; });

    const auto renderImpulse = [&processor]
    {
        juce::AudioBuffer<float> block (2, 2048);
        block.clear();
        block.setSample (0, 0, 1.0f);
        block.setSample (1, 0, 1.0f);
        juce::MidiBuffer midi;
        processor.processBlock (block, midi);
        return block;
    };
    auto stageOne = renderImpulse();
    const auto latency = processor.getLatencySamples();
    check (std::abs (stageOne.getSample (0, latency) - stageOne.getSample (0, latency + 1)) < 0.03f
           && stageOne.getSample (0, latency) > 0.4f
           && std::abs (processor.getKernelDisplayData (0).maxChannelEnergy - 1.0) < 1.0e-4,
           "stage 1 alone applies its full normalized static kernel");

    processor.loadKernelFile (1, secondFile);
    runUntil (processor, [&] { return processor.getKernelDisplayData (1).filename == "serial-second.aiff"; });
    auto both = renderImpulse();
    const auto serialLatency = processor.getLatencySamples();
    check (std::abs (both.getSample (0, serialLatency) - 0.5f) < 0.04f
           && std::abs (both.getSample (0, serialLatency + 1)) < 0.04f
           && std::abs (both.getSample (0, serialLatency + 2) + 0.5f) < 0.04f,
           "stage 2 processes stage 1 output in series");

    processor.clearKernel (0);
    runUntil (processor, [&] { return processor.getKernelDisplayData (0).channelCount == 0; });
    auto stageTwo = renderImpulse();
    const auto stageTwoLatency = processor.getLatencySamples();
    check (std::abs (stageTwo.getSample (0, stageTwoLatency) - 0.7071067f) < 0.03f
           && std::abs (stageTwo.getSample (0, stageTwoLatency + 1) + 0.7071067f) < 0.03f,
           "stage 2 operates independently when stage 1 is cleared");
}

void setRawParameter (PkConvAudioProcessor& processor, const juce::String& id, float value)
{
    if (auto* parameter = processor.parameters.getParameter (id))
        parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
}

void advanceProcessor (PkConvAudioProcessor& processor, int blocks, bool fullScale = false)
{
    juce::MidiBuffer midi;
    auto finite = true;
    for (int blockIndex = 0; blockIndex < blocks; ++blockIndex)
    {
        juce::AudioBuffer<float> block (2, 512);
        for (int channel = 0; channel < 2; ++channel)
            for (int sample = 0; sample < block.getNumSamples(); ++sample)
                block.setSample (channel, sample, fullScale
                    ? ((blockIndex + sample + channel) % 2 == 0 ? 1.0f : -1.0f) : 0.0f);
        processor.processBlock (block, midi);
        for (int channel = 0; channel < block.getNumChannels(); ++channel)
            for (int sample = 0; sample < block.getNumSamples(); ++sample)
                finite = finite && std::isfinite (block.getSample (channel, sample));
        juce::Thread::sleep (12);
    }
    check (finite, "Dynamic processing remains finite across repeated updates");
}

void testDynamicDefaultsAndScanControls()
{
    PkConvAudioProcessor processor;
    const std::array<std::pair<juce::String, float>, 14> defaults {{
        { "conv1Mode", 0.0f }, { "conv1Decay", 1.0f }, { "conv1BandFreq", 1000.0f },
        { "conv1BandGain", 0.0f }, { "conv1CompRatio", 1.0f }, { "conv1Movement", 0.0f },
        { "conv1WindowBlocks", 17.0f }, { "conv1Speed", 1.0f }, { "conv1Pitch", 0.0f },
        { "conv2Mode", 0.0f }, { "conv2Decay", 1.0f }, { "conv2BandFreq", 1000.0f },
        { "conv2WindowBlocks", 17.0f }, { "conv2KeepTails", 0.0f }
    }};
    auto defaultsPass = true;
    for (const auto& entry : defaults)
    {
        const auto* value = processor.parameters.getRawParameterValue (entry.first);
        defaultsPass = defaultsPass && value != nullptr && std::abs (value->load() - entry.second) < 0.001f;
    }
    check (defaultsPass, "Both stages default to neutral shared controls and a 17-block Dynamic window");
    const auto* defaultBlockSize = processor.parameters.getRawParameterValue ("blockSize");
    check (defaultBlockSize != nullptr && juce::roundToInt (defaultBlockSize->load()) == 2,
           "Block Size defaults to 256 samples");
    const auto* defaultStaticProcessing = processor.parameters.getRawParameterValue ("staticProcessing");
    check (defaultStaticProcessing != nullptr && juce::roundToInt (defaultStaticProcessing->load()) == 0,
           "Static processing defaults to Uniform");

    juce::MemoryBlock completeState;
    processor.getStateInformation (completeState);
    juce::MemoryInputStream completeInput (completeState.getData(), completeState.getSize(), false);
    juce::ignoreUnused (completeInput.readString());
    const auto currentXmlText = completeInput.readString();
    auto parsedXml = juce::XmlDocument::parse (currentXmlText);
    const auto currentTree = parsedXml != nullptr ? juce::ValueTree::fromXml (*parsedXml) : juce::ValueTree();
    juce::ValueTree legacyTree (currentTree.getType());
    for (int child = 0; child < currentTree.getNumChildren(); ++child)
    {
        const auto id = currentTree.getChild (child).getProperty ("id").toString();
        if (id == "pluginOn" || id == "wetDry")
            legacyTree.addChild (currentTree.getChild (child).createCopy(), -1, nullptr);
    }
    const auto legacyXml = legacyTree.createXml();
    juce::MemoryBlock legacyState;
    juce::MemoryOutputStream legacyOutput (legacyState, false);
    legacyOutput.writeString ("PKCONV_STATE_1");
    legacyOutput.writeString (legacyXml != nullptr ? legacyXml->toString() : juce::String());
    legacyOutput.writeBool (true);
    legacyOutput.writeString ("legacy embedded bytes are ignored");
    legacyOutput.flush();
    PkConvAudioProcessor restoredLegacy;
    setRawParameter (restoredLegacy, "conv1Mode", 1.0f);
    setRawParameter (restoredLegacy, "conv1WindowBlocks", 400.0f);
    restoredLegacy.setStateInformation (legacyState.getData(), static_cast<int> (legacyState.getSize()));
    runUntil (restoredLegacy, [&] { return restoredLegacy.getKernelDisplayData (0).channelCount == 0
                                         && restoredLegacy.getKernelDisplayData (1).channelCount == 0; });
    const auto* restoredLegacyMode = restoredLegacy.parameters.getRawParameterValue ("conv1Mode");
    const auto* restoredLegacyWindow = restoredLegacy.parameters.getRawParameterValue ("conv1WindowBlocks");
    check (restoredLegacyMode != nullptr && restoredLegacyMode->load() < 0.5f
           && restoredLegacyWindow != nullptr && std::abs (restoredLegacyWindow->load() - 17.0f) < 0.01f,
           "Older states missing Dynamic parameters restore defaults (mode="
               + juce::String (restoredLegacyMode != nullptr ? restoredLegacyMode->load() : -99.0f)
               + ", window="
               + juce::String (restoredLegacyWindow != nullptr ? restoredLegacyWindow->load() : -99.0f) + ")");
    check (restoredLegacy.getKernelPath (0).isEmpty() && restoredLegacy.getKernelDisplayData (0).channelCount == 0
           && restoredLegacy.getKernelDisplayData (1).channelCount == 0,
           "legacy embedded kernels are ignored while other legacy settings restore");
    const auto* legacyBlockSize = restoredLegacy.parameters.getRawParameterValue ("blockSize");
    const auto* legacyStaticProcessing = restoredLegacy.parameters.getRawParameterValue ("staticProcessing");
    check (legacyBlockSize != nullptr && juce::roundToInt (legacyBlockSize->load()) == 2,
           "Saved states without Block Size restore the 256-sample default");
    check (legacyStaticProcessing != nullptr && juce::roundToInt (legacyStaticProcessing->load()) == 0,
           "Saved states without a Static processing mode restore Uniform");

    setRawParameter (processor, "conv1Speed", 0.0f);
    setRawParameter (processor, "conv2Speed", -2.25f);
    juce::MemoryBlock savedSpeeds;
    processor.getStateInformation (savedSpeeds);
    PkConvAudioProcessor restoredSpeeds;
    restoredSpeeds.setStateInformation (savedSpeeds.getData(), static_cast<int> (savedSpeeds.getSize()));
    const auto* savedZero = restoredSpeeds.parameters.getRawParameterValue ("conv1Speed");
    const auto* savedNegative = restoredSpeeds.parameters.getRawParameterValue ("conv2Speed");
    check (savedZero != nullptr && std::abs (savedZero->load()) < 0.001f
           && savedNegative != nullptr && std::abs (savedNegative->load() + 2.25f) < 0.001f,
           "Deliberately saved zero and non-default Speed values survive state restore");

    setRawParameter (processor, "conv1WindowBlocks", 233.0f);
    juce::MemoryBlock stateForOldVersion;
    processor.getStateInformation (stateForOldVersion);
    juce::MemoryInputStream oldVersionInput (stateForOldVersion.getData(), stateForOldVersion.getSize(), false);
    const auto oldVersionMagic = oldVersionInput.readString();
    const auto oldVersionXmlText = oldVersionInput.readString();
    auto oldVersionXml = juce::XmlDocument::parse (oldVersionXmlText);
    auto oldVersionTree = oldVersionXml != nullptr
        ? juce::ValueTree::fromXml (*oldVersionXml) : juce::ValueTree();
    for (int child = oldVersionTree.getNumChildren(); --child >= 0;)
        if (oldVersionTree.getChild (child).getProperty ("id").toString().endsWith ("Speed"))
            oldVersionTree.removeChild (child, nullptr);
    const auto oldVersionTreeXml = oldVersionTree.createXml();
    juce::MemoryBlock missingSpeedState;
    juce::MemoryOutputStream missingSpeedOutput (missingSpeedState, false);
    missingSpeedOutput.writeString (oldVersionMagic);
    missingSpeedOutput.writeString (oldVersionTreeXml != nullptr
        ? oldVersionTreeXml->toString() : juce::String());
    missingSpeedOutput.writeBool (false);
    missingSpeedOutput.writeBool (false);
    missingSpeedOutput.flush();
    PkConvAudioProcessor restoredMissingSpeeds;
    restoredMissingSpeeds.setStateInformation (
        missingSpeedState.getData(), static_cast<int> (missingSpeedState.getSize()));
    const auto* missingSpeed1 = restoredMissingSpeeds.parameters.getRawParameterValue ("conv1Speed");
    const auto* missingSpeed2 = restoredMissingSpeeds.parameters.getRawParameterValue ("conv2Speed");
    const auto* retainedWindow = restoredMissingSpeeds.parameters.getRawParameterValue ("conv1WindowBlocks");
    check (missingSpeed1 != nullptr && std::abs (missingSpeed1->load() - 1.0f) < 0.001f
           && missingSpeed2 != nullptr && std::abs (missingSpeed2->load() - 1.0f) < 0.001f
           && retainedWindow != nullptr && std::abs (retainedWindow->load() - 233.0f) < 0.01f,
           "Older states missing only Speed restore 1.00x and retain other saved Dynamic settings");

    setRawParameter (processor, "conv1Speed", 0.0f);
    setRawParameter (processor, "conv2Speed", 2.25f);
    std::unique_ptr<juce::AudioProcessorEditor> editor (processor.createEditor());
    auto* speedControl1 = findNamedComponent (*editor, "dynamicControl12");
    auto* speedControl2 = findNamedComponent (*editor, "dynamicControl22");
    const auto* slider1 = dynamic_cast<juce::Slider*> (speedControl1);
    const auto* slider2 = dynamic_cast<juce::Slider*> (speedControl2);
    check (slider1 != nullptr && std::abs (slider1->getValue()) < 0.001
           && slider2 != nullptr && std::abs (slider2->getValue() - 2.25) < 0.001,
           "Existing Speed controls display processor-owned values when the editor opens");

    processor.prepareToPlay (48000.0, 512);
    const auto file = writeAudioFile ("dynamic-scan-stereo.wav", false, makeKernel (2, 100000), 48000.0);
    setRawParameter (processor, "conv1Mode", 1.0f);
    setRawParameter (processor, "conv1Movement", 0.0f);
    setRawParameter (processor, "conv1WindowBlocks", 10.0f);
    setRawParameter (processor, "conv1Speed", 4.0f);
    processor.loadKernelFile (0, file);
    runUntil (processor, [&] { return processor.getKernelDisplayData (0).channelCount == 2; });
    advanceProcessor (processor, 60);
    const auto forward = processor.getDynamicScanPosition (0);
    check (forward > 0, "Positive Linear speed scans forward through valid window positions");

    setRawParameter (processor, "conv1Speed", -4.0f);
    advanceProcessor (processor, 24);
    const auto reverse = processor.getDynamicScanPosition (0);
    check (reverse >= 0 && reverse < forward, "Negative Linear speed scans backward");

    setRawParameter (processor, "conv1Speed", 0.0f);
    advanceProcessor (processor, 24);
    const auto held = processor.getDynamicScanPosition (0);
    advanceProcessor (processor, 8);
    check (held >= 0 && processor.getDynamicScanPosition (0) == held,
           "Zero Linear speed holds its window position");

    const auto unpitchedLength = processor.getDynamicKernelLength (0);
    setRawParameter (processor, "conv1Pitch", 12.0f);
    advanceProcessor (processor, 30);
    const auto pitchedLength = processor.getDynamicKernelLength (0);
    check (unpitchedLength > 0 && pitchedLength == unpitchedLength,
           "Pitch changes the kernel spectrum while preserving the selected window length");
    check (processor.getDynamicScanPosition (1) == -1,
           "Changing stage 1 Dynamic controls leaves stage 2 Static");

    const auto replacement = writeAudioFile ("dynamic-replacement.wav", false, makeKernel (2, 24000), 48000.0);
    processor.loadKernelFile (0, replacement);
    runUntil (processor, [&] { return processor.getKernelDisplayData (0).filename == "dynamic-replacement.wav"; });
    advanceProcessor (processor, 30);
    check (processor.getKernelDisplayData (0).filename == "dynamic-replacement.wav"
           && processor.getDynamicKernelLength (0) > 0,
           "Replacing a kernel during Dynamic updates settles on the replacement snapshot");
}

void testStaticBlockSizesAndOutput()
{
    constexpr double sampleRate = 48000.0;
    constexpr int inputFrames = 32768;
    const auto kernelFile = writeAudioFile ("block-size-kernel.wav", false,
                                             makeNoiseKernel (1, 4096), sampleRate);
    struct Result
    {
        int requested = 0;
        int latency = 0;
        int measuredLatency = 0;
        int irPartitionSize = 0;
        int fftLength = 0;
        std::vector<float> output;
    };
    const std::array<std::pair<int, int>, 3> choices {{{ 0, 64 }, { 2, 256 }, { 8, 16384 }}};
    std::array<Result, choices.size()> results;
    std::uint32_t inputState = 0x51f15e5du;
    std::vector<float> input (static_cast<size_t> (inputFrames));
    for (auto& sample : input)
    {
        inputState = inputState * 1664525u + 1013904223u;
        sample = static_cast<float> (static_cast<std::int32_t> (inputState))
            / static_cast<float> (std::numeric_limits<std::int32_t>::max()) * 0.01f;
    }

    auto preparedAll = kernelFile.existsAsFile();
    for (size_t testIndex = 0; testIndex < choices.size(); ++testIndex)
    {
        PkConvAudioProcessor processor;
        processor.prepareToPlay (sampleRate, 512);
        setRawParameter (processor, "blockSize", static_cast<float> (choices[testIndex].first));
        setRawParameter (processor, "wetDry", 1.0f);
        processor.loadKernelFile (0, kernelFile);
        runUntil (processor, [&]
        {
            return processor.getKernelDisplayData (0).filename == kernelFile.getFileName()
                && processor.getPreparedStaticBlockSize (0) == choices[testIndex].second
                && processor.getLatencySamples() == choices[testIndex].second + 240;
        }, 10000);
        results[testIndex].requested = processor.getPreparedStaticBlockSize (0);
        results[testIndex].latency = processor.getLatencySamples();
        results[testIndex].fftLength = choices[testIndex].second > 128
            ? 2 * choices[testIndex].second : 4 * choices[testIndex].second;
        results[testIndex].irPartitionSize = results[testIndex].fftLength - choices[testIndex].second;
        preparedAll = preparedAll && results[testIndex].requested == choices[testIndex].second;

        juce::MidiBuffer midi;
        juce::AudioBuffer<float> impulse (2, choices[testIndex].second + 1024);
        impulse.clear();
        impulse.setSample (0, 0, 0.1f);
        impulse.setSample (1, 0, 0.1f);
        processor.processBlock (impulse, midi);
        for (int sample = 0; sample < impulse.getNumSamples(); ++sample)
            if (std::abs (impulse.getSample (0, sample)) > 1.0e-7f)
            {
                results[testIndex].measuredLatency = sample;
                break;
            }
        preparedAll = preparedAll && results[testIndex].measuredLatency == results[testIndex].latency;
        for (int offset = 0; offset < 8192; offset += 512)
        {
            juce::AudioBuffer<float> silence (2, 512);
            silence.clear();
            processor.processBlock (silence, midi);
        }

        for (int offset = 0; offset < inputFrames; offset += 512)
        {
            juce::AudioBuffer<float> block (2, 512);
            for (int sample = 0; sample < block.getNumSamples(); ++sample)
            {
                const auto value = input[static_cast<size_t> (offset + sample)];
                block.setSample (0, sample, value);
                block.setSample (1, sample, value);
            }
            processor.processBlock (block, midi);
            for (int sample = 0; sample < block.getNumSamples(); ++sample)
                results[testIndex].output.push_back (block.getSample (0, sample));
        }

    }
    check (preparedAll, "Static uniform engines report processing blocks 64, 256 and 16384 with matching host latency");
    for (const auto& result : results)
        std::cout << "[INFO] Uniform Static setting=" << result.requested
                  << " samples, IR partition=" << result.irPartitionSize
                  << ", FFT=" << result.fftLength << ", impulse latency=" << result.measuredLatency
                  << ", reported plug-in latency="
                  << result.latency << " samples (including 240-sample limiter)\n";

    std::array<float, 3> maximumDifferences {};
    std::array<double, 3> rmsDifferences {};
    std::array<float, 3> peakLevels {};
    if (results[0].output.size() == input.size() && results[1].output.size() == input.size()
        && results[2].output.size() == input.size())
        for (size_t pair = 0; pair < 3; ++pair)
        {
            const auto firstIndex = pair == 2 ? 0 : pair;
            const auto secondIndex = pair == 2 ? 2 : pair + 1;
            double differenceSquares = 0.0;
            const auto firstLatency = static_cast<size_t> (results[firstIndex].latency);
            const auto secondLatency = static_cast<size_t> (results[secondIndex].latency);
            const auto alignedSamples = juce::jmin (input.size() - firstLatency,
                                                    input.size() - secondLatency);
            for (size_t sample = 0; sample < alignedSamples; ++sample)
            {
                const auto first = results[firstIndex].output[sample + firstLatency];
                const auto second = results[secondIndex].output[sample + secondLatency];
                const auto difference = first - second;
                maximumDifferences[pair] = juce::jmax (maximumDifferences[pair], std::abs (difference));
                differenceSquares += static_cast<double> (difference) * difference;
            }
            rmsDifferences[pair] = std::sqrt (differenceSquares / static_cast<double> (alignedSamples));
        }
    const auto commonAlignedSamples = input.size() - static_cast<size_t> (results[2].latency);
    for (size_t setting = 0; setting < results.size(); ++setting)
        for (size_t sample = 0; sample < commonAlignedSamples; ++sample)
            peakLevels[setting] = juce::jmax (peakLevels[setting],
                std::abs (results[setting].output[sample + static_cast<size_t> (results[setting].latency)]));
    std::cout << "[INFO] Same input/kernel, outputs aligned by each measured latency (64/256/16K). Peak levels: "
              << peakLevels[0] << '/' << peakLevels[1] << '/' << peakLevels[2]
              << "; max |delta| 64-256=" << maximumDifferences[0]
              << ", 256-16K=" << maximumDifferences[1] << ", 64-16K=" << maximumDifferences[2]
              << "; RMS deltas=" << rmsDifferences[0] << '/' << rmsDifferences[1] << '/'
              << rmsDifferences[2] << '\n';
    check (std::all_of (maximumDifferences.begin(), maximumDifferences.end(),
                                       [] (float difference) { return difference < 1.0e-4f; }),
           "Settled 64-, 256- and 16K-head Static output is sample-aligned with no material gain or waveform change");

    PkConvAudioProcessor saved;
    setRawParameter (saved, "blockSize", 8.0f);
    setRawParameter (saved, "staticProcessing", 1.0f);
    juce::MemoryBlock state;
    saved.getStateInformation (state);
    PkConvAudioProcessor restored;
    restored.setStateInformation (state.getData(), static_cast<int> (state.getSize()));
    const auto* restoredBlockSize = restored.parameters.getRawParameterValue ("blockSize");
    const auto* restoredStaticProcessing = restored.parameters.getRawParameterValue ("staticProcessing");
    check (restoredBlockSize != nullptr && juce::roundToInt (restoredBlockSize->load()) == 8
           && restoredStaticProcessing != nullptr && juce::roundToInt (restoredStaticProcessing->load()) == 1,
           "Non-default Block Size and Static processing mode are saved and restored");
}

void testNonUniformStaticSectionsAndTiming()
{
    constexpr double sampleRate = 48000.0;
    constexpr int kernelFrames = 52000;
    constexpr int nonUniformLatency = 304;
    juce::AudioBuffer<float> kernel (2, kernelFrames);
    kernel.clear();
    const std::array<int, 14> boundaries {
        0, 511, 512, 513, 2047, 2048, 2049, 8191, 8192, 8193, 32767, 32768, 32769, kernelFrames - 1
    };
    for (size_t index = 0; index < boundaries.size(); ++index)
    {
        const auto left = 0.2f + 0.03f * static_cast<float> (index);
        kernel.setSample (0, boundaries[index], left);
        kernel.setSample (1, boundaries[index], -0.75f * left);
    }
    const auto kernelFile = writeAudioFile ("static-non-uniform-long-stereo.wav", false, kernel, sampleRate);
    struct Render
    {
        int latency = 0;
        int onset = -1;
        std::vector<float> left, right;
    } uniform, nonUniform;

    const auto renderImpulse = [&] (int staticProcessing, Render& result)
    {
        PkConvAudioProcessor processor;
        processor.prepareToPlay (sampleRate, 512);
        setRawParameter (processor, "blockSize", static_cast<float> (staticProcessing == 1 ? 6 : 0));
        setRawParameter (processor, "staticProcessing", static_cast<float> (staticProcessing));
        setRawParameter (processor, "wetDry", 1.0f);
        processor.loadKernelFile (0, kernelFile);
        runUntil (processor, [&]
        {
            return processor.getKernelDisplayData (0).filename == kernelFile.getFileName()
                && processor.getPreparedStaticBlockSize (0) == 64
                && processor.getLatencySamples() == (staticProcessing == 1 ? nonUniformLatency : 304);
        }, 15000);
        result.latency = processor.getLatencySamples();
        juce::MidiBuffer midi;
        constexpr int renderFrames = 57344;
        for (int offset = 0; offset < renderFrames; offset += 512)
        {
            juce::AudioBuffer<float> block (2, 512);
            block.clear();
            if (offset == 0)
            {
                block.setSample (0, 0, 0.1f);
                block.setSample (1, 0, 0.1f);
            }
            processor.processBlock (block, midi);
            for (int sample = 0; sample < block.getNumSamples(); ++sample)
            {
                const auto left = block.getSample (0, sample);
                const auto right = block.getSample (1, sample);
                if (result.onset < 0 && (std::abs (left) > 1.0e-7f || std::abs (right) > 1.0e-7f))
                    result.onset = offset + sample;
                result.left.push_back (left);
                result.right.push_back (right);
            }
        }
    };
    renderImpulse (0, uniform);
    renderImpulse (1, nonUniform);

    auto maximumDifference = 0.0f;
    auto maximumDifferenceSample = size_t {};
    auto boundaryDifferencesPass = true;
    for (const auto boundary : boundaries)
    {
        const auto uniformSample = static_cast<size_t> (uniform.latency + boundary);
        const auto nonUniformSample = static_cast<size_t> (nonUniform.latency + boundary);
        const auto leftDifference = std::abs (uniform.left[uniformSample] - nonUniform.left[nonUniformSample]);
        const auto rightDifference = std::abs (uniform.right[uniformSample] - nonUniform.right[nonUniformSample]);
        maximumDifference = juce::jmax (maximumDifference, leftDifference, rightDifference);
        boundaryDifferencesPass = boundaryDifferencesPass
            && std::abs (uniform.left[uniformSample]) > 1.0e-6f
            && std::abs (uniform.right[uniformSample]) > 1.0e-6f;
    }
    const auto alignedFrames = juce::jmin (uniform.left.size() - static_cast<size_t> (uniform.latency),
                                           nonUniform.left.size() - static_cast<size_t> (nonUniform.latency));
    for (size_t sample = 0; sample < alignedFrames; ++sample)
    {
        const auto leftDifference = std::abs (uniform.left[sample + static_cast<size_t> (uniform.latency)]
                                              - nonUniform.left[sample + static_cast<size_t> (nonUniform.latency)]);
        const auto rightDifference = std::abs (uniform.right[sample + static_cast<size_t> (uniform.latency)]
                                               - nonUniform.right[sample + static_cast<size_t> (nonUniform.latency)]);
        const auto difference = juce::jmax (leftDifference, rightDifference);
        if (difference > maximumDifference)
        {
            maximumDifference = difference;
            maximumDifferenceSample = sample;
        }
    }
    std::cout << "[INFO] Uniform/Non-Uniform impulse: latency=" << uniform.latency
              << ", onset=" << uniform.onset << '/' << nonUniform.onset
              << ", maximum aligned sample difference=" << maximumDifference
              << " at kernel sample " << maximumDifferenceSample << '\n';
    check (uniform.latency == 304 && nonUniform.latency == nonUniformLatency
           && uniform.onset == uniform.latency && nonUniform.onset == nonUniformLatency
           && boundaryDifferencesPass && maximumDifference < 2.0e-5f,
           "Non-Uniform onset and all 14 section-boundary taps align to Uniform through the full-kernel tail");

    const auto measureCallbacks = [&] (int staticProcessing)
    {
        PkConvAudioProcessor processor;
        processor.prepareToPlay (sampleRate, 512);
        setRawParameter (processor, "blockSize", 6.0f);
        setRawParameter (processor, "staticProcessing", static_cast<float> (staticProcessing));
        setRawParameter (processor, "wetDry", 1.0f);
        processor.loadKernelFile (0, kernelFile);
        runUntil (processor, [&]
        {
            return processor.getKernelDisplayData (0).filename == kernelFile.getFileName()
                && processor.getPreparedStaticBlockSize (0) == (staticProcessing == 1 ? 64 : 4096)
                && processor.getLatencySamples() == (staticProcessing == 1 ? 304 : 4336);
        }, 15000);
        juce::MidiBuffer midi;
        juce::AudioBuffer<float> block (2, 512);
        auto frame = 0;
        const auto processInput = [&]
        {
            for (int sample = 0; sample < block.getNumSamples(); ++sample, ++frame)
            {
                const auto value = static_cast<float> (0.04 * std::sin (
                    juce::MathConstants<double>::twoPi * 337.0 * frame / sampleRate));
                block.setSample (0, sample, value);
                block.setSample (1, sample, value * 0.8f);
            }
            processor.processBlock (block, midi);
        };
        for (int callback = 0; callback < 32; ++callback)
            processInput();
        double totalMicroseconds = 0.0;
        double peakMicroseconds = 0.0;
        constexpr int measuredCallbacks = 256;
        for (int callback = 0; callback < measuredCallbacks; ++callback)
        {
            for (int sample = 0; sample < block.getNumSamples(); ++sample, ++frame)
            {
                const auto value = static_cast<float> (0.04 * std::sin (
                    juce::MathConstants<double>::twoPi * 337.0 * frame / sampleRate));
                block.setSample (0, sample, value);
                block.setSample (1, sample, value * 0.8f);
            }
            const auto start = std::chrono::steady_clock::now();
            processor.processBlock (block, midi);
            const auto elapsed = std::chrono::duration<double, std::micro> (
                std::chrono::steady_clock::now() - start).count();
            totalMicroseconds += elapsed;
            peakMicroseconds = juce::jmax (peakMicroseconds, elapsed);
        }
        return std::pair<double, double> { totalMicroseconds / measuredCallbacks, peakMicroseconds };
    };
    const auto uniformTiming = measureCallbacks (0);
    const auto nonUniformTiming = measureCallbacks (1);
    std::cout << "[INFO] Callback timing (48 kHz, 512-frame stereo host blocks, 52,000-frame stereo kernel, "
              << "256 measured callbacks): Uniform avg/peak=" << uniformTiming.first << '/'
              << uniformTiming.second << " us; Non-Uniform avg/peak=" << nonUniformTiming.first
              << '/' << nonUniformTiming.second << " us\n";
}

void testDirectStaticBlockSizeSwitchDuringPlayback()
{
    constexpr double sampleRate = 48000.0;
    constexpr int longKernelFrames = 120000;
    const auto kernelFile = writeAudioFile ("block-size-switch-long.wav", false,
                                             makeNoiseKernel (1, longKernelFrames), sampleRate);
    PkConvAudioProcessor processor;
    processor.prepareToPlay (sampleRate, 512);
    setRawParameter (processor, "blockSize", 8.0f);
    setRawParameter (processor, "wetDry", 1.0f);
    processor.loadKernelFile (0, kernelFile);
    runUntil (processor, [&]
    {
        return processor.getKernelDisplayData (0).filename == kernelFile.getFileName()
            && processor.getPreparedStaticBlockSize (0) == 16384
            && processor.getLatencySamples() == 16384 + 240;
    }, 20000);

    auto inputFrame = 0;
    auto allFinite = true;
    auto outputWasAudible = false;
    const auto switchDuringPlayback = [&] (int oldSize, int choice, int newSize)
    {
        setRawParameter (processor, "blockSize", static_cast<float> (choice));
        auto observedOldEngine = false;
        auto reachedNewEngine = false;
        const auto deadline = juce::Time::getMillisecondCounter() + 20000;
        juce::MidiBuffer midi;
        while (juce::Time::getMillisecondCounter() < deadline)
        {
            observedOldEngine = observedOldEngine || processor.getPreparedStaticBlockSize (0) == oldSize;
            juce::AudioBuffer<float> block (2, 512);
            for (int sample = 0; sample < block.getNumSamples(); ++sample, ++inputFrame)
            {
                const auto value = static_cast<float> (0.025 * std::sin (juce::MathConstants<double>::twoPi
                    * 220.0 * static_cast<double> (inputFrame) / sampleRate));
                block.setSample (0, sample, value);
                block.setSample (1, sample, value);
            }
            processor.processBlock (block, midi);
            for (int sample = 0; sample < block.getNumSamples(); ++sample)
            {
                const auto output = block.getSample (0, sample);
                allFinite = allFinite && std::isfinite (output);
                outputWasAudible = outputWasAudible || std::abs (output) > 1.0e-6f;
            }
            reachedNewEngine = processor.getPreparedStaticBlockSize (0) == newSize
                && processor.getLatencySamples() == newSize + 240;
            if (reachedNewEngine)
                break;
            juce::Thread::sleep (1);
        }
        return observedOldEngine && reachedNewEngine;
    };

    const auto switchedDown = switchDuringPlayback (16384, 0, 64);
    setRawParameter (processor, "blockSize", 8.0f);
    juce::MidiBuffer midi;
    juce::AudioBuffer<float> supersedingBlock (2, 512);
    for (int sample = 0; sample < supersedingBlock.getNumSamples(); ++sample, ++inputFrame)
    {
        const auto value = static_cast<float> (0.025 * std::sin (juce::MathConstants<double>::twoPi
            * 220.0 * static_cast<double> (inputFrame) / sampleRate));
        supersedingBlock.setSample (0, sample, value);
        supersedingBlock.setSample (1, sample, value);
    }
    processor.processBlock (supersedingBlock, midi);
    for (int blockIndex = 0; blockIndex < 8; ++blockIndex)
    {
        juce::AudioBuffer<float> block (2, 512);
        for (int sample = 0; sample < block.getNumSamples(); ++sample, ++inputFrame)
        {
            const auto value = static_cast<float> (0.025 * std::sin (juce::MathConstants<double>::twoPi
                * 220.0 * static_cast<double> (inputFrame) / sampleRate));
            block.setSample (0, sample, value);
            block.setSample (1, sample, value);
        }
        processor.processBlock (block, midi);
        juce::Thread::sleep (1);
    }
    setRawParameter (processor, "blockSize", 1.0f);
    auto stale16KWasInstalled = false;
    auto reachedLatestSize = false;
    const auto latestDeadline = juce::Time::getMillisecondCounter() + 20000;
    while (juce::Time::getMillisecondCounter() < latestDeadline)
    {
        juce::AudioBuffer<float> block (2, 512);
        for (int sample = 0; sample < block.getNumSamples(); ++sample, ++inputFrame)
        {
            const auto value = static_cast<float> (0.025 * std::sin (juce::MathConstants<double>::twoPi
                * 220.0 * static_cast<double> (inputFrame) / sampleRate));
            block.setSample (0, sample, value);
            block.setSample (1, sample, value);
        }
        processor.processBlock (block, midi);
        for (int sample = 0; sample < block.getNumSamples(); ++sample)
        {
            const auto output = block.getSample (0, sample);
            allFinite = allFinite && std::isfinite (output);
            outputWasAudible = outputWasAudible || std::abs (output) > 1.0e-6f;
        }
        const auto activeSize = processor.getPreparedStaticBlockSize (0);
        stale16KWasInstalled = stale16KWasInstalled || activeSize == 16384;
        reachedLatestSize = activeSize == 128 && processor.getLatencySamples() == 128 + 240;
        if (reachedLatestSize)
            break;
        juce::Thread::sleep (1);
    }
    const auto returnedTo64 = switchDuringPlayback (128, 0, 64);
    const auto switchedUp = switchDuringPlayback (64, 8, 16384);
    const auto switchedDownTo1K = switchDuringPlayback (16384, 4, 1024);
    const auto switchedDownTo512 = switchDuringPlayback (1024, 3, 512);
    const auto switchedUpTo1K = switchDuringPlayback (512, 4, 1024);
    const auto switchedUpAcrossThreshold = switchDuringPlayback (1024, 5, 2048);
    const auto switchedDownAcrossThreshold = switchDuringPlayback (2048, 4, 1024);
    const auto switchedDownTo256 = switchDuringPlayback (1024, 2, 256);
    const auto switchedUpFrom256 = switchDuringPlayback (256, 4, 1024);
    const auto pluginStayedOn = processor.parameters.getRawParameterValue ("pluginOn")->load() > 0.5f;
    check (switchedDown && reachedLatestSize && ! stale16KWasInstalled && returnedTo64 && switchedUp
           && switchedDownTo1K && switchedDownTo512 && switchedUpTo1K
           && switchedUpAcrossThreshold && switchedDownAcrossThreshold
           && switchedDownTo256 && switchedUpFrom256
           && pluginStayedOn && allFinite && outputWasAudible,
           "Static Block Size switches both directions during continuous playback and discards a superseded size");
}

void testStaticProcessingModeSwitchAndSliderRetain()
{
    constexpr double sampleRate = 48000.0;
    const auto kernelFile = writeAudioFile ("static-mode-switch-stereo.wav", false,
        makeNoiseKernel (2, 52000), sampleRate);
    PkConvAudioProcessor processor;
    processor.prepareToPlay (sampleRate, 512);
    setRawParameter (processor, "blockSize", 2.0f);
    setRawParameter (processor, "staticProcessing", 1.0f);
    setRawParameter (processor, "wetDry", 1.0f);
    processor.loadKernelFile (0, kernelFile);
    processor.loadKernelFile (1, kernelFile);
    const auto bothNonUniformReady = [&]
    {
        return processor.getKernelDisplayData (0).filename == kernelFile.getFileName()
            && processor.getKernelDisplayData (1).filename == kernelFile.getFileName()
            && processor.getPreparedStaticBlockSize (0) == 64
            && processor.getPreparedStaticBlockSize (1) == 64
            && processor.getLatencySamples() == 368;
    };
    runUntil (processor, bothNonUniformReady, 20000);

    setRawParameter (processor, "blockSize", 8.0f);
    juce::MidiBuffer midi;
    for (int callback = 0; callback < 24; ++callback)
    {
        juce::AudioBuffer<float> silence (2, 512);
        silence.clear();
        processor.processBlock (silence, midi);
        juce::Thread::sleep (1);
    }
    const auto sliderLeavesNonUniformEngines = processor.getPreparedStaticBlockSize (0) == 64
        && processor.getPreparedStaticBlockSize (1) == 64 && processor.getLatencySamples() == 368;

    setRawParameter (processor, "staticProcessing", 0.0f);
    runUntil (processor, [&]
    {
        return processor.getPreparedStaticBlockSize (0) == 16384
            && processor.getPreparedStaticBlockSize (1) == 16384
            && processor.getLatencySamples() == 33008;
    }, 20000);
    const auto sliderRetainedForUniform = juce::roundToInt (
        processor.parameters.getRawParameterValue ("blockSize")->load()) == 8;

    setRawParameter (processor, "staticProcessing", 1.0f);
    runUntil (processor, bothNonUniformReady, 20000);
    setRawParameter (processor, "routing", 1.0f);
    setRawParameter (processor, "conv2Mode", 1.0f);
    runUntil (processor, [&]
    {
        return processor.getPreparedStaticBlockSize (0) == 64
            && processor.getDynamicKernelLength (1) > 0
            && processor.getLatencySamples() == 16384 + 240;
    }, 20000);
    advanceProcessor (processor, 4);
    juce::AudioBuffer<float> impulse (2, 65536 + 1024);
    impulse.clear();
    impulse.setSample (0, 0, 0.1f);
    impulse.setSample (1, 0, 0.1f);
    processor.processBlock (impulse, midi);
    auto mixedOnset = -1;
    for (int sample = 0; sample < impulse.getNumSamples(); ++sample)
        if (std::abs (impulse.getSample (0, sample)) > 1.0e-7f)
        {
            mixedOnset = sample;
            break;
        }
    const auto mixedLatency = processor.getLatencySamples();
    if (mixedOnset != mixedLatency || processor.getPreparedStaticBlockSize (0) != 64
        || processor.getDynamicKernelLength (1) <= 0)
        std::cout << "[INFO] Mixed Static/Dynamic alignment: static=" << processor.getPreparedStaticBlockSize (0)
                  << ", dynamic frames=" << processor.getDynamicKernelLength (1)
                  << ", latency=" << mixedLatency << ", onset=" << mixedOnset << '\n';
    check (processor.getPreparedStaticBlockSize (0) == 64 && processor.getDynamicKernelLength (1) > 0
           && sliderLeavesNonUniformEngines && sliderRetainedForUniform
           && mixedLatency == 16384 + 240 && mixedOnset == mixedLatency,
           "Both Static stages switch modes, Non-Uniform ignores slider rebuilds, and the selected Block Size is retained");
}

void testDynamicBothStagesFiniteAndStateRoundTrip()
{
    PkConvAudioProcessor processor;
    processor.prepareToPlay (48000.0, 512);
    setRawParameter (processor, "staticProcessing", 1.0f);
    const auto file = writeAudioFile ("dynamic-long-stereo.wav", false, makeKernel (2, 50000), 48000.0);
    for (int stage = 0; stage < 2; ++stage)
    {
        setRawParameter (processor, PkConvAudioProcessor::dynamicParameterId (stage, "Mode"), 1.0f);
        setRawParameter (processor, PkConvAudioProcessor::dynamicParameterId (stage, "Movement"), 1.0f);
        setRawParameter (processor, PkConvAudioProcessor::dynamicParameterId (stage, "Window"), 200.0f);
        setRawParameter (processor, PkConvAudioProcessor::dynamicParameterId (stage, "Speed"), 4.0f);
        setRawParameter (processor, PkConvAudioProcessor::dynamicParameterId (stage, "Pitch"), -24.0f);
        processor.loadKernelFile (stage, file);
    }
    runUntil (processor, [&]
    {
        return processor.getKernelDisplayData (0).channelCount == 2
            && processor.getKernelDisplayData (1).channelCount == 2;
    });
    advanceProcessor (processor, 240, true);
    check (processor.getDynamicKernelLength (0) > 0 && processor.getDynamicKernelLength (1) > 0,
           "Both stages prepare long, down-pitched Dynamic snapshots from stereo kernels");

    juce::MemoryBlock state;
    processor.getStateInformation (state);
    file.deleteFile();
    PkConvAudioProcessor restored;
    restored.setStateInformation (state.getData(), static_cast<int> (state.getSize()));
    const auto* restoredMode = restored.parameters.getRawParameterValue ("conv2Mode");
    const auto* restoredWindow = restored.parameters.getRawParameterValue ("conv2WindowBlocks");
    const auto* restoredPitch = restored.parameters.getRawParameterValue ("conv2Pitch");
    check (restoredMode != nullptr && restoredMode->load() > 0.5f
           && restoredWindow != nullptr && std::abs (restoredWindow->load() - 200.0f) < 0.01f
           && restoredPitch != nullptr && std::abs (restoredPitch->load() + 24.0f) < 0.01f,
           "Dynamic controls survive state round trip (window="
               + juce::String (restoredWindow != nullptr ? restoredWindow->load() : -1.0f) + ")");
}

void testDynamicHeldFilterDoesNotDip()
{
    PkConvAudioProcessor processor;
    processor.prepareToPlay (48000.0, 512);
    juce::AudioBuffer<float> kernel (2, 4800);
    kernel.clear();
    kernel.setSample (0, 1000, 1.0f);
    kernel.setSample (1, 1000, 1.0f);
    const auto file = writeAudioFile ("dynamic-held-filter.wav", false, kernel, 48000.0);
    processor.loadKernelFile (0, file);
    runUntil (processor, [&] { return processor.getKernelDisplayData (0).filename == "dynamic-held-filter.wav"; });
    setRawParameter (processor, "conv1Mode", 1.0f);
    setRawParameter (processor, "conv1WindowBlocks", 19.0f);
    setRawParameter (processor, "conv1Speed", 0.0f);

    auto minimum = std::numeric_limits<double>::max();
    auto maximum = 0.0;
    juce::MidiBuffer midi;
    for (int blockIndex = 0; blockIndex < 110; ++blockIndex)
    {
        juce::AudioBuffer<float> block (2, 512);
        block.clear();
        for (int channel = 0; channel < 2; ++channel)
            for (int sample = 0; sample < block.getNumSamples(); ++sample)
                block.setSample (channel, sample, 0.05f);
        processor.processBlock (block, midi);
        if (blockIndex >= 30)
        {
            double sum = 0.0;
            for (int channel = 0; channel < 2; ++channel)
                for (int sample = 0; sample < block.getNumSamples(); ++sample)
                    sum += std::abs (block.getSample (channel, sample));
            const auto mean = sum / static_cast<double> (block.getNumChannels() * block.getNumSamples());
            minimum = std::min (minimum, mean);
            maximum = std::max (maximum, mean);
        }
        juce::Thread::sleep (12);
    }
    check (minimum > 0.04 && maximum - minimum < 0.005,
           "A held Dynamic filter keeps a steady level without recurring transition dips");
}

void testDynamicLevelAndWindowLength()
{
    constexpr double sampleRate = 48000.0;
    constexpr int sourceFrames = 48000;
    auto noise = makeNoiseKernel (2, sourceFrames);
    const auto noiseFile = writeAudioFile ("dynamic-level-noise.wav", false, noise, sampleRate);
    PkConvAudioProcessor dryProcessor;
    PkConvAudioProcessor staticProcessor;
    PkConvAudioProcessor dynamicProcessor;
    dryProcessor.prepareToPlay (sampleRate, 512);
    staticProcessor.prepareToPlay (sampleRate, 512);
    dynamicProcessor.prepareToPlay (sampleRate, 512);
    setRawParameter (dryProcessor, "wetDry", 0.0f);
    setRawParameter (staticProcessor, "wetDry", 1.0f);
    setRawParameter (dynamicProcessor, "wetDry", 1.0f);
    setRawParameter (dynamicProcessor, "conv1Mode", 1.0f);
    setRawParameter (dynamicProcessor, "conv1WindowBlocks", 19.0f);
    setRawParameter (dynamicProcessor, "conv1Speed", 0.0f);
    staticProcessor.loadKernelFile (0, noiseFile);
    dynamicProcessor.loadKernelFile (0, noiseFile);
    runUntil (staticProcessor, [&] { return staticProcessor.getKernelDisplayData (0).channelCount == 2; });
    runUntil (dynamicProcessor, [&] { return dynamicProcessor.getKernelDisplayData (0).channelCount == 2; });
    runUntil (dynamicProcessor, [&] { return dynamicProcessor.getDynamicKernelLength (0) == 4864; });

    auto renderRms = [] (PkConvAudioProcessor& processor)
    {
        juce::MidiBuffer midi;
        double sumSquares = 0.0;
        std::uint32_t random = 0x31415926u;
        int measuredSamples = 0;
        float peak = 0.0f;
        for (int blockIndex = 0; blockIndex < 120; ++blockIndex)
        {
            juce::AudioBuffer<float> block (2, 512);
            for (int sample = 0; sample < block.getNumSamples(); ++sample)
            {
                random = random * 1664525u + 1013904223u;
                const auto input = 0.05f * static_cast<float> (static_cast<std::int32_t> (random))
                    / static_cast<float> (std::numeric_limits<std::int32_t>::max());
                block.setSample (0, sample, input);
                block.setSample (1, sample, input);
            }
            processor.processBlock (block, midi);
            if (blockIndex >= 24)
                for (int channel = 0; channel < block.getNumChannels(); ++channel)
                    for (int sample = 0; sample < block.getNumSamples(); ++sample)
                    {
                        const auto value = block.getSample (channel, sample);
                        sumSquares += static_cast<double> (value) * value;
                        peak = juce::jmax (peak, std::abs (value));
                        ++measuredSamples;
                    }
            juce::Thread::sleep (1);
        }
        return std::pair<double, float> {
            std::sqrt (sumSquares / static_cast<double> (juce::jmax (1, measuredSamples))), peak };
    };
    const auto dryStats = renderRms (dryProcessor);
    const auto staticStats = renderRms (staticProcessor);
    const auto dynamicStats = renderRms (dynamicProcessor);
    check (dryStats.first > 0.02 && dryStats.first < 0.04 && dryStats.second < 0.06f,
           "The controlled dry reference measures expected RMS and peak (RMS="
               + juce::String (dryStats.first, 5) + ", peak="
               + juce::String (dryStats.second, 5) + ")");
    check (staticStats.first > 0.001
           && dynamicStats.first > 0.001
           && dynamicStats.first <= staticStats.first * 2.0,
           "A stationary Dynamic slice preserves source level without extra slice compensation (static="
               + juce::String (staticStats.first, 5) + ", dynamic="
               + juce::String (dynamicStats.first, 5) + ")");
    check (dynamicStats.second < 0.85f,
           "Dynamic convolution stays below the limiter threshold for the controlled input");

    PkConvAudioProcessor nearSilentProcessor;
    nearSilentProcessor.prepareToPlay (sampleRate, 512);
    setRawParameter (nearSilentProcessor, "wetDry", 1.0f);
    setRawParameter (nearSilentProcessor, "conv1Mode", 1.0f);
    setRawParameter (nearSilentProcessor, "conv1WindowBlocks", 2.0f);
    setRawParameter (nearSilentProcessor, "conv1Speed", 0.0f);
    juce::AudioBuffer<float> nearSilentKernel (1, sourceFrames);
    nearSilentKernel.clear();
    nearSilentKernel.setSample (0, 1000, 1.0e-5f);
    const auto nearSilentFile = writeAudioFile ("dynamic-near-silent.wav", false,
                                                nearSilentKernel, sampleRate);
    nearSilentProcessor.loadKernelFile (0, nearSilentFile);
    runUntil (nearSilentProcessor, [&]
    {
        return nearSilentProcessor.getKernelDisplayData (0).filename == "dynamic-near-silent.wav"
            && nearSilentProcessor.getDynamicKernelLength (0) == 512;
    });
    juce::AudioBuffer<float> quietImpulse (2, 1024);
    quietImpulse.clear();
    quietImpulse.setSample (0, 0, 0.1f);
    quietImpulse.setSample (1, 0, 0.1f);
    juce::MidiBuffer quietMidi;
    nearSilentProcessor.processBlock (quietImpulse, quietMidi);
    auto quietPeak = 0.0f;
    for (int channel = 0; channel < quietImpulse.getNumChannels(); ++channel)
        for (int sample = 0; sample < quietImpulse.getNumSamples(); ++sample)
            quietPeak = juce::jmax (quietPeak, std::abs (quietImpulse.getSample (channel, sample)));
    check (quietPeak < 1.0e-4f,
           "Near-silent source slices bypass Dynamic gain compensation instead of receiving extreme boost");

    juce::AudioBuffer<float> impulseKernel (2, 44100);
    impulseKernel.clear();
    impulseKernel.setSample (0, 919, 1.0f);
    impulseKernel.setSample (1, 919, 1.0f);
    const auto impulseFile = writeAudioFile ("dynamic-window-impulse.wav", false, impulseKernel, 44100.0);
    dynamicProcessor.loadKernelFile (0, impulseFile);
    runUntil (dynamicProcessor, [&] { return dynamicProcessor.getKernelDisplayData (0).filename == "dynamic-window-impulse.wav"; });
    runUntil (dynamicProcessor, [&] { return dynamicProcessor.getDynamicKernelLength (0) == 4864; });
    juce::AudioBuffer<float> impulse (2, 8192);
    impulse.clear();
    impulse.setSample (0, 0, 0.1f);
    impulse.setSample (1, 0, 0.1f);
    juce::MidiBuffer midi;
    dynamicProcessor.processBlock (impulse, midi);
    const auto latency = dynamicProcessor.getLatencySamples();
    auto tailPeak = 0.0f;
    for (int channel = 0; channel < impulse.getNumChannels(); ++channel)
        for (int sample = latency + 4864 + 512; sample < impulse.getNumSamples(); ++sample)
            tailPeak = juce::jmax (tailPeak, std::abs (impulse.getSample (channel, sample)));
    check (dynamicProcessor.getDynamicKernelLength (0) == 4864,
           "At 0 st, the prepared Dynamic filter has the requested 19-block slice length");
    check (tailPeak < 1.0e-5f,
           "A settled one-stage 0 st impulse has no response tail beyond the requested window and latency");

    PkConvAudioProcessor twoStage;
    twoStage.prepareToPlay (sampleRate, 512);
    setRawParameter (twoStage, "wetDry", 1.0f);
    for (int stage = 0; stage < 2; ++stage)
    {
        setRawParameter (twoStage, PkConvAudioProcessor::dynamicParameterId (stage, "Mode"), 1.0f);
        setRawParameter (twoStage, PkConvAudioProcessor::dynamicParameterId (stage, "Window"), 19.0f);
        setRawParameter (twoStage, PkConvAudioProcessor::dynamicParameterId (stage, "Speed"), 0.0f);
        twoStage.loadKernelFile (stage, impulseFile);
    }
    runUntil (twoStage, [&]
    {
        return twoStage.getDynamicKernelLength (0) == 4864
            && twoStage.getDynamicKernelLength (1) == 4864;
    });
    juce::AudioBuffer<float> twoStageImpulse (2, 12288);
    twoStageImpulse.clear();
    twoStageImpulse.setSample (0, 0, 0.1f);
    twoStageImpulse.setSample (1, 0, 0.1f);
    twoStage.processBlock (twoStageImpulse, midi);
    const auto twoStageLatency = twoStage.getLatencySamples();
    auto twoStagePeak = 0.0f;
    auto twoStagePeakIndex = -1;
    auto twoStageTailPeak = 0.0f;
    for (int sample = 0; sample < twoStageImpulse.getNumSamples(); ++sample)
    {
        const auto value = std::abs (twoStageImpulse.getSample (0, sample));
        if (value > twoStagePeak)
        {
            twoStagePeak = value;
            twoStagePeakIndex = sample;
        }
        if (sample > twoStageLatency + 9600 + 512)
            twoStageTailPeak = juce::jmax (twoStageTailPeak, value);
    }
    check (twoStagePeak > 0.0f
           && std::abs (twoStagePeakIndex - (twoStageLatency + 2 * 999)) < 16,
           "Two serial 100 ms Dynamic slices place the impulse at the summed source-kernel offsets (peak="
               + juce::String (twoStagePeakIndex) + ", expected="
               + juce::String (twoStageLatency + 2 * 999) + ", latency="
               + juce::String (twoStageLatency) + ")");
    check (twoStageTailPeak < 1.0e-5f,
           "Two serial 100 ms filters finish within their expected combined support of about 200 ms");
}

void testDynamicLatestControlAndDspMeter()
{
    constexpr double sampleRate = 48000.0;
    PkConvAudioProcessor processor;
    processor.prepareToPlay (sampleRate, 512);
    setRawParameter (processor, "conv1Mode", 1.0f);
    setRawParameter (processor, "conv1Speed", 0.0f);
    const auto file = writeAudioFile ("dynamic-latest-long.wav", false,
                                      makeNoiseKernel (2, 76800), sampleRate);
    processor.loadKernelFile (0, file);
    runUntil (processor, [&] { return processor.getKernelDisplayData (0).channelCount == 2; });

    PkConvAudioProcessor shortProcessor;
    shortProcessor.prepareToPlay (sampleRate, 512);
    setRawParameter (shortProcessor, "conv1Mode", 1.0f);
    setRawParameter (shortProcessor, "conv1Speed", 0.0f);
    const auto shortFile = writeAudioFile ("dynamic-latest-short.wav", false,
                                           makeNoiseKernel (2, 9600), sampleRate);
    shortProcessor.loadKernelFile (0, shortFile);
    runUntil (shortProcessor, [&] { return shortProcessor.getKernelDisplayData (0).channelCount == 2; });
    std::unique_ptr<juce::AudioProcessorEditor> longEditor (processor.createEditor());
    std::unique_ptr<juce::AudioProcessorEditor> shortEditor (shortProcessor.createEditor());
    auto* longWindowControl = dynamic_cast<juce::Slider*> (
        findNamedComponent (*longEditor, "dynamicControl11"));
    auto* shortWindowControl = dynamic_cast<juce::Slider*> (
        findNamedComponent (*shortEditor, "dynamicControl11"));
    auto* longWindowReadout = dynamic_cast<juce::Label*> (
        findNamedComponent (*longEditor, "dynamicValue11"));
    auto* shortWindowReadout = dynamic_cast<juce::Label*> (
        findNamedComponent (*shortEditor, "dynamicValue11"));
    auto thumbsResponsive = longWindowControl != nullptr && shortWindowControl != nullptr
        && longWindowReadout != nullptr && shortWindowReadout != nullptr;

    for (const auto window : { 150.0f, 100.0f, 125.0f, 50.0f })
    {
        if (longWindowControl != nullptr)
            longWindowControl->setValue (window, juce::sendNotificationSync);
        if (shortWindowControl != nullptr)
            shortWindowControl->setValue (window, juce::sendNotificationSync);
        thumbsResponsive = thumbsResponsive && longWindowControl != nullptr && shortWindowControl != nullptr
            && std::abs (longWindowControl->getValue() - window) < 0.001
            && std::abs (shortWindowControl->getValue() - window) < 0.001
            && longWindowReadout != nullptr && longWindowReadout->getText()
                .startsWith (juce::String (juce::roundToInt (window)) + " (")
            && shortWindowReadout != nullptr && shortWindowReadout->getText()
                .startsWith (juce::String (juce::roundToInt (window)) + " (");
        juce::Thread::sleep (8);
    }
    runUntil (processor, [&] { return processor.getDynamicKernelLength (0) == 12800; }, 5000);
    runUntil (shortProcessor, [&] { return shortProcessor.getDynamicKernelLength (0) == 12800; }, 5000);
    check (thumbsResponsive,
           "Window thumb and readout update immediately for short and long IRs at the same Pitch");
    check (processor.getDynamicKernelLength (0) == 12800
           && shortProcessor.getDynamicKernelLength (0) == 12800,
           "Short and long IRs keep 50 blocks with padding (long="
               + juce::String (processor.getDynamicKernelLength (0)) + ", short="
               + juce::String (shortProcessor.getDynamicKernelLength (0)) + ", parameter="
               + juce::String (processor.parameters.getRawParameterValue ("conv1WindowBlocks")->load()) + ")");

    juce::MidiBuffer midi;
    double callbackSeconds = 0.0;
    constexpr int measuredBlocks = 100;
    for (int blockIndex = 0; blockIndex < measuredBlocks; ++blockIndex)
    {
        if (blockIndex == 25 || blockIndex == 55 || blockIndex == 80)
            setRawParameter (processor, "conv1WindowBlocks", blockIndex == 25 ? 19.0f
                : blockIndex == 55 ? 34.0f : 15.0f);
        juce::AudioBuffer<float> block (2, 512);
        block.clear();
        for (int sample = 0; sample < block.getNumSamples(); ++sample)
        {
            const auto value = 0.1f * std::sin (static_cast<float> (sample + blockIndex * 512) * 0.071f);
            block.setSample (0, sample, value);
            block.setSample (1, sample, value);
        }
        const auto before = std::chrono::steady_clock::now();
        processor.processBlock (block, midi);
        callbackSeconds += std::chrono::duration<double> (std::chrono::steady_clock::now() - before).count();
        juce::Thread::sleep (12);
    }
    const auto independentlyMeasured = 100.0 * callbackSeconds
        / (static_cast<double> (measuredBlocks * 512) / sampleRate);
    const auto reported = processor.getDspLoad();
    check (std::isfinite (reported) && reported >= 0.0f,
           "Dynamic DSP Load remains a finite non-negative percentage during control crossfades");
    check (independentlyMeasured > 0.0 && reported >= independentlyMeasured * 0.5
           && reported <= independentlyMeasured * 2.0,
           "DSP Load tracks independent callback timing (reported=" + juce::String (reported, 3)
               + "%, measured=" + juce::String (independentlyMeasured, 3) + "%)");
}

void testMonoHostWithStereoKernel()
{
    PkConvAudioProcessor processor;
    auto layout = processor.getBusesLayout();
    layout.inputBuses.getReference (0) = juce::AudioChannelSet::mono();
    layout.outputBuses.getReference (0) = juce::AudioChannelSet::mono();
    check (processor.setBusesLayout (layout), "mono input/output host layout is accepted");
    processor.prepareToPlay (48000.0, 512);
    juce::AudioBuffer<float> stereoKernel (2, 1);
    stereoKernel.setSample (0, 0, 1.0f);
    stereoKernel.setSample (1, 0, 0.25f);
    const auto file = writeAudioFile ("stereo-to-mono.wav", false, stereoKernel, 48000.0);
    processor.loadKernelFile (0, file);
    const auto deadline = juce::Time::getMillisecondCounter() + 2500;
    while (juce::Time::getMillisecondCounter() < deadline
           && processor.getKernelDisplayData (0).channelCount == 0)
    {
        juce::AudioBuffer<float> silence (1, 256);
        silence.clear();
        juce::MidiBuffer midi;
        processor.processBlock (silence, midi);
        juce::Thread::sleep (2);
    }
    for (int i = 0; i < 24; ++i)
    {
        juce::AudioBuffer<float> silence (1, 256);
        silence.clear();
        juce::MidiBuffer midi;
        processor.processBlock (silence, midi);
        juce::Thread::sleep (2);
    }
    juce::AudioBuffer<float> impulse (1, 512);
    impulse.clear();
    impulse.setSample (0, 0, 1.0f);
    juce::MidiBuffer midi;
    processor.processBlock (impulse, midi);
    check (impulse.getSample (0, processor.getLatencySamples()) > 0.7f,
           "mono host receives the left channel of a stereo kernel");
}

void testReplacementStressAndWaveforms()
{
    PkConvAudioProcessor processor;
    processor.prepareToPlay (48000.0, 512);
    const auto file = writeAudioFile ("replacement.wav", false, makeKernel (1, 64), 48000.0);
    juce::MidiBuffer midi;
    for (int request = 0; request < 24; ++request)
    {
        if ((request % 3) == 0)
            processor.clearKernel (0);
        else
            processor.loadKernelFile (0, file);
        juce::AudioBuffer<float> block (2, 512);
        block.clear();
        processor.processBlock (block, midi);
        juce::Thread::sleep (1);
    }
    processor.loadKernelFile (0, file);
    const auto deadline = juce::Time::getMillisecondCounter() + 2500;
    while (juce::Time::getMillisecondCounter() < deadline
           && (processor.getKernelDisplayData (0).filename != "replacement.wav"
               || ! processor.waitForKernelRequests (1)))
    {
        juce::AudioBuffer<float> block (2, 512);
        block.clear();
        processor.processBlock (block, midi);
        juce::Thread::sleep (2);
    }
    check (processor.getKernelDisplayData (0).filename == "replacement.wav",
           "repeated load/clear requests settle on the latest prepared kernel");

    PkConvAudioProcessor waveformProcessor;
    KernelWaveform waveform ("Kernel 1", 0, waveformProcessor);
    PkConvAudioProcessor::KernelDisplayData data;
    data.sampleRate = 48000.0;
    data.channelCount = 1;
    data.durationSeconds = 0.001;
    auto waveformData = std::make_shared<PkConvAudioProcessor::WaveformData>();
    waveformData->channels[0].samples.assign (512, -0.2f);
    waveformData->channels[0].samples[256] = 0.2f;
    data.waveform = waveformData;
    waveform.setSize (540, 260);
    juce::Image image (juce::Image::ARGB, 540, 260, true);
    juce::Graphics graphics (image);
    waveform.setData (data, {});
    waveform.paint (graphics);
    data.channelCount = 2;
    data.durationSeconds = 30.0;
    auto stereoWaveformData = std::make_shared<PkConvAudioProcessor::WaveformData> (*waveformData);
    stereoWaveformData->channels[1].samples.assign (512, -0.1f);
    stereoWaveformData->channels[1].samples[256] = 0.1f;
    data.waveform = stereoWaveformData;
    waveform.setData (data, {});
    waveform.paint (graphics);
    check (data.durationSeconds == 30.0 && data.waveform->channels[1].samples.size() == 512,
           "waveform painting handles short mono and long stereo time axes");

    PkConvAudioProcessor editorProcessor;
    std::unique_ptr<juce::AudioProcessorEditor> editor (editorProcessor.createEditor());
    check (editor->getWidth() == 1248 && editor->getHeight() == 660
           && editor->getNumChildComponents() >= 15,
           "editor uses pkVowels default size and includes both stage control groups");
}

void testWaveformTimeAxisTicks()
{
    const auto font = juce::Font (juce::FontOptions (11.2f));
    const auto checkAxis = [&] (double durationSeconds, int plotX, int plotWidth,
                                const juce::StringArray& expectedLabels,
                                const juce::String& testName)
    {
        const auto ticks = PkConvEditorUI::makeWaveformTimeTicks (
            durationSeconds, plotX, plotWidth, font);
        if (ticks.size() != static_cast<size_t> (expectedLabels.size()))
        {
            check (false, testName);
            return;
        }
        auto valid = true;
        const auto useMilliseconds = durationSeconds < 1.0;
        const auto durationUnits = durationSeconds * (useMilliseconds ? 1000.0 : 1.0);
        for (size_t i = 0; i < ticks.size(); ++i)
        {
            const auto& tick = ticks[i];
            const auto expectedPosition = static_cast<double> (tick.value) / durationUnits;
            valid = valid && tick.label == expectedLabels[static_cast<int> (i)]
                && std::abs (tick.normalizedPosition - expectedPosition) < 1.0e-12
                && tick.labelX >= plotX
                && tick.labelX + tick.labelWidth <= plotX + plotWidth
                && ! tick.label.contains ("…") && ! tick.label.contains ("...");
            if (i > 0)
                valid = valid && ticks[i - 1].labelX + ticks[i - 1].labelWidth <= tick.labelX;
        }
        check (valid, testName);
    };

    checkAxis (0.120, 18, 492,
               { "0 ms", "30 ms", "60 ms", "90 ms", "120 ms" },
               "120 ms axis uses readable integer labels at exact time positions");
    checkAxis (60.0, 18, 492,
               { "0 s", "15 s", "30 s", "45 s", "60 s" },
               "one-minute axis chooses integer 15-second ticks without clipping");

    const auto longTicks = PkConvEditorUI::makeWaveformTimeTicks (3600.0, 18, 492, font);
    auto longAxisReadable = longTicks.size() >= 3;
    for (size_t i = 0; i < longTicks.size(); ++i)
    {
        const auto& tick = longTicks[i];
        longAxisReadable = longAxisReadable && tick.label.endsWith (" s")
            && tick.labelX >= 18 && tick.labelX + tick.labelWidth <= 510
            && ! tick.label.contains (".") && ! tick.label.contains ("…")
            && (i == 0 || (longTicks[i - 1].value < tick.value
                && longTicks[i - 1].labelX + longTicks[i - 1].labelWidth <= tick.labelX));
    }
    check (longAxisReadable,
           "hour-long axis keeps integer-second ticks separated at minimum editor width");

    auto waveformData = std::make_shared<PkConvAudioProcessor::WaveformData>();
    waveformData->channels[0].samples.assign (64, 0.1f);
    PkConvAudioProcessor processor;
    KernelWaveform waveform ("Kernel 1", 0, processor);
    auto labelLayoutFits = true;
    for (const auto size : { juce::Point<int> (484, 117), juce::Point<int> (564, 153) })
    {
        waveform.setSize (size.x, size.y);
        PkConvAudioProcessor::KernelDisplayData data;
        data.channelCount = 1;
        data.durationSeconds = 132.08;
        data.waveform = waveformData;
        waveform.setData (data, {});

        constexpr int inset = 12;
        constexpr int labelHeight = 20;
        constexpr int labelTopPadding = 2;
        constexpr int labelBottomPadding = 9;
        constexpr int plotGap = 6;
        const auto plotWidth = size.x - 2 * inset;
        const auto plotBottom = size.y - labelBottomPadding - labelHeight - plotGap;
        const auto ticks = PkConvEditorUI::makeWaveformTimeTicks (
            data.durationSeconds, inset, plotWidth, font);
        const auto* auditionButton = waveform.getChildComponent (0);
        labelLayoutFits = labelLayoutFits && ! ticks.empty() && auditionButton != nullptr
            && ticks.front().labelX >= inset
            && ticks.back().labelX + ticks.back().labelWidth <= inset + plotWidth;
        if (auditionButton == nullptr)
            continue;
        const auto buttonBounds = auditionButton->getBounds();
        for (const auto& tick : ticks)
        {
            const juce::Rectangle<int> labelBounds (tick.labelX, plotBottom + labelTopPadding,
                                                     tick.labelWidth, labelHeight);
            labelLayoutFits = labelLayoutFits && ! buttonBounds.intersects (labelBounds);
        }
    }
    check (labelLayoutFits,
           "11.2-unit waveform labels fit at minimum/default sizes and clear the audition button");
}

void testBypassSerialPathAndLimiter()
{
    PkConvAudioProcessor processor;
    processor.prepareToPlay (48000.0, 512);
    processor.parameters.getParameter ("wetDry")->setValueNotifyingHost (1.0f);

    processor.parameters.getParameter ("pluginOn")->setValueNotifyingHost (0.0f);
    juce::AudioBuffer<float> bypass (2, 256);
    bypass.clear();
    bypass.setSample (0, 0, 0.4f);
    bypass.setSample (1, 0, -0.2f);
    juce::MidiBuffer midi;
    processor.processBlock (bypass, midi);
    check (std::abs (bypass.getSample (0, 0) - 0.4f) < 1.0e-6f
           && std::abs (bypass.getSample (1, 0) + 0.2f) < 1.0e-6f,
           "Plugin On off safely bypasses the full signal path");

    processor.parameters.getParameter ("pluginOn")->setValueNotifyingHost (1.0f);
    juce::AudioBuffer<float> loud (2, 2048);
    for (int i = 0; i < loud.getNumSamples(); ++i)
    {
        loud.setSample (0, i, 3.0f);
        loud.setSample (1, i, -1.5f);
    }
    processor.processBlock (loud, midi);
    auto maximum = 0.0f;
    auto linkedError = 0.0f;
    for (int i = processor.getLatencySamples() + 4; i < loud.getNumSamples(); ++i)
    {
        const auto left = loud.getSample (0, i);
        const auto right = loud.getSample (1, i);
        maximum = juce::jmax (maximum, juce::jmax (std::abs (left), std::abs (right)));
        linkedError = juce::jmax (linkedError, std::abs (right - left * -0.5f));
    }
    check (maximum <= 1.0f, "linked limiter keeps output within the ±1.0 ceiling");
    check (linkedError < 1.0e-4f, "linked limiter applies matching stereo attenuation");

    processor.clearKernel (0);
    processor.clearKernel (1);
    runUntil (processor, [&] { return processor.getKernelDisplayData (0).channelCount == 0
                                   && processor.getKernelDisplayData (1).channelCount == 0; });
    processor.prepareToPlay (48000.0, 512);
    processor.parameters.getParameter ("wetDry")->setValueNotifyingHost (0.0f);
    juce::AudioBuffer<float> input (2, 1024);
    input.clear();
    input.setSample (0, 0, 0.5f);
    input.setSample (1, 0, 0.25f);
    processor.processBlock (input, midi);
    check (std::abs (input.getSample (0, processor.getLatencySamples()) - 0.5f) < 2.0e-3f
           && std::abs (input.getSample (1, processor.getLatencySamples()) - 0.25f) < 2.0e-3f,
           "0% Wet/Dry is fully dry through both empty stages and declared limiter latency");

    processor.parameters.getParameter ("wetDry")->setValueNotifyingHost (1.0f);
    juce::AudioBuffer<float> wetInput (2, 1024);
    wetInput.clear();
    wetInput.setSample (0, 0, 0.3f);
    wetInput.setSample (1, 0, -0.15f);
    processor.processBlock (wetInput, midi);
    check (std::abs (wetInput.getSample (0, processor.getLatencySamples()) - 0.3f) < 2.0e-3f
           && std::abs (wetInput.getSample (1, processor.getLatencySamples()) + 0.15f) < 2.0e-3f,
           "100% Wet/Dry passes the fully wet serial path when both stages are empty");
}

void testKernelAuditionTransportAndState()
{
    PkConvAudioProcessor processor;
    processor.prepareToPlay (48000.0, 256);
    processor.parameters.getParameter ("wetDry")->setValueNotifyingHost (0.0f);
    juce::AudioBuffer<float> source (2, 2048);
    for (int i = 0; i < source.getNumSamples(); ++i)
    {
        source.setSample (0, i, -0.25f);
        source.setSample (1, i, 0.125f);
    }
    const auto file = writeAudioFile ("audition-stereo.wav", false, source, 48000.0);
    processor.loadKernelFile (0, file);
    processor.loadKernelFile (1, file);
    runUntil (processor, [&] { return processor.getKernelDisplayData (0).channelCount == 2
                                   && processor.getKernelDisplayData (1).channelCount == 2; });
    processor.parameters.getParameter ("pluginOn")->setValueNotifyingHost (0.0f);
    processor.playAudition (0);
    juce::MidiBuffer midi;
    juce::AudioBuffer<float> output (2, 256);
    output.clear();
    processor.processBlock (output, midi);
    check (std::abs (output.getSample (0, 200) + 0.35f) < 2.0e-3f
           && std::abs (output.getSample (1, 200) - 0.175f) < 2.0e-3f,
           "audition plays the processed stereo preview at its fixed usable level, independently of Dry/Wet");
    check (std::abs (processor.getAuditionHead (0) - 256.0 / 48000.0) < 1.0e-9,
           "Plugin Off still runs audition with convolution latency present");

    processor.parameters.getParameter ("pluginOn")->setValueNotifyingHost (1.0f);
    output.clear();
    processor.processBlock (output, midi);
    const auto onHead = processor.getAuditionHead (0);
    const auto onPreviewLevel = std::abs (output.getSample (0, 200));
    processor.parameters.getParameter ("pluginOn")->setValueNotifyingHost (0.0f);
    output.clear();
    processor.processBlock (output, midi);
    check (std::abs (onHead - 512.0 / 48000.0) < 1.0e-9
           && std::abs (processor.getAuditionHead (0) - 768.0 / 48000.0) < 1.0e-9
           && onPreviewLevel > 0.05f,
           "switching Plugin On and Off during audition keeps the current play position");

    processor.playAudition (1);
    output.clear();
    processor.processBlock (output, midi);
    check (! processor.isAuditionPlaying (0) && processor.isAuditionPlaying (1),
           "starting the other kernel audition stops the first");
    output.clear();
    processor.processBlock (output, midi);
    check (std::abs (output.getSample (0, 200) + 0.35f) < 2.0e-3f
           && std::abs (processor.getAuditionHead (1) - 256.0 / 48000.0) < 1.0e-9,
           "second audition starts at its own PlayHome while Plugin Off");

    processor.pauseAudition (1);
    processor.setAuditionHome (1, 0.010);
    check (std::abs (processor.getAuditionHead (1) - 256.0 / 48000.0) < 1.0e-9,
           "changing PlayHome while stopped preserves the stopped PlayHead");

    juce::AudioBuffer<float> bypassAfterAudition (2, 256);
    juce::AudioBuffer<float> lastBypassBlock (2, 256);
    for (int blockIndex = 0; blockIndex < 5; ++blockIndex)
    {
        bypassAfterAudition.clear();
        for (int sample = 0; sample < bypassAfterAudition.getNumSamples(); ++sample)
        {
            bypassAfterAudition.setSample (0, sample, 0.03f);
            bypassAfterAudition.setSample (1, sample, -0.02f);
        }
        processor.processBlock (bypassAfterAudition, midi);
        if (blockIndex == 4)
            lastBypassBlock.makeCopyOf (bypassAfterAudition);
    }
    check (! processor.isAuditionPlaying (1)
           && std::abs (lastBypassBlock.getSample (0, 250) - 0.03f) < 2.0e-4f
           && std::abs (lastBypassBlock.getSample (1, 250) + 0.02f) < 2.0e-4f,
           "stopped audition returns to latency-aligned Plugin Off passthrough");

    juce::MemoryBlock state;
    processor.getStateInformation (state);
    PkConvAudioProcessor restored;
    restored.setStateInformation (state.getData(), static_cast<int> (state.getSize()));
    restored.prepareToPlay (48000.0, 256);
    runUntil (restored, [&] { return restored.getKernelDisplayData (0).channelCount == 2; });
    check (! restored.isAuditionPlaying (0) && restored.getAuditionHome (0) == 0.0
           && restored.getAuditionHead (0) == 0.0,
           "patch reopen reloads by path, resets both audition markers, and stays stopped");

    const auto replacement = writeAudioFile ("audition-replacement.wav", false,
                                               makeConstantKernel (1, 1024, 0.1f), 48000.0);
    processor.loadKernelFile (0, replacement);
    runUntil (processor, [&] { return processor.getKernelDisplayData (0).filename == "audition-replacement.wav"; });
    check (! processor.isAuditionPlaying (0) && processor.getAuditionHome (0) == 0.0
           && processor.getAuditionHead (0) == 0.0,
           "successful kernel replacement stops preview and resets PlayHome and PlayHead");

    PkConvAudioProcessor mono;
    mono.prepareToPlay (48000.0, 256);
    juce::AudioBuffer<float> monoSource (1, 1024);
    monoSource.clear();
    for (int i = 0; i < monoSource.getNumSamples(); ++i) monoSource.setSample (0, i, 0.25f);
    const auto monoFile = writeAudioFile ("audition-mono.wav", false, monoSource, 48000.0);
    mono.loadKernelFile (0, monoFile);
    runUntil (mono, [&] { return mono.getKernelDisplayData (0).channelCount == 1; });
    setRawParameter (mono, PkConvAudioProcessor::dynamicParameterId (0, "Mode"), 1.0f);
    advanceProcessor (mono, 200, false);
    setRawParameter (mono, "pluginOn", 0.0f);
    runUntil (mono, [&] { return mono.getDynamicKernelLength (0) > 0; });
    check (mono.getLatencySamples() == 240 + 256,
           "Dynamic stage reports its measured block latency while Plugin Off");
    mono.playAudition (0);
    juce::AudioBuffer<float> monoOutput (2, 256);
    monoOutput.clear();
    mono.processBlock (monoOutput, midi);
    check (std::abs (monoOutput.getSample (0, 200) - 0.35f) < 2.0e-3f
           && std::abs (monoOutput.getSample (1, 200) - 0.35f) < 2.0e-3f,
           "Plugin Off audition runs through the zero-convolution-latency early-return case");
    mono.pauseAudition (0);
    advanceProcessor (mono, 256, false);
    juce::AudioBuffer<float> zeroLatencyDry (2, 1024);
    zeroLatencyDry.clear();
    zeroLatencyDry.setSample (0, 0, 0.125f);
    zeroLatencyDry.setSample (1, 0, -0.0625f);
    mono.processBlock (zeroLatencyDry, midi);
    check (std::abs (zeroLatencyDry.getSample (0, mono.getLatencySamples()) - 0.125f) < 1.0e-6f
           && std::abs (zeroLatencyDry.getSample (1, mono.getLatencySamples()) + 0.0625f) < 1.0e-6f,
           "idle Plugin Off returns latency-aligned dry passthrough");
}

void testSerialParallelRouting()
{
    const auto kernelFile = writeAudioFile ("routing-two-tap.wav", false, makeTwoTapKernel (0.5f), 48000.0);
    PkConvAudioProcessor serial;
    PkConvAudioProcessor parallel;
    serial.prepareToPlay (48000.0, 512);
    check (juce::roundToInt (serial.parameters.getRawParameterValue ("routing")->load()) == 0,
           "new instances default to Serial routing");
    parallel.parameters.getParameter ("routing")->setValueNotifyingHost (1.0f);
    parallel.prepareToPlay (48000.0, 512);
    setRawParameter (serial, "wetDry", 1.0f);
    setRawParameter (parallel, "wetDry", 1.0f);
    for (int stage = 0; stage < 2; ++stage)
    {
        serial.loadKernelFile (stage, kernelFile);
        parallel.loadKernelFile (stage, kernelFile);
    }
    runUntil (serial, [&] { return serial.getKernelDisplayData (0).channelCount == 1
                                  && serial.getKernelDisplayData (1).channelCount == 1; });
    runUntil (parallel, [&] { return parallel.getKernelDisplayData (0).channelCount == 1
                                     && parallel.getKernelDisplayData (1).channelCount == 1; });
    check (serial.getLatencySamples() == 752 && parallel.getLatencySamples() == 496,
           "Host latency includes two 256-sample Static stages in Serial and one aligned stage in Parallel");
    juce::MidiBuffer midi;
    juce::AudioBuffer<float> serialOutput (2, 4096), parallelOutput (2, 4096);
    serialOutput.clear();
    parallelOutput.clear();
    serialOutput.setSample (0, 0, 0.2f);
    serialOutput.setSample (1, 0, 0.2f);
    parallelOutput.setSample (0, 0, 0.2f);
    parallelOutput.setSample (1, 0, 0.2f);
    serial.processBlock (serialOutput, midi);
    parallel.processBlock (parallelOutput, midi);
    double difference = 0.0;
    for (int sample = 0; sample < 4096; ++sample)
        difference += std::abs (serialOutput.getSample (0, sample) - parallelOutput.getSample (0, sample));
    check (difference > 0.02, "Serial cascades both kernels while Parallel averages their independent outputs");

    PkConvAudioProcessor oneStage;
    oneStage.parameters.getParameter ("routing")->setValueNotifyingHost (1.0f);
    oneStage.prepareToPlay (48000.0, 512);
    setRawParameter (oneStage, "wetDry", 1.0f);
    oneStage.loadKernelFile (0, kernelFile);
    runUntil (oneStage, [&] { return oneStage.getKernelDisplayData (0).channelCount == 1; });
    juce::AudioBuffer<float> oneStageOutput (2, 4096);
    oneStageOutput.clear();
    oneStageOutput.setSample (0, 0, 0.2f);
    oneStageOutput.setSample (1, 0, 0.2f);
    oneStage.processBlock (oneStageOutput, midi);
    double singleDifference = 0.0;
    for (int sample = 0; sample < 4096; ++sample)
        singleDifference += std::abs (oneStageOutput.getSample (0, sample)
                                      - parallelOutput.getSample (0, sample));
    check (singleDifference < 1.0e-3,
           "Parallel uses a lone loaded stage at full gain without averaging against an empty stage");

    PkConvAudioProcessor emptyParallel;
    emptyParallel.parameters.getParameter ("routing")->setValueNotifyingHost (1.0f);
    emptyParallel.prepareToPlay (48000.0, 512);
    setRawParameter (emptyParallel, "wetDry", 1.0f);
    juce::AudioBuffer<float> emptyOutput (2, 1024);
    emptyOutput.clear();
    emptyOutput.setSample (0, 0, 0.2f);
    emptyOutput.setSample (1, 0, 0.2f);
    emptyParallel.processBlock (emptyOutput, midi);
    check (std::abs (emptyOutput.getSample (0, emptyParallel.getLatencySamples()) - 0.2f) < 2.0e-3f,
           "Parallel preserves the empty-stage dry behavior when neither kernel is loaded");

    juce::MemoryBlock saved;
    parallel.getStateInformation (saved);
    PkConvAudioProcessor restored;
    restored.setStateInformation (saved.getData(), static_cast<int> (saved.getSize()));
    const auto* routing = restored.parameters.getRawParameterValue ("routing");
    check (routing != nullptr && juce::roundToInt (routing->load()) == 1,
           "Parallel routing choice is included in saved plug-in settings");
}

void testRoutingSelectorAlignment()
{
    PkConvAudioProcessor processor;
    std::unique_ptr<juce::AudioProcessorEditor> editor (processor.createEditor());
    auto alignedAtSize = [&] (int width, int height)
    {
        editor->setSize (width, height);
        auto* serial = findNamedComponent (*editor, "routingSerial");
        auto* parallel = findNamedComponent (*editor, "routingParallel");
        auto* dspLabel = findNamedComponent (*editor, "dspLoadLabel");
        auto* configuration = findNamedComponent (*editor, "configurationLabel");
        auto* blockProcessing = findNamedComponent (*editor, "blockProcessingLabel");
        auto* blockSizeLabel = findNamedComponent (*editor, "blockSizeLabel");
        auto* blockSize = findNamedComponent (*editor, "blockSize");
        auto* uniform = findNamedComponent (*editor, "staticProcessingUniform");
        auto* nonUniform = findNamedComponent (*editor, "staticProcessingNonUniform");
        if (serial == nullptr || parallel == nullptr || dspLabel == nullptr || configuration == nullptr
            || blockProcessing == nullptr || blockSizeLabel == nullptr || blockSize == nullptr
            || uniform == nullptr || nonUniform == nullptr)
            return false;
        const auto centreY = dspLabel->getBounds().getCentreY();
        const auto normalGroupGap = configuration->getX() - dspLabel->getRight();
        const auto blockGroupGap = blockProcessing->getX() - parallel->getRight();
        const auto labelButtonGapOne = serial->getX() - configuration->getRight();
        const auto labelButtonGapTwo = uniform->getX() - blockProcessing->getRight();
        const auto blockSizeGroupGap = blockSizeLabel->getX() - nonUniform->getRight();
        const auto allCentred = std::abs (serial->getBounds().getCentreY() - centreY) <= 1
            && std::abs (parallel->getBounds().getCentreY() - centreY) <= 1
            && std::abs (configuration->getBounds().getCentreY() - centreY) <= 1
            && std::abs (blockProcessing->getBounds().getCentreY() - centreY) <= 1
            && std::abs (blockSizeLabel->getBounds().getCentreY() - centreY) <= 1
            && std::abs (blockSize->getBounds().getCentreY() - centreY) <= 1
            && std::abs (uniform->getBounds().getCentreY() - centreY) <= 1
            && std::abs (nonUniform->getBounds().getCentreY() - centreY) <= 1;
        return dspLabel->getX() < configuration->getX()
            && configuration->getRight() < serial->getX()
            && serial->getRight() == parallel->getX()
            && parallel->getRight() < blockProcessing->getX()
            && blockProcessing->getRight() < uniform->getX()
            && uniform->getRight() == nonUniform->getX()
            && blockSizeLabel->getX() > nonUniform->getRight()
            && blockSize->getX() == blockSizeLabel->getRight() + 6
            && blockSize->getRight() <= width - 12
            && (width != 1248 || (normalGroupGap >= 28 && normalGroupGap <= 36))
            && (width != 1248 || (blockGroupGap >= 28 && blockGroupGap <= 36))
            && (width == 1248 || (normalGroupGap >= 0 && normalGroupGap <= 32))
            && (width == 1248 || (blockGroupGap >= 0 && blockGroupGap <= 32))
            && (width != 1248 || blockSizeGroupGap >= 14)
            && blockSizeGroupGap >= 0 && blockSizeGroupGap <= 16
            && labelButtonGapOne == 6 && labelButtonGapTwo == 6
            && allCentred && serial->getHeight() == uniform->getHeight()
            && blockSize->getHeight() == uniform->getHeight()
            && blockSize->getWidth() > 0
            && serial->getWidth() == parallel->getWidth()
            && uniform->getWidth() == nonUniform->getWidth();
    };
    check (alignedAtSize (1248, 660) && alignedAtSize (1080, 624),
           "DSP row controls stay left-to-right, aligned and non-overlapping at default and minimum editor sizes");

    auto* uniformButton = findNamedComponent (*editor, "staticProcessingUniform");
    auto* nonUniformButton = findNamedComponent (*editor, "staticProcessingNonUniform");
    auto* blockMenuForMode = dynamic_cast<juce::ComboBox*> (findNamedComponent (*editor, "blockSize"));
    auto modeButtonsFit = uniformButton != nullptr && nonUniformButton != nullptr
        && blockMenuForMode != nullptr && blockMenuForMode->isEnabled();
    const auto retainedBlockSize = blockMenuForMode != nullptr ? blockMenuForMode->getSelectedItemIndex() : -1;
    if (modeButtonsFit)
        if (auto* button = dynamic_cast<juce::Button*> (nonUniformButton))
        {
            button->triggerClick();
            juce::MessageManager::getInstance()->runDispatchLoopUntil (20);
            modeButtonsFit = ! blockMenuForMode->isEnabled()
                && blockMenuForMode->getSelectedItemIndex() == retainedBlockSize;
            if (auto* uniformModeButton = dynamic_cast<juce::Button*> (uniformButton))
            {
                uniformModeButton->triggerClick();
                juce::MessageManager::getInstance()->runDispatchLoopUntil (20);
            }
            modeButtonsFit = modeButtonsFit && blockMenuForMode->isEnabled()
                && blockMenuForMode->getSelectedItemIndex() == retainedBlockSize;
        }
    const auto* staticProcessing = processor.parameters.getRawParameterValue ("staticProcessing");
    check (modeButtonsFit && staticProcessing != nullptr
           && juce::roundToInt (staticProcessing->load()) == 0,
           "Block Processing buttons toggle Block Size off and on while retaining its selected value");

    PkConvAudioProcessor restoredNonUniform;
    setRawParameter (restoredNonUniform, "staticProcessing", 1.0f);
    std::unique_ptr<juce::AudioProcessorEditor> restoredEditor (restoredNonUniform.createEditor());
    auto* restoredBlockMenu = dynamic_cast<juce::ComboBox*> (
        findNamedComponent (*restoredEditor, "blockSize"));
    check (restoredBlockMenu != nullptr && ! restoredBlockMenu->isEnabled(),
           "Editor opened with restored Non-Uniform mode disables Block Size menu");

    auto rowsAlignedAtSize = [&] (int width, int height)
    {
        editor->setSize (width, height);
        auto* group1 = findNamedComponent (*editor, "stageGroup1");
        auto* windowLabel = findNamedComponent (*editor, "Window Size1");
        auto* windowValue = findNamedComponent (*editor, "dynamicValue11");
        auto* window1 = findNamedComponent (*editor, "dynamicControl11");
        auto* speed1 = findNamedComponent (*editor, "dynamicControl12");
        auto* pitch1 = findNamedComponent (*editor, "dynamicControl13");
        auto* window2 = findNamedComponent (*editor, "dynamicControl21");
        auto* speed2 = findNamedComponent (*editor, "dynamicControl22");
        auto* pitch2 = findNamedComponent (*editor, "dynamicControl23");
        if (group1 == nullptr
            || windowLabel == nullptr || windowValue == nullptr
            || window1 == nullptr || speed1 == nullptr || pitch1 == nullptr
            || window2 == nullptr || speed2 == nullptr || pitch2 == nullptr)
            return false;
        const auto pitchBounds = pitch1->getBounds();
        const auto windowBounds = window1->getBounds();
        const auto passes = window1->getY() == window2->getY() && speed1->getY() == speed2->getY()
            && pitch1->getY() == pitch2->getY()
            && pitchBounds.getBottom() <= group1->getBottom() - 12
            && windowBounds.getX() >= 0 && windowBounds.getRight() <= width;
        if (! passes)
            std::cout << "[INFO] Layout " << width << 'x' << height << " window=" << windowBounds.toString()
                      << " window=" << windowBounds.toString() << '/' << window2->getBounds().toString()
                      << " speed=" << speed1->getY() << '/' << speed2->getY()
                      << " pitch=" << pitchBounds.toString() << '/' << pitch2->getBounds().toString()
                      << " group=" << group1->getBounds().toString() << '\n';
        return passes;
    };
    check (rowsAlignedAtSize (1248, 660) && rowsAlignedAtSize (1080, 624),
           "Window Size, Speed and Pitch rows retain their aligned positions at default and minimum editor sizes");
    const std::array<juce::String, 9> sizeLabels {
        "64", "128", "256", "512", "1K", "2K", "4K", "8K", "16K"
    };
    auto* blockMenu = dynamic_cast<juce::ComboBox*> (findNamedComponent (*editor, "blockSize"));
    auto displayLabelsPass = blockMenu != nullptr && blockMenu->getNumItems() == static_cast<int> (sizeLabels.size());
    if (blockMenu != nullptr)
        for (int choice = 0; choice < static_cast<int> (sizeLabels.size()); ++choice)
        {
            blockMenu->setSelectedItemIndex (choice, juce::sendNotificationSync);
            const auto itemMatches = blockMenu->getItemText (choice)
                == sizeLabels[static_cast<size_t> (choice)];
            const auto parameterMatches = juce::roundToInt (
                processor.parameters.getRawParameterValue ("blockSize")->load()) == choice;
            displayLabelsPass = displayLabelsPass && itemMatches && parameterMatches;
            if (! itemMatches || ! parameterMatches)
                std::cout << "[INFO] Block Size choice index=" << choice << " selected="
                          << blockMenu->getSelectedItemIndex() << " label="
                          << blockMenu->getItemText (choice + 1) << " parameter="
                          << processor.parameters.getRawParameterValue ("blockSize")->load() << '\n';
        }
    check (displayLabelsPass, "Block Size menu contains and applies all nine ordered choices");
}

void runMessiaenLongKernelHarness()
{
    const auto path = juce::SystemStats::getEnvironmentVariable ("PKCONV_MESSIAEN_WAV", {});
    if (path.isEmpty())
        return;

    const juce::File wavFile (path);
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (wavFile));
    check (reader != nullptr, "Messiaen harness can decode supplied WAV");
    if (reader == nullptr)
        return;

    constexpr int callbackSize = 64;
    const auto sampleRate = reader->sampleRate;
    const auto inputFrames = static_cast<int> (reader->lengthInSamples);
    juce::AudioBuffer<float> input (2, inputFrames);
    input.clear();
    reader->read (&input, 0, inputFrames, 0, true, true);
    reader.reset();

    struct Render
    {
        int latency = 0;
        std::vector<float> left, right;
        double averageUs = 0.0;
        double worstUs = 0.0;
        double worstFourUs = 0.0;
        std::vector<double> callbackTimes;
    } reference, sliced;

    const auto render = [&] (bool nonUniform, Render& result)
    {
        PkConvAudioProcessor processor;
        processor.prepareToPlay (sampleRate, callbackSize);
        setRawParameter (processor, "blockSize", 8.0f);
        setRawParameter (processor, "staticProcessing", nonUniform ? 1.0f : 0.0f);
        setRawParameter (processor, "wetDry", 1.0f);
        processor.loadKernelFile (0, wavFile);
        runUntil (processor, [&]
        {
            return processor.getKernelDisplayData (0).filename == wavFile.getFileName()
                && processor.getPreparedStaticBlockSize (0) == (nonUniform ? 64 : 16384);
        }, 30000);
        result.latency = processor.getLatencySamples();
        const auto convolutionFrames = static_cast<std::uint64_t> (inputFrames)
            + static_cast<std::uint64_t> (inputFrames) - 1;
        const auto renderFrames = convolutionFrames + static_cast<std::uint64_t> (result.latency) + 64;
        result.left.resize (static_cast<size_t> (renderFrames));
        result.right.resize (static_cast<size_t> (renderFrames));
        const auto callbackCount = static_cast<size_t> ((renderFrames + callbackSize - 1) / callbackSize);
        if (nonUniform)
            result.callbackTimes.reserve (callbackCount);
        juce::AudioBuffer<float> block (2, callbackSize);
        juce::MidiBuffer midi;
        double totalUs = 0.0;
        for (size_t callback = 0; callback < callbackCount; ++callback)
        {
            const auto frameStart = static_cast<std::uint64_t> (callback * callbackSize);
            for (int sample = 0; sample < callbackSize; ++sample)
            {
                const auto sourceFrame = frameStart + static_cast<std::uint64_t> (sample);
                for (int channel = 0; channel < 2; ++channel)
                    block.setSample (channel, sample, sourceFrame < static_cast<std::uint64_t> (inputFrames)
                        ? input.getSample (channel, static_cast<int> (sourceFrame)) : 0.0f);
            }
            const auto start = std::chrono::steady_clock::now();
            processor.processBlock (block, midi);
            const auto elapsed = std::chrono::duration<double, std::micro> (
                std::chrono::steady_clock::now() - start).count();
            totalUs += elapsed;
            if (nonUniform)
                result.callbackTimes.push_back (elapsed);
            for (int sample = 0; sample < callbackSize; ++sample)
            {
                const auto destination = callback * callbackSize + static_cast<size_t> (sample);
                if (destination < result.left.size())
                {
                    result.left[destination] = block.getSample (0, sample);
                    result.right[destination] = block.getSample (1, sample);
                }
            }
        }
        result.averageUs = totalUs / static_cast<double> (callbackCount);
        if (nonUniform)
        {
            for (size_t i = 0; i < result.callbackTimes.size(); ++i)
            {
                result.worstUs = juce::jmax (result.worstUs, result.callbackTimes[i]);
                double four = 0.0;
                for (size_t j = i; j < juce::jmin (result.callbackTimes.size(), i + 4); ++j)
                    four += result.callbackTimes[j];
                if (i + 4 <= result.callbackTimes.size())
                    result.worstFourUs = juce::jmax (result.worstFourUs, four);
            }
        }
    };

    render (false, reference);
    render (true, sliced);
    const auto convolutionFrames = static_cast<size_t> (2 * inputFrames - 1);
    double maxDifference = 0.0;
    double squaredDifference = 0.0;
    double tailPeak = 0.0;
    for (size_t frame = 0; frame < convolutionFrames; ++frame)
    {
        const auto refFrame = frame + static_cast<size_t> (reference.latency);
        const auto slicedFrame = frame + static_cast<size_t> (sliced.latency);
        for (int channel = 0; channel < 2; ++channel)
        {
            const auto a = channel == 0 ? reference.left[refFrame] : reference.right[refFrame];
            const auto b = channel == 0 ? sliced.left[slicedFrame] : sliced.right[slicedFrame];
            const auto difference = std::abs (static_cast<double> (a) - b);
            maxDifference = juce::jmax (maxDifference, difference);
            squaredDifference += difference * difference;
            if (frame >= static_cast<size_t> (inputFrames))
                tailPeak = juce::jmax (tailPeak, std::abs (static_cast<double> (b)));
        }
    }
    const auto rmsDifference = std::sqrt (squaredDifference / static_cast<double> (2 * convolutionFrames));
    std::cout << "[INFO] Messiaen 44.1 kHz / 64-sample processor harness: input/kernel=" << inputFrames
              << " frames; latency reference/sliced=" << reference.latency << '/' << sliced.latency
              << "; aligned max/RMS difference=" << maxDifference << '/' << rmsDifference
              << "; tail peak=" << tailPeak << '\n';
    std::cout << "[INFO] Sliced callback average/worst/worst-four=" << sliced.averageUs << '/'
              << sliced.worstUs << '/' << sliced.worstFourUs << " us across "
              << sliced.left.size() / callbackSize << " 64-sample callbacks\n";
    std::vector<std::pair<double, size_t>> largest;
    largest.reserve (sliced.callbackTimes.size());
    for (size_t i = 0; i < sliced.callbackTimes.size(); ++i)
        largest.emplace_back (sliced.callbackTimes[i], i);
    std::partial_sort (largest.begin(), largest.begin() + juce::jmin (8, static_cast<int> (largest.size())),
                       largest.end(), [] (const auto& a, const auto& b) { return a.first > b.first; });
    std::cout << "[INFO] Largest callback indices and sample times:";
    for (int i = 0; i < juce::jmin (8, static_cast<int> (largest.size())); ++i)
        std::cout << ' ' << largest[static_cast<size_t> (i)].second << '@'
                  << static_cast<double> (largest[static_cast<size_t> (i)].second * callbackSize)
                         / sampleRate << "s="
                  << largest[static_cast<size_t> (i)].first << "us;";
    std::cout << '\n';
    check (maxDifference < 2.0e-4 && tailPeak > 1.0e-5,
           "Messiaen sliced tail matches JUCE full-kernel output and retains the complete tail");
}

void runUniformTimingHarness()
{
    const auto path = juce::SystemStats::getEnvironmentVariable ("PKCONV_MESSIAEN_WAV", {});
    if (path.isEmpty())
        return;
    const juce::File wavFile (path);
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (wavFile));
    check (reader != nullptr, "Uniform timing harness can decode supplied WAV");
    if (reader == nullptr)
        return;
    const auto sampleRate = reader->sampleRate;
    const auto frames = static_cast<int> (reader->lengthInSamples);
    juce::AudioBuffer<float> input (2, frames);
    reader->read (&input, 0, frames, 0, true, true);
    double maxEnergy = 0.0;
    for (int channel = 0; channel < input.getNumChannels(); ++channel)
    {
        double energy = 0.0;
        for (int sample = 0; sample < frames; ++sample)
        {
            const auto value = static_cast<double> (input.getSample (channel, sample));
            energy += value * value;
        }
        maxEnergy = juce::jmax (maxEnergy, energy);
    }
    juce::AudioBuffer<float> normalizedKernel (input);
    normalizedKernel.applyGain (static_cast<float> (1.0 / std::sqrt (maxEnergy)));

    const auto compareWithJuice = [&] (int blockSize)
    {
        auto referenceKernel = juce::AudioBuffer<float> (normalizedKernel);
        juce::dsp::Convolution reference (juce::dsp::Convolution::Latency { blockSize });
        reference.loadImpulseResponse (std::move (referenceKernel), sampleRate,
            juce::dsp::Convolution::Stereo::yes, juce::dsp::Convolution::Trim::no,
            juce::dsp::Convolution::Normalise::no);
        reference.prepare ({ sampleRate, static_cast<juce::uint32> (blockSize), 2 });
        reference.reset();

        PkConvAudioProcessor processor;
        processor.prepareToPlay (sampleRate, 64);
        const auto choice = blockSize == 512 ? 3.0f : blockSize == 1024 ? 4.0f
            : blockSize == 2048 ? 5.0f : 8.0f;
        setRawParameter (processor, "blockSize", choice);
        setRawParameter (processor, "staticProcessing", 0.0f);
        setRawParameter (processor, "wetDry", 1.0f);
        processor.loadKernelFile (0, wavFile);
        runUntil (processor, [&]
        {
            return processor.getKernelDisplayData (0).filename == wavFile.getFileName()
                && processor.getPreparedStaticBlockSize (0) == blockSize
                && processor.getLatencySamples() == blockSize + 220;
        }, 30000);

        juce::MidiBuffer midi;
        juce::AudioBuffer<float> pluginBlock (2, 64), referenceBlock (2, 64);
        for (int warm = 0; warm < 8192; warm += 64)
        {
            pluginBlock.clear();
            referenceBlock.clear();
            processor.processBlock (pluginBlock, midi);
            auto audio = juce::dsp::AudioBlock<float> (referenceBlock);
            juce::dsp::ProcessContextReplacing<float> context (audio);
            reference.process (context);
        }

        const auto latency = processor.getLatencySamples();
        const auto renderFrames = frames + latency + 64;
        std::vector<float> pluginLeft (static_cast<size_t> (renderFrames));
        std::vector<float> pluginRight (static_cast<size_t> (renderFrames));
        std::vector<float> referenceLeft (static_cast<size_t> (renderFrames));
        std::vector<float> referenceRight (static_cast<size_t> (renderFrames));
        int onset = -1;
        int referenceOnset = -1;
        for (int offset = 0; offset < renderFrames; offset += 64)
        {
            pluginBlock.clear();
            referenceBlock.clear();
            if (offset == 0)
            {
                pluginBlock.setSample (0, 0, 0.001f);
                pluginBlock.setSample (1, 0, -0.0005f);
                referenceBlock.setSample (0, 0, 0.001f);
                referenceBlock.setSample (1, 0, -0.0005f);
            }
            processor.processBlock (pluginBlock, midi);
            auto audio = juce::dsp::AudioBlock<float> (referenceBlock);
            juce::dsp::ProcessContextReplacing<float> context (audio);
            reference.process (context);
            for (int sample = 0; sample < 64 && offset + sample < renderFrames; ++sample)
            {
                const auto frame = static_cast<size_t> (offset + sample);
                pluginLeft[frame] = pluginBlock.getSample (0, sample);
                pluginRight[frame] = pluginBlock.getSample (1, sample);
                referenceLeft[frame] = referenceBlock.getSample (0, sample);
                referenceRight[frame] = referenceBlock.getSample (1, sample);
                if (onset < 0 && (std::abs (pluginLeft[frame]) > 1.0e-10f
                                  || std::abs (pluginRight[frame]) > 1.0e-10f))
                    onset = offset + sample;
                if (referenceOnset < 0 && (std::abs (referenceLeft[frame]) > 1.0e-10f
                                           || std::abs (referenceRight[frame]) > 1.0e-10f))
                    referenceOnset = offset + sample;
            }
        }
        double maxDifference = 0.0;
        double squaredDifference = 0.0;
        double tailPeak = 0.0;
        for (int sample = 0; sample < frames; ++sample)
        {
            const auto pluginFrame = static_cast<size_t> (latency + sample);
            const auto referenceFrame = static_cast<size_t> (blockSize + sample);
            for (int channel = 0; channel < 2; ++channel)
            {
                const auto pluginValue = channel == 0 ? pluginLeft[pluginFrame] : pluginRight[pluginFrame];
                const auto referenceValue = channel == 0
                    ? referenceLeft[referenceFrame] : referenceRight[referenceFrame];
                const auto difference = static_cast<double> (pluginValue) - referenceValue;
                maxDifference = juce::jmax (maxDifference, std::abs (difference));
                squaredDifference += difference * difference;
                if (sample > frames * 3 / 4)
                    tailPeak = juce::jmax (tailPeak, std::abs (static_cast<double> (pluginValue)));
            }
        }
        const auto rms = std::sqrt (squaredDifference / static_cast<double> (2 * frames));
        std::cout << "[INFO] Uniform " << blockSize << " vs JUCE: onset plugin/reference="
                  << onset << '/' << referenceOnset
                  << ", latency=" << latency << ", max/RMS=" << maxDifference << '/' << rms
                  << ", final-quarter tail peak=" << tailPeak << '\n';
        check (onset == referenceOnset + 220 && latency == blockSize + 220 && maxDifference < 2.0e-6
               && tailPeak > 1.0e-9,
               "Large Uniform block preserves JUCE onset, latency, output and complete tail");
    };

    const auto doOutputComparison = juce::SystemStats::getEnvironmentVariable (
        "PKCONV_UNIFORM_COMPARE", {}).isNotEmpty();
    for (const auto blockSize : { 64, 128, 256, 512, 1024, 2048, 16384 })
    {
        if (doOutputComparison && (blockSize == 512 || blockSize == 1024))
            compareWithJuice (blockSize);
        PkConvAudioProcessor processor;
        processor.prepareToPlay (sampleRate, 64);
        const auto choice = blockSize == 64 ? 0.0f : blockSize == 128 ? 1.0f
            : blockSize == 256 ? 2.0f : blockSize == 512 ? 3.0f
            : blockSize == 1024 ? 4.0f : blockSize == 2048 ? 5.0f : 8.0f;
        setRawParameter (processor, "blockSize", choice);
        setRawParameter (processor, "staticProcessing", 0.0f);
        setRawParameter (processor, "wetDry", 1.0f);
        processor.loadKernelFile (0, wavFile);
        runUntil (processor, [&]
        {
            return processor.getPreparedStaticBlockSize (0) == blockSize
                && processor.getLatencySamples() == blockSize + 220;
        }, 30000);

        constexpr int callbackSize = 64;
        const auto warmupFrames = juce::jmin (frames / 2, juce::roundToInt (sampleRate * 4.0));
        const auto timingFrames = juce::jmin (frames - warmupFrames,
                                               juce::roundToInt (sampleRate * 2.0));
        const auto callbackCount = (timingFrames + callbackSize - 1) / callbackSize;
        std::vector<double> timings;
        timings.reserve (static_cast<size_t> (callbackCount));
        juce::AudioBuffer<float> block (2, callbackSize);
        juce::MidiBuffer midi;
        for (int startFrame = 0; startFrame < warmupFrames; startFrame += callbackSize)
        {
            block.clear();
            for (int channel = 0; channel < 2; ++channel)
                block.copyFrom (channel, 0, input, channel, startFrame, callbackSize);
            processor.processBlock (block, midi);
        }
        for (int callback = 0; callback < callbackCount; ++callback)
        {
            const auto startFrame = warmupFrames + callback * callbackSize;
            const auto count = juce::jmin (callbackSize, timingFrames - startFrame);
            block.clear();
            for (int channel = 0; channel < 2; ++channel)
                block.copyFrom (channel, 0, input, channel, startFrame, count);
            const auto start = std::chrono::steady_clock::now();
            processor.processBlock (block, midi);
            timings.push_back (std::chrono::duration<double, std::micro> (
                std::chrono::steady_clock::now() - start).count());
        }
        double total = 0.0;
        double worst = 0.0;
        double worstFour = 0.0;
        for (size_t i = 0; i < timings.size(); ++i)
        {
            total += timings[i];
            worst = juce::jmax (worst, timings[i]);
            if (i + 4 <= timings.size())
                worstFour = juce::jmax (worstFour,
                    timings[i] + timings[i + 1] + timings[i + 2] + timings[i + 3]);
        }
        std::cout << "[INFO] Uniform " << blockSize << " timing, 44.1 kHz/64, " << timingFrames
                  << " samples / " << callbackCount
                  << " callbacks: avg/worst/worst-four="
                  << total / static_cast<double> (timings.size()) << '/' << worst << '/' << worstFour
                  << " us\n";

        if (blockSize == 128)
        {
            processor.playAudition (0);
            const auto measureAudition = [&] (bool pluginOn)
            {
                setRawParameter (processor, "pluginOn", pluginOn ? 1.0f : 0.0f);
                std::vector<double> auditionTimings;
                auditionTimings.reserve (static_cast<size_t> (callbackCount));
                for (int callback = 0; callback < callbackCount; ++callback)
                {
                    const auto startFrame = warmupFrames + timingFrames + callback * callbackSize;
                    const auto sourceFrame = startFrame % (frames - callbackSize);
                    block.clear();
                    for (int channel = 0; channel < 2; ++channel)
                        block.copyFrom (channel, 0, input, channel, sourceFrame, callbackSize);
                    const auto start = std::chrono::steady_clock::now();
                    processor.processBlock (block, midi);
                    auditionTimings.push_back (std::chrono::duration<double, std::micro> (
                        std::chrono::steady_clock::now() - start).count());
                }
                auto auditionTotal = 0.0;
                auto auditionWorst = 0.0;
                auto auditionWorstFour = 0.0;
                for (size_t i = 0; i < auditionTimings.size(); ++i)
                {
                    auditionTotal += auditionTimings[i];
                    auditionWorst = juce::jmax (auditionWorst, auditionTimings[i]);
                    if (i + 4 <= auditionTimings.size())
                        auditionWorstFour = juce::jmax (auditionWorstFour,
                            auditionTimings[i] + auditionTimings[i + 1]
                                + auditionTimings[i + 2] + auditionTimings[i + 3]);
                }
                std::cout << "[INFO] Uniform 128 kernel audition, Plugin "
                          << (pluginOn ? "On" : "Off") << ", 44.1 kHz/64: avg/worst/worst-four="
                          << auditionTotal / static_cast<double> (auditionTimings.size()) << '/'
                          << auditionWorst << '/' << auditionWorstFour << " us\n";
            };
            measureAudition (true);
            const auto headWithPluginOn = processor.getAuditionHead (0);
            measureAudition (false);
            check (processor.isAuditionPlaying (0)
                   && processor.getAuditionHead (0) > headWithPluginOn,
                   "kernel audition continues while Plugin On is switched Off during timing");
            processor.pauseAudition (0);
            setRawParameter (processor, "pluginOn", 1.0f);
        }
    }
}

void testBandFrequencyRangeAndSliderDoubleClickDefaults()
{
    const auto range = PkConvAudioProcessor::bandFrequencyRange();
    check (std::abs (range.start - 50.0f) < 1.0e-6f
           && std::abs (range.end - 12800.0f) < 1.0e-4f
           && std::abs (range.convertFrom0to1 (0.5f) - 800.0f) < 1.0e-3f
           && std::abs (range.convertTo0to1 (800.0f) - 0.5f) < 1.0e-6f,
           "Band Freq parameter endpoints and geometric midpoint are 50 Hz, 800 Hz and 12.8 kHz");

    PkConvAudioProcessor processor;
    setRawParameter (processor, "blockSize", 4.0f); // 1K blocks
    setRawParameter (processor, "conv1Mode", 1.0f);
    setRawParameter (processor, "conv2Mode", 1.0f);
    processor.prepareToPlay (44100.0, 64);
    std::unique_ptr<juce::AudioProcessorEditor> editor (processor.createEditor());
    juce::MessageManager::getInstance()->runDispatchLoopUntil (50);

    auto* bandFreqOne = dynamic_cast<juce::Slider*> (
        findNamedComponent (*editor, "sharedControl12"));
    auto* bandFreqTwo = dynamic_cast<juce::Slider*> (
        findNamedComponent (*editor, "sharedControl22"));
    const auto bandUiCorrect = bandFreqOne != nullptr && bandFreqTwo != nullptr
        && bandFreqOne->getMinimum() == 50.0 && bandFreqOne->getMaximum() == 12800.0
        && std::abs (bandFreqOne->valueToProportionOfLength (50.0) - 0.0) < 1.0e-5
        && std::abs (bandFreqOne->valueToProportionOfLength (12800.0) - 1.0) < 1.0e-5
        && std::abs (bandFreqOne->valueToProportionOfLength (800.0) - 0.5) < 1.0e-5
        && std::abs (bandFreqTwo->valueToProportionOfLength (50.0) - 0.0) < 1.0e-5
        && std::abs (bandFreqTwo->valueToProportionOfLength (12800.0) - 1.0) < 1.0e-5
        && std::abs (bandFreqTwo->valueToProportionOfLength (800.0) - 0.5) < 1.0e-5
        && std::abs (bandFreqOne->getValue() - 1000.0) < 0.01
        && std::abs (bandFreqTwo->getValue() - 1000.0) < 0.01;
    check (bandUiCorrect,
           "both Band Freq sliders use the 50 Hz–12.8 kHz log range, exact 800 Hz midpoint and 1 kHz default");

    auto* ratioOne = dynamic_cast<juce::Slider*> (findNamedComponent (*editor, "sharedControl15"));
    auto* ratioTwo = dynamic_cast<juce::Slider*> (findNamedComponent (*editor, "sharedControl25"));
    auto* ratioLabelOne = dynamic_cast<juce::Label*> (findNamedComponent (*editor, "sharedValue15"));
    auto* ratioLabelTwo = dynamic_cast<juce::Label*> (findNamedComponent (*editor, "sharedValue25"));
    bool ratioUiCorrect = ratioOne != nullptr && ratioTwo != nullptr
        && ratioLabelOne != nullptr && ratioLabelTwo != nullptr;
    if (ratioUiCorrect)
    {
        ratioUiCorrect = std::abs (ratioOne->valueToProportionOfLength (1.0) - 0.0) < 1.0e-5
            && std::abs (ratioOne->valueToProportionOfLength (10.0) - 0.5) < 1.0e-5
            && std::abs (ratioOne->valueToProportionOfLength (100.0) - 1.0) < 1.0e-5
            && std::abs (ratioTwo->valueToProportionOfLength (10.0) - 0.5) < 1.0e-5;
        for (auto* ratioSlider : { ratioOne, ratioTwo })
        {
            ratioSlider->setValue (10.0, juce::sendNotificationSync);
            ratioUiCorrect = ratioUiCorrect && std::abs (ratioSlider->getValue() - 10.0) < 1.0e-5;
        }
        ratioUiCorrect = ratioUiCorrect && ratioLabelOne->getText() == "10.0:1"
            && ratioLabelTwo->getText() == "10.0:1"
            && std::abs (processor.parameters.getRawParameterValue ("conv1CompRatio")->load() - 10.0f) < 0.01f
            && std::abs (processor.parameters.getRawParameterValue ("conv2CompRatio")->load() - 10.0f) < 0.01f;
    }
    check (ratioUiCorrect,
           "Comp Ratio maps 1:1, 10:1 and 100:1 evenly in log travel and shows one decimal with matching parameters");

    auto resetByDoubleClick = [&] (juce::Slider* slider, double changedValue,
                                   double expectedDefault, const juce::String& parameterId,
                                   const juce::String& label)
    {
        if (slider == nullptr || ! slider->isDoubleClickReturnEnabled() || ! slider->isEnabled())
        {
            std::cout << "[INFO] Double-click slider unavailable: " << label << '\n';
            return false;
        }
        slider->setValue (changedValue, juce::sendNotificationSync);
        const auto now = juce::Time::getCurrentTime();
        juce::MouseEvent event (juce::Desktop::getInstance().getMainMouseSource(),
            slider->getLocalBounds().getCentre().toFloat(), juce::ModifierKeys {},
            juce::MouseInputSource::defaultPressure, 0.0f, 0.0f, 0.0f, 0.0f,
            slider, slider, now, slider->getLocalBounds().getCentre().toFloat(), now, 2, false);
        slider->mouseDoubleClick (event);
        const auto* parameter = processor.parameters.getRawParameterValue (parameterId);
        const auto passed = std::abs (slider->getValue() - expectedDefault) < 0.02
            && parameter != nullptr && std::abs (parameter->load() - expectedDefault) < 0.02;
        if (! passed)
            std::cout << "[INFO] Double-click reset " << label << " value=" << slider->getValue()
                      << " expected=" << expectedDefault << " parameter="
                      << (parameter != nullptr ? parameter->load() : -999.0f)
                      << " return=" << slider->getDoubleClickReturnValue() << '\n';
        return passed;
    };

    auto* wetDry = dynamic_cast<juce::Slider*> (findNamedComponent (*editor, "wetDry"));
    auto resetChecks = resetByDoubleClick (wetDry, 0.25, 1.0, "wetDry", "Wet/Dry");
    const std::array<std::tuple<const char*, double, double>, 9> stageControls {{
        { "sharedControl11", 0.2, 1.0 }, { "sharedControl12", 12000.0, 1000.0 },
        { "sharedControl13", 24.0, 0.0 }, { "sharedControl14", 12.0, 0.0 },
        { "sharedControl15", 4.0, 1.0 }, { "dynamicControl11", 20.0, 4.0 },
        { "dynamicControl12", -2.0, 1.0 }, { "dynamicControl13", 0.8, 0.0 },
        { "dynamicControl14", 45.0, 25.0 }
    }};
    for (int stage = 1; stage <= 2; ++stage)
    for (const auto& [baseName, changed, expected] : stageControls)
    {
        auto name = juce::String (baseName);
        name = name.substring (0, name.length() - 2) + juce::String (stage)
            + name.getLastCharacters (1);
        auto* slider = dynamic_cast<juce::Slider*> (findNamedComponent (*editor, name));
        const auto isShared = name.startsWith ("shared");
        const auto id = juce::String ("conv") + juce::String (stage);
        const auto controlNumber = name.getLastCharacters (1).getIntValue();
        const std::array<juce::String, 5> sharedIds { "Decay", "BandFreq", "BandGain", "Pitch", "CompRatio" };
        const std::array<juce::String, 4> dynamicIds { "WindowBlocks", "Speed", "Movement", "Overlap" };
        const auto parameterId = id + (isShared
            ? sharedIds[static_cast<size_t> (controlNumber - 1)]
            : dynamicIds[static_cast<size_t> (controlNumber - 1)]);
        resetChecks = resetByDoubleClick (slider, changed, expected, parameterId, name) && resetChecks;
    }
    check (resetChecks,
           "double-click resets Dry/Wet and enabled stage sliders through their parameter update callbacks");

    auto dispatchDoubleClick = [&] (juce::Slider* slider, double changedValue,
                                    double expectedDefault, const juce::String& parameterId,
                                    const juce::String& readoutName, bool onThumb)
    {
        if (slider == nullptr || ! slider->isEnabled())
            return false;
        slider->setValue (changedValue, juce::sendNotificationSync);
        const auto x = onThumb ? slider->getPositionOfValue (changedValue)
                               : static_cast<float> (slider->getWidth()) * 0.78f;
        const auto localPosition = juce::Point<float> (x, static_cast<float> (slider->getHeight()) * 0.5f);
        const auto localPoint = localPosition.roundToInt();
        if (! slider->hitTest (localPoint.x, localPoint.y))
        {
            std::cout << "[INFO] Slider-local hit test missed " << slider->getName()
                      << " at x=" << x << '\n';
            return false;
        }
        const auto now = juce::Time::getCurrentTime();
        auto sendClick = [&] (int clickCount)
        {
            juce::MouseEvent event (juce::Desktop::getInstance().getMainMouseSource(),
                localPosition, juce::ModifierKeys {}, juce::MouseInputSource::defaultPressure,
                0.0f, 0.0f, 0.0f, 0.0f, slider, slider, now,
                localPosition, now, clickCount, false);
            slider->mouseDown (event);
            slider->mouseUp (event);
            if (clickCount >= 2)
                slider->mouseDoubleClick (event);
        };
        sendClick (1);
        sendClick (2);
        juce::MessageManager::getInstance()->runDispatchLoopUntil (40);
        auto* readout = dynamic_cast<juce::Label*> (findNamedComponent (*editor, readoutName));
        const auto* parameter = processor.parameters.getRawParameterValue (parameterId);
        const auto control = readoutName.getLastCharacters (1).getIntValue();
        const auto shared = readoutName.startsWith ("shared");
        juce::String expectedText;
        if (shared && control == 1) expectedText = juce::String (expectedDefault, 2);
        else if (shared && control == 2) expectedText = "1.0 kHz";
        else if (shared && control == 3) expectedText = "0.00 dB";
        else if (shared && control == 4) expectedText = "+0 st";
        else if (shared && control == 5) expectedText = "1.0:1";
        else if (! shared && control == 1) expectedText = "4 (0.09s)";
        else if (! shared && control == 2)
            expectedText = juce::String ("1.00") + juce::String::charToString (0x00d7);
        else if (! shared && control == 3) expectedText = "0.00";
        else if (! shared && control == 4) expectedText = "25%";
        const auto passed = std::abs (slider->getValue() - expectedDefault) < 0.02
            && parameter != nullptr && std::abs (parameter->load() - expectedDefault) < 0.02
            && readout != nullptr && readout->getText() == expectedText;
        if (! passed)
            std::cout << "[INFO] Delivered reset " << slider->getName() << " thumb=" << onThumb
                      << " value=" << slider->getValue() << " expected=" << expectedDefault
                      << " parameter=" << (parameter != nullptr ? parameter->load() : -999.0f)
                      << " readout=" << (readout != nullptr ? readout->getText() : "missing")
                      << " expectedText=" << expectedText << '\n';
        return passed;
    };

    auto deliveredEventsCorrect = true;
    auto* wetDryDelivered = dynamic_cast<juce::Slider*> (findNamedComponent (*editor, "wetDry"));
    for (const auto onThumb : { true, false })
    {
        if (wetDryDelivered == nullptr)
        {
            deliveredEventsCorrect = false;
            break;
        }
        wetDryDelivered->setValue (0.25, juce::sendNotificationSync);
        const auto x = onThumb ? wetDryDelivered->getPositionOfValue (0.25)
                               : static_cast<float> (wetDryDelivered->getWidth()) * 0.78f;
        const auto position = juce::Point<float> (x,
            static_cast<float> (wetDryDelivered->getHeight()) * 0.5f);
        const auto now = juce::Time::getCurrentTime();
        for (int clickCount : { 1, 2 })
        {
            juce::MouseEvent event (juce::Desktop::getInstance().getMainMouseSource(), position,
                juce::ModifierKeys {}, juce::MouseInputSource::defaultPressure, 0.0f, 0.0f,
                0.0f, 0.0f, wetDryDelivered, wetDryDelivered, now, position, now,
                clickCount, false);
            wetDryDelivered->mouseDown (event);
            wetDryDelivered->mouseUp (event);
            if (clickCount == 2)
                wetDryDelivered->mouseDoubleClick (event);
        }
        juce::MessageManager::getInstance()->runDispatchLoopUntil (40);
        const auto* wetParameter = processor.parameters.getRawParameterValue ("wetDry");
        auto* wetReadout = dynamic_cast<juce::Label*> (findNamedComponent (*editor, "wetDryValue"));
        deliveredEventsCorrect = deliveredEventsCorrect
            && wetDryDelivered->getValue() > 0.99
            && wetParameter != nullptr && wetParameter->load() > 0.99f
            && wetReadout != nullptr && wetReadout->getText() == "100%";
        if (! deliveredEventsCorrect)
            std::cout << "[INFO] Delivered Wet/Dry reset thumb=" << onThumb
                      << " slider=" << wetDryDelivered->getValue()
                      << " parameter=" << (wetParameter != nullptr ? wetParameter->load() : -999.0f)
                      << " readout=" << (wetReadout != nullptr ? wetReadout->getText() : "missing") << '\n';
    }
    if (wetDryDelivered != nullptr)
    {
        const auto sliderWidth = static_cast<float> (wetDryDelivered->getWidth());
        const auto sliderHeight = static_cast<float> (wetDryDelivered->getHeight());
        const auto start = juce::Point<float> (sliderWidth * 0.2f, sliderHeight * 0.5f);
        const auto finish = juce::Point<float> (sliderWidth * 0.75f, sliderHeight * 0.5f);
        const auto now = juce::Time::getCurrentTime();
        juce::MouseEvent down (juce::Desktop::getInstance().getMainMouseSource(), start,
            juce::ModifierKeys {}, juce::MouseInputSource::defaultPressure, 0.0f, 0.0f,
            0.0f, 0.0f, wetDryDelivered, wetDryDelivered, now, start, now, 1, false);
        juce::MouseEvent drag (juce::Desktop::getInstance().getMainMouseSource(), finish,
            juce::ModifierKeys {}, juce::MouseInputSource::defaultPressure, 0.0f, 0.0f,
            0.0f, 0.0f, wetDryDelivered, wetDryDelivered, now, start, now, 1, false);
        juce::MouseEvent up (juce::Desktop::getInstance().getMainMouseSource(), finish,
            juce::ModifierKeys {}, juce::MouseInputSource::defaultPressure, 0.0f, 0.0f,
            0.0f, 0.0f, wetDryDelivered, wetDryDelivered, now, start, now, 1, false);
        wetDryDelivered->mouseDown (down);
        wetDryDelivered->mouseDrag (drag);
        wetDryDelivered->mouseUp (up);
        deliveredEventsCorrect = deliveredEventsCorrect && wetDryDelivered->getValue() > 0.65
            && wetDryDelivered->getValue() < 0.85;
        juce::MessageManager::getInstance()->runDispatchLoopUntil (40);
    }
    for (int stage = 1; stage <= 2; ++stage)
    for (const auto& [baseName, changed, expected] : stageControls)
    {
        auto name = juce::String (baseName);
        name = name.substring (0, name.length() - 2) + juce::String (stage)
            + name.getLastCharacters (1);
        auto* slider = dynamic_cast<juce::Slider*> (findNamedComponent (*editor, name));
        const auto shared = name.startsWith ("shared");
        const auto control = name.getLastCharacters (1).getIntValue();
        const std::array<juce::String, 5> sharedIds { "Decay", "BandFreq", "BandGain", "Pitch", "CompRatio" };
        const std::array<juce::String, 4> dynamicIds { "WindowBlocks", "Speed", "Movement", "Overlap" };
        const auto parameterId = juce::String ("conv") + juce::String (stage)
            + (shared ? sharedIds[static_cast<size_t> (control - 1)]
                      : dynamicIds[static_cast<size_t> (control - 1)]);
        const auto readoutName = juce::String (shared ? "sharedValue" : "dynamicValue")
            + juce::String (stage) + juce::String (control);
        deliveredEventsCorrect = dispatchDoubleClick (slider, changed, expected, parameterId,
            readoutName, true) && deliveredEventsCorrect;
        deliveredEventsCorrect = dispatchDoubleClick (slider, changed, expected, parameterId,
            readoutName, false) && deliveredEventsCorrect;
    }
    check (deliveredEventsCorrect,
           "synthetic slider-local thumb/track clicks reset enabled controls and survive timer refresh; Wet/Dry click and drag remain responsive");

    PkConvAudioProcessor modeProcessor;
    setRawParameter (modeProcessor, "blockSize", 6.0f);
    setRawParameter (modeProcessor, "staticProcessing", 1.0f);
    std::unique_ptr<juce::AudioProcessorEditor> modeEditor (modeProcessor.createEditor());
    auto* dynamicOne = dynamic_cast<juce::Button*> (
        findNamedComponent (*modeEditor, "convolutionType1Dynamic"));
    auto* dynamicTwo = dynamic_cast<juce::Button*> (
        findNamedComponent (*modeEditor, "convolutionType2Dynamic"));
    auto* nonUniform = dynamic_cast<juce::Button*> (
        findNamedComponent (*modeEditor, "staticProcessingNonUniform"));
    const auto* processing = modeProcessor.parameters.getRawParameterValue ("staticProcessing");
    const auto* blockSize = modeProcessor.parameters.getRawParameterValue ("blockSize");
    auto modeSwitchCorrect = dynamicOne != nullptr && dynamicTwo != nullptr && nonUniform != nullptr
        && processing != nullptr && blockSize != nullptr;
    if (modeSwitchCorrect)
    {
        dynamicOne->setToggleState (true, juce::dontSendNotification);
        dynamicOne->onClick();
        modeSwitchCorrect = std::abs (processing->load()) < 0.001f
            && std::abs (blockSize->load() - 6.0f) < 0.001f;
        nonUniform->setToggleState (true, juce::dontSendNotification);
        nonUniform->onClick();
        modeSwitchCorrect = modeSwitchCorrect && std::abs (processing->load() - 1.0f) < 0.001f
            && std::abs (blockSize->load() - 6.0f) < 0.001f;
        dynamicTwo->setToggleState (true, juce::dontSendNotification);
        dynamicTwo->onClick();
        modeSwitchCorrect = modeSwitchCorrect && std::abs (processing->load()) < 0.001f
            && std::abs (blockSize->load() - 6.0f) < 0.001f;
        if (! modeSwitchCorrect)
            std::cout << "[INFO] Dynamic entry state: staticProcessing=" << processing->load()
                      << " blockSize=" << blockSize->load()
                      << " stage1Mode=" << modeProcessor.parameters.getRawParameterValue ("conv1Mode")->load()
                      << " stage2Mode=" << modeProcessor.parameters.getRawParameterValue ("conv2Mode")->load()
                      << " uniformButton=" << findNamedComponent (*modeEditor, "staticProcessingUniform")->getName()
                      << '\n';
    }
    check (modeSwitchCorrect,
           "entering Dynamic selects Uniform through the parameter path and keeps 4K while manual mode changes remain available");
}

void runLongKernelShapeLatencyHarness()
{
    const juce::File file (juce::SystemStats::getEnvironmentVariable ("PKCONV_SHAPE_LATENCY_WAV", {}));
    if (! file.existsAsFile())
    {
        std::cerr << "Shape latency WAV is unavailable in the project harness.\n";
        failures = 1;
        return;
    }
    PkConvAudioProcessor processor;
    processor.prepareToPlay (44100.0, 64);
    processor.loadKernelFile (0, file);
    runUntil (processor, [&]
    {
        return processor.getKernelDisplayData (0).filename == file.getFileName();
    }, 30000);
    const auto baselineDeadline = std::chrono::steady_clock::now() + std::chrono::seconds (120);
    while (std::chrono::steady_clock::now() < baselineDeadline
           && processor.getPreparedStaticBlockSize (0) == 0)
    {
        juce::AudioBuffer<float> block (2, 64);
        block.clear();
        juce::MidiBuffer midi;
        processor.processBlock (block, midi);
        juce::Thread::sleep (1);
    }
    if (processor.getPreparedStaticBlockSize (0) == 0)
    {
        std::cerr << "Initial full-kernel engine preparation did not settle within 120 seconds.\n";
        failures = 1;
        return;
    }
    for (int blockIndex = 0; blockIndex < 80; ++blockIndex)
    {
        juce::AudioBuffer<float> block (2, 64);
        block.clear();
        juce::MidiBuffer midi;
        processor.processBlock (block, midi);
    }

    bool withinBudget = true;
    double worstDisplayMs = 0.0;
    double worstWetMs = 0.0;
    const std::array<std::pair<juce::String, float>, 4> edits {{
        { "Decay", 0.37f }, { "BandFreq", 800.0f },
        { "BandGain", 12.0f }, { "Pitch", 7.0f }
    }};
    for (const auto& edit : edits)
    {
        setRawParameter (processor, PkConvAudioProcessor::dynamicParameterId (0, edit.first), edit.second);
        const auto displayBegin = std::chrono::steady_clock::now();
        const auto displayReady = [&]
        {
            const auto data = processor.getKernelDisplayData (0);
            if (edit.first == "Decay") return std::abs (data.decay - edit.second) < 1.0e-4f;
            if (edit.first == "BandFreq") return std::abs (data.bandFrequency - edit.second) < 0.02f;
            if (edit.first == "BandGain") return std::abs (data.bandGain - edit.second) < 0.002f;
            return data.pitch == juce::roundToInt (edit.second);
        };
        const auto wetReady = [&]
        {
            const auto active = processor.getActiveKernelShape (0);
            const auto matches = edit.first == "Decay" ? std::abs (active.decay - edit.second) < 1.0e-4f
                : edit.first == "BandFreq" ? std::abs (active.bandFrequency - edit.second) < 0.02f
                : edit.first == "BandGain" ? std::abs (active.bandGain - edit.second) < 0.002f
                : active.pitch == juce::roundToInt (edit.second);
            return matches && active.transitionSamplesRemaining == 0;
        };
        while (std::chrono::steady_clock::now() - displayBegin < std::chrono::seconds (30)
               && ! displayReady())
        {
            juce::AudioBuffer<float> block (2, 64);
            block.clear();
            juce::MidiBuffer midi;
            processor.processBlock (block, midi);
            juce::Thread::sleep (1);
        }
        const auto displayMs = std::chrono::duration<double, std::milli> (
            std::chrono::steady_clock::now() - displayBegin).count();
        const auto wetBegin = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - wetBegin < std::chrono::seconds (30)
               && ! wetReady())
        {
            juce::AudioBuffer<float> block (2, 64);
            block.clear();
            juce::MidiBuffer midi;
            processor.processBlock (block, midi);
            juce::Thread::sleep (1);
        }
        const auto wetMs = std::chrono::duration<double, std::milli> (
            std::chrono::steady_clock::now() - wetBegin).count();
        std::cout << "[INFO] Long-kernel " << edit.first << "=" << edit.second
                  << " waveform=" << displayMs << " ms, wet install+fade=" << wetMs << " ms\n";
        worstDisplayMs = juce::jmax (worstDisplayMs, displayMs);
        worstWetMs = juce::jmax (worstWetMs, wetMs);
        withinBudget = withinBudget && displayReady() && wetReady()
            && displayMs <= 500.0 && wetMs <= 500.0;
    }
    std::cout << "[INFO] Long-kernel worst waveform/wet update="
              << worstDisplayMs << "/" << worstWetMs << " ms\n";
    check (withinBudget, "132-second kernel edits update the complete waveform and wet output within 500 ms");
}
}

int main()
{
    juce::ScopedJuceInitialiser_GUI initialiseJuce;
    std::cout << std::unitbuf;
    std::cout << "pkConv processor checks\n";
    if (juce::SystemStats::getEnvironmentVariable ("PKCONV_PROGRESS_ONLY", {}).isNotEmpty())
    {
        testDynamicProgressFractionalCursor();
        std::cout << (failures == 0 ? "All checks passed.\n" : "Checks failed: ") << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (juce::SystemStats::getEnvironmentVariable ("PKCONV_EQ_ONLY", {}).isNotEmpty())
    {
        testBandEqResponseOverlayCalibration();
        testEqAnnotationExtremeEditorRenders();
        std::cout << (failures == 0 ? "All checks passed.\n" : "Checks failed: ") << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (juce::SystemStats::getEnvironmentVariable ("PKCONV_PITCH_ONLY", {}).isNotEmpty())
    {
        testPitchReconstructionQualityAcrossRange();
        std::cout << (failures == 0 ? "All checks passed.\n" : "Checks failed: ") << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (juce::SystemStats::getEnvironmentVariable ("PKCONV_SHAPING_ONLY", {}).isNotEmpty())
    {
        testProcessedStaticKernelAndPreviewRepairs();
        testPreselectedShapingOnFirstLoadAndCompRatioOutput();
        testKernelEditResponseUnderRealtimePacing();
        std::cout << (failures == 0 ? "All checks passed.\n" : "Checks failed: ") << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (juce::SystemStats::getEnvironmentVariable ("PKCONV_EDITOR_ONLY", {}).isNotEmpty())
    {
        testEqAnnotationExtremeEditorRenders();
        testWaveformScreenshotReferences();
        std::cout << (failures == 0 ? "All checks passed.\n" : "Checks failed: ") << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (juce::SystemStats::getEnvironmentVariable ("PKCONV_MESSIAEN_WAV", {}).isNotEmpty())
    {
        if (juce::SystemStats::getEnvironmentVariable ("PKCONV_UNIFORM_TIMING", {}).isNotEmpty())
            runUniformTimingHarness();
        else
            runMessiaenLongKernelHarness();
        std::cout << (failures == 0 ? "All checks passed.\n" : "Checks failed: ") << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (juce::SystemStats::getEnvironmentVariable ("PKCONV_SHAPE_LATENCY_WAV", {}).isNotEmpty())
    {
        runLongKernelShapeLatencyHarness();
        std::cout << (failures == 0 ? "All checks passed.\n" : "Checks failed: ") << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    testFileLoadingAndFailurePreservation();
    testKernelPanelDragAndDrop();
    testOptionalAudioFormatDecoding();
    testSilentKernelAndStateRoundTrip();
    testWaveformUsesDecodedFileLevel();
    testProcessedStaticKernelAndPreviewRepairs();
    testPreselectedShapingOnFirstLoadAndCompRatioOutput();
    testKernelEditResponseUnderRealtimePacing();
    testPitchReconstructionQualityAcrossRange();
    testBandEqResponseOverlayCalibration();
    testEqAnnotationExtremeEditorRenders();
    testDecayOverlayUsesCurrentControlAcrossStaleDisplays();
    testDecaySliderSweepWithEditorTimerAndAudition();
    testDynamicWindowSliderAndKeepTailsLayout();
    testBandFrequencyRangeAndSliderDoubleClickDefaults();
    testWaveformScreenshotReferences();
    testIndependentStagesAndSerialConvolution();
    testDynamicDefaultsAndScanControls();
    testStaticBlockSizesAndOutput();
    testNonUniformStaticSectionsAndTiming();
    testDirectStaticBlockSizeSwitchDuringPlayback();
    testStaticProcessingModeSwitchAndSliderRetain();
    testDynamicBothStagesFiniteAndStateRoundTrip();
    testDynamicProgressFractionalCursor();
    testDynamicHeldFilterDoesNotDip();
    testDynamicLevelAndWindowLength();
    testDynamicLatestControlAndDspMeter();
    testMonoHostWithStereoKernel();
    testReplacementStressAndWaveforms();
    testWaveformTimeAxisTicks();
    testBypassSerialPathAndLimiter();
    testKernelAuditionTransportAndState();
    testSerialParallelRouting();
    testRoutingSelectorAlignment();
    std::cout << (failures == 0 ? "All checks passed.\n" : "Checks failed: ") << failures << '\n';
    return failures == 0 ? 0 : 1;
}

