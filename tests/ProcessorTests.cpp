#include "PluginEditor.h"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>

namespace
{
int failures = 0;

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
    KernelWaveform component ("Kernel", 0);
    component.setSize (700, 300);
    component.setData (data);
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
    check (std::abs (stage0.sampleRate - 44100.0) < 0.1
           && std::abs (stage0.durationSeconds - 4.0 / 44100.0) < 1.0e-12,
           "WAV waveform display retains the decoded source rate and duration");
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
           && std::abs (manualStage0.waveform->channels[0].samples.front() - 0.5f) < 1.0e-6f
           && std::abs (manualStage1.waveform->channels[0].samples.front() - 0.75f) < 1.0e-6f,
           "state regression kernels retain high source amplitudes that DSP normalization lowers");
    source.parameters.getParameter ("pluginOn")->setValueNotifyingHost (0.0f);
    source.parameters.getParameter ("wetDry")->setValueNotifyingHost (0.25f);
    juce::MemoryBlock state;
    source.getStateInformation (state);
    fileA.deleteFile();
    fileB.deleteFile();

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
           "host state embeds and restores both active kernels without their source files");
    check (sameWaveformData (manualStage0, restoredStage0)
           && sameWaveformData (manualStage1, restoredStage1),
           "restored waveform samples, rates, and durations exactly match manual file loading");
    check (sameImage (renderWaveform (manualStage0), renderWaveform (restoredStage0))
           && sameImage (renderWaveform (manualStage1), renderWaveform (restoredStage1)),
           "waveforms rendered after editor creation exactly match manual-load appearance");
    check (editor != nullptr, "editor can be created after asynchronous state restoration completes");
    check (restored.parameters.getRawParameterValue ("pluginOn")->load() < 0.5f
           && std::abs (restored.parameters.getRawParameterValue ("wetDry")->load() - 0.25f) < 0.01f,
           "host state restores Plugin On and Wet/Dry values");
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

    check (std::abs (displayedPeak - 0.125f) < 1.0e-6f,
           "waveform extent matches the decoded source peak before DSP normalization");
    check (std::abs (display.maxChannelEnergy - 1.0) < 1.0e-4
           && std::abs (display.durationSeconds - 4096.0 / 48000.0) < 1.0e-12,
           "DSP kernel normalization remains separate while waveform duration follows the source file");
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

    KernelWaveform waveform ("Kernel 1", 0);
    waveform.setSize (700, 510);
    waveform.setData (display);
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
        juce::AudioBuffer<float> block (2, 512);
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
    check (std::abs (both.getSample (0, latency) - 0.5f) < 0.04f
           && std::abs (both.getSample (0, latency + 1)) < 0.04f
           && std::abs (both.getSample (0, latency + 2) + 0.5f) < 0.04f,
           "stage 2 processes stage 1 output in series");

    processor.clearKernel (0);
    runUntil (processor, [&] { return processor.getKernelDisplayData (0).channelCount == 0; });
    auto stageTwo = renderImpulse();
    check (std::abs (stageTwo.getSample (0, latency) - 0.7071067f) < 0.03f
           && std::abs (stageTwo.getSample (0, latency + 1) + 0.7071067f) < 0.03f,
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
    const std::array<std::pair<juce::String, float>, 10> defaults {{
        { "conv1Mode", 0.0f }, { "conv1Movement", 0.0f }, { "conv1Window", 100.0f },
        { "conv1Speed", 1.0f }, { "conv1Pitch", 0.0f },
        { "conv2Mode", 0.0f }, { "conv2Movement", 0.0f }, { "conv2Window", 100.0f },
        { "conv2Speed", 1.0f }, { "conv2Pitch", 0.0f }
    }};
    auto defaultsPass = true;
    for (const auto& entry : defaults)
    {
        const auto* value = processor.parameters.getRawParameterValue (entry.first);
        defaultsPass = defaultsPass && value != nullptr && std::abs (value->load() - entry.second) < 0.001f;
    }
    check (defaultsPass, "Both stages default to Static, Linear, 100 ms, 1x and 0 st");

    juce::MemoryBlock completeState;
    processor.getStateInformation (completeState);
    juce::MemoryInputStream completeInput (completeState.getData(), completeState.getSize(), false);
    const auto legacyMagic = completeInput.readString();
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
    legacyOutput.writeString (legacyMagic);
    legacyOutput.writeString (legacyXml != nullptr ? legacyXml->toString() : juce::String());
    legacyOutput.writeBool (false);
    legacyOutput.writeBool (false);
    legacyOutput.flush();
    PkConvAudioProcessor restoredLegacy;
    setRawParameter (restoredLegacy, "conv1Mode", 1.0f);
    setRawParameter (restoredLegacy, "conv1Window", 400.0f);
    restoredLegacy.setStateInformation (legacyState.getData(), static_cast<int> (legacyState.getSize()));
    const auto* restoredLegacyMode = restoredLegacy.parameters.getRawParameterValue ("conv1Mode");
    const auto* restoredLegacyWindow = restoredLegacy.parameters.getRawParameterValue ("conv1Window");
    check (restoredLegacyMode != nullptr && restoredLegacyMode->load() < 0.5f
           && restoredLegacyWindow != nullptr && std::abs (restoredLegacyWindow->load() - 100.0f) < 0.01f,
           "Older states missing Dynamic parameters restore defaults (mode="
               + juce::String (restoredLegacyMode != nullptr ? restoredLegacyMode->load() : -99.0f)
               + ", window="
               + juce::String (restoredLegacyWindow != nullptr ? restoredLegacyWindow->load() : -99.0f) + ")");

    processor.prepareToPlay (48000.0, 512);
    const auto file = writeAudioFile ("dynamic-scan-stereo.wav", false, makeKernel (2, 100000), 48000.0);
    setRawParameter (processor, "conv1Mode", 1.0f);
    setRawParameter (processor, "conv1Movement", 0.0f);
    setRawParameter (processor, "conv1Window", 10.0f);
    setRawParameter (processor, "conv1Speed", 4.0f);
    processor.loadKernelFile (0, file);
    runUntil (processor, [&] { return processor.getKernelDisplayData (0).channelCount == 2; });
    advanceProcessor (processor, 60);
    const auto forward = processor.getDynamicScanPosition (0);
    check (forward > 0, "Positive Linear speed scans forward through valid window positions");

    setRawParameter (processor, "conv1Speed", -4.0f);
    advanceProcessor (processor, 8);
    const auto reverse = processor.getDynamicScanPosition (0);
    check (reverse >= 0 && reverse < forward, "Negative Linear speed scans backward");

    setRawParameter (processor, "conv1Speed", 0.0f);
    advanceProcessor (processor, 8);
    const auto held = processor.getDynamicScanPosition (0);
    advanceProcessor (processor, 8);
    check (held >= 0 && processor.getDynamicScanPosition (0) == held,
           "Zero Linear speed holds its window position");

    const auto unpitchedLength = processor.getDynamicKernelLength (0);
    setRawParameter (processor, "conv1Pitch", 12.0f);
    advanceProcessor (processor, 30);
    const auto pitchedLength = processor.getDynamicKernelLength (0);
    check (unpitchedLength > 0 && pitchedLength > 0
           && std::abs (pitchedLength * 2 - unpitchedLength) < 8,
           "+12 st resamples the selected 10 ms slice to about half its length");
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

void testDynamicBothStagesFiniteAndStateRoundTrip()
{
    PkConvAudioProcessor processor;
    processor.prepareToPlay (48000.0, 512);
    const auto file = writeAudioFile ("dynamic-long-stereo.wav", false, makeKernel (2, 50000), 48000.0);
    for (int stage = 0; stage < 2; ++stage)
    {
        setRawParameter (processor, PkConvAudioProcessor::dynamicParameterId (stage, "Mode"), 1.0f);
        setRawParameter (processor, PkConvAudioProcessor::dynamicParameterId (stage, "Movement"), 1.0f);
        setRawParameter (processor, PkConvAudioProcessor::dynamicParameterId (stage, "Window"), 400.0f);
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
    PkConvAudioProcessor restored;
    restored.setStateInformation (state.getData(), static_cast<int> (state.getSize()));
    const auto* restoredMode = restored.parameters.getRawParameterValue ("conv2Mode");
    const auto* restoredWindow = restored.parameters.getRawParameterValue ("conv2Window");
    const auto* restoredPitch = restored.parameters.getRawParameterValue ("conv2Pitch");
    check (restoredMode != nullptr && restoredMode->load() > 0.5f
           && restoredWindow != nullptr && std::abs (restoredWindow->load() - 400.0f) < 0.01f
           && restoredPitch != nullptr && std::abs (restoredPitch->load() + 24.0f) < 0.01f,
           "Dynamic controls survive the existing processor state round trip");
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
    setRawParameter (processor, "conv1Window", 100.0f);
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

    KernelWaveform waveform ("Kernel 1", 0);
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
    waveform.setData (data);
    waveform.paint (graphics);
    data.channelCount = 2;
    data.durationSeconds = 30.0;
    auto stereoWaveformData = std::make_shared<PkConvAudioProcessor::WaveformData> (*waveformData);
    stereoWaveformData->channels[1].samples.assign (512, -0.1f);
    stereoWaveformData->channels[1].samples[256] = 0.1f;
    data.waveform = stereoWaveformData;
    waveform.setData (data);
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
    const auto font = juce::Font (juce::FontOptions (8.0f));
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
}

int main()
{
    juce::ScopedJuceInitialiser_GUI initialiseJuce;
    std::cout << std::unitbuf;
    std::cout << "pkConv processor checks\n";
    testFileLoadingAndFailurePreservation();
    testSilentKernelAndStateRoundTrip();
    testWaveformUsesDecodedFileLevel();
    testWaveformScreenshotReferences();
    testIndependentStagesAndSerialConvolution();
    testDynamicDefaultsAndScanControls();
    testDynamicBothStagesFiniteAndStateRoundTrip();
    testDynamicHeldFilterDoesNotDip();
    testMonoHostWithStereoKernel();
    testReplacementStressAndWaveforms();
    testWaveformTimeAxisTicks();
    testBypassSerialPathAndLimiter();
    std::cout << (failures == 0 ? "All checks passed.\n" : "Checks failed: ") << failures << '\n';
    return failures == 0 ? 0 : 1;
}

