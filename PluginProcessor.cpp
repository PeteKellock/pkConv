#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "BuildTimestamp.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace
{
constexpr auto stateMagic = "PKCONV_STATE_1";
constexpr auto displayStateExtensionMagic = "PKCONV_DISPLAY_1";
constexpr std::int64_t maximumKernelFloatSamples = 12 * 1024 * 1024;
constexpr double minimumKernelRate = 1000.0;
constexpr double maximumKernelRate = 768000.0;
constexpr double nearSilentEnergyThreshold = 1.0e-8;
constexpr int convolutionHeadSize = 256;
constexpr double limiterLookAheadSeconds = 0.005;
constexpr float limiterSoftThreshold = 0.85f;
constexpr double limiterReleaseSeconds = 0.05;

juce::AudioBuffer<float> resampleKernel (const juce::AudioBuffer<float>& source,
                                         double sourceRate,
                                         double destinationRate)
{
    if (source.getNumSamples() <= 0 || source.getNumChannels() <= 0
        || std::abs (sourceRate - destinationRate) < 0.01)
        return source;

    juce::AudioBuffer<float> sourceCopy (source);
    juce::MemoryAudioSource memorySource (sourceCopy, false);
    juce::ResamplingAudioSource resamplingSource (&memorySource, false, source.getNumChannels());
    const auto outputSamples = juce::jmax (1, juce::roundToInt (
        static_cast<double> (source.getNumSamples()) * destinationRate / sourceRate));
    resamplingSource.setResamplingRatio (sourceRate / destinationRate);
    resamplingSource.prepareToPlay (outputSamples, sourceRate);
    juce::AudioBuffer<float> result (source.getNumChannels(), outputSamples);
    result.clear();
    resamplingSource.getNextAudioBlock ({ &result, 0, outputSamples });
    resamplingSource.releaseResources();
    return result;
}

double maxChannelEnergy (const juce::AudioBuffer<float>& buffer)
{
    double maximum = 0.0;
    for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
    {
        double sum = 0.0;
        const auto* samples = buffer.getReadPointer (channel);
        for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
        {
            const auto value = static_cast<double> (samples[sample]);
            sum += value * value;
        }
        maximum = std::max (maximum, sum);
    }
    return maximum;
}

double normaliseUnitEnergy (juce::AudioBuffer<float>& buffer)
{
    const auto energy = maxChannelEnergy (buffer);
    if (energy >= nearSilentEnergyThreshold)
    {
        const auto gain = static_cast<float> (1.0 / std::sqrt (energy));
        buffer.applyGain (gain);
        return maxChannelEnergy (buffer);
    }
    return energy;
}

std::shared_ptr<const PkConvAudioProcessor::WaveformData> makeWaveform (
    const juce::AudioBuffer<float>& buffer)
{
    if (buffer.getNumSamples() <= 0)
        return {};

    auto result = std::make_shared<PkConvAudioProcessor::WaveformData>();

    for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
    {
        auto& wave = result->channels[static_cast<size_t> (channel)].samples;
        const auto* samples = buffer.getReadPointer (channel);
        wave.assign (samples, samples + buffer.getNumSamples());
    }

    return result;
}

bool acceptedExtension (const juce::File& file)
{
    const auto extension = file.getFileExtension().toLowerCase();
    return extension == ".wav" || extension == ".aif" || extension == ".aiff";
}
}

struct PkConvAudioProcessor::InstallPayload
{
    juce::AudioBuffer<float> samples;
    KernelDisplayData decodedFileDisplay;
    std::unique_ptr<juce::dsp::Convolution> engine;
    int stage = 0;
    juce::String filename;
    double sampleRate = 0.0;
    double maxChannelEnergy = 0.0;
    bool hasDecodedFileDisplay = false;
    bool clear = false;
};

struct PkConvAudioProcessor::LoadRequest
{
    enum class Kind { file, buffer, clear };
    Kind kind = Kind::clear;
    int stage = 0;
    juce::File file;
    KernelSnapshot snapshot;
};

class PkConvAudioProcessor::KernelWorker final
{
public:
    explicit KernelWorker (PkConvAudioProcessor& ownerIn) : owner (ownerIn)
    {
        thread = std::thread ([this] { run(); });
    }
    ~KernelWorker() { stop(); }

    void enqueue (std::unique_ptr<LoadRequest> request)
    {
        {
            const std::lock_guard<std::mutex> lock (mutex);
            const auto stage = static_cast<size_t> (request->stage);
            if (queued[stage] != nullptr)
                owner.outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
            queued[stage] = std::move (request);
            owner.outstandingRequests.fetch_add (1, std::memory_order_relaxed);
        }
        condition.notify_one();
    }

    void stop()
    {
        {
            const std::lock_guard<std::mutex> lock (mutex);
            stopping = true;
        }
        condition.notify_all();
        if (thread.joinable())
            thread.join();
    }

private:
    void drainRetired()
    {
        for (auto& retired : owner.retiredPayloads)
            delete retired.exchange (nullptr, std::memory_order_acq_rel);
    }

    bool popRequest (std::unique_ptr<LoadRequest>& result)
    {
        const std::lock_guard<std::mutex> lock (mutex);
        for (int offset = 0; offset < 2; ++offset)
        {
            const auto index = static_cast<size_t> ((nextStage + offset) % 2);
            if (queued[index] != nullptr)
            {
                result = std::move (queued[index]);
                nextStage = static_cast<int> ((index + 1) % 2);
                return true;
            }
        }
        return false;
    }

    bool decodeFile (const juce::File& file, juce::AudioBuffer<float>& buffer,
                     double& rate, juce::String& error)
    {
        if (! acceptedExtension (file))
        {
            error = "Choose a WAV or AIFF kernel.";
            return false;
        }
        if (! file.existsAsFile())
        {
            error = "The selected kernel file is unavailable.";
            return false;
        }

        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        if (reader == nullptr || reader->numChannels < 1 || reader->numChannels > 2
            || reader->lengthInSamples < 1 || ! std::isfinite (reader->sampleRate)
            || reader->sampleRate < minimumKernelRate || reader->sampleRate > maximumKernelRate
            || reader->lengthInSamples
                   > maximumKernelFloatSamples / static_cast<std::int64_t> (reader->numChannels))
        {
            error = "The selected file is not a supported mono/stereo WAV or AIFF kernel.";
            return false;
        }

        const auto frames = static_cast<int> (reader->lengthInSamples);
        buffer.setSize (static_cast<int> (reader->numChannels), frames, false, true, false);
        std::array<float*, 2> writePointers { buffer.getWritePointer (0), nullptr };
        if (reader->numChannels == 2)
            writePointers[1] = buffer.getWritePointer (1);
        if (! reader->read (writePointers.data(), static_cast<int> (reader->numChannels), 0, frames))
        {
            error = "The kernel could not be decoded. The previous kernel was kept.";
            return false;
        }
        for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
            for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
                if (! std::isfinite (buffer.getSample (channel, sample)))
                {
                    error = "The kernel contains invalid floating-point samples. The previous kernel was kept.";
                    return false;
                }
        rate = reader->sampleRate;
        return true;
    }

    void publishError (const juce::String& message)
    {
        const std::lock_guard<std::mutex> lock (owner.snapshotMutex);
        owner.lastLoadError = message;
    }

    void process (LoadRequest& request)
    {
        auto payload = std::make_unique<InstallPayload>();
        payload->stage = request.stage;
        double sourceRate = request.snapshot.sampleRate;
        juce::String filename;

        if (request.kind == LoadRequest::Kind::clear)
        {
            payload->clear = true;
            payload->samples.setSize (1, 1);
            payload->samples.setSample (0, 0, 1.0f);
            filename = {};
        }
        else if (request.kind == LoadRequest::Kind::file)
        {
            juce::String error;
            if (! decodeFile (request.file, payload->samples, sourceRate, error))
            {
                publishError (error);
                owner.outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
                return;
            }
            filename = request.file.getFileName();
        }
        else
        {
            payload->samples = std::move (request.snapshot.samples);
            filename = request.snapshot.filename;
            sourceRate = request.snapshot.sampleRate;
            if (request.snapshot.displayWaveform != nullptr
                && request.snapshot.displayChannelCount > 0
                && request.snapshot.displaySampleRate > 0.0)
            {
                auto& display = payload->decodedFileDisplay;
                display.filename = filename;
                display.sampleRate = request.snapshot.displaySampleRate;
                display.channelCount = request.snapshot.displayChannelCount;
                display.durationSeconds = static_cast<double> (
                    request.snapshot.displayWaveform->channels[0].samples.size())
                    / display.sampleRate;
                display.waveform = std::move (request.snapshot.displayWaveform);
                payload->hasDecodedFileDisplay = true;
            }
            payload->clear = payload->samples.getNumSamples() == 0;
            if (payload->clear)
            {
                payload->samples.setSize (1, 1);
                payload->samples.setSample (0, 0, 1.0f);
            }
        }

        if (! payload->clear)
        {
            if (! payload->hasDecodedFileDisplay)
            {
                auto& display = payload->decodedFileDisplay;
                display.filename = filename;
                display.sampleRate = sourceRate;
                display.channelCount = payload->samples.getNumChannels();
                display.durationSeconds = sourceRate > 0.0
                    ? static_cast<double> (payload->samples.getNumSamples()) / sourceRate : 0.0;
                display.waveform = makeWaveform (payload->samples);
                payload->hasDecodedFileDisplay = true;
            }
        }

        {
            const std::lock_guard<std::mutex> lock (owner.preparationMutex);
            const auto hostRate = owner.currentSampleRate;
            if (! std::isfinite (sourceRate) || sourceRate <= 0.0)
                sourceRate = hostRate;
            const auto convertedFrames = static_cast<double> (payload->samples.getNumSamples())
                * hostRate / sourceRate;
            if (! payload->clear
                && (! std::isfinite (convertedFrames) || convertedFrames < 1.0
                    || convertedFrames * payload->samples.getNumChannels() > maximumKernelFloatSamples))
            {
                publishError ("The kernel is too large at the current host sample rate.");
                owner.outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
                return;
            }
            auto normalized = resampleKernel (payload->samples, sourceRate, hostRate);
            if (request.kind == LoadRequest::Kind::buffer && std::abs (sourceRate - hostRate) < 0.01)
                payload->maxChannelEnergy = maxChannelEnergy (normalized);
            else
                payload->maxChannelEnergy = normaliseUnitEnergy (normalized);
            payload->samples = std::move (normalized);
            payload->sampleRate = hostRate;
            payload->filename = filename;
            owner.updateSnapshotFromPayload (*payload);

            if (! payload->clear)
            {
                payload->engine = std::make_unique<juce::dsp::Convolution> (
                    juce::dsp::Convolution::NonUniform { convolutionHeadSize });
                payload->engine->loadImpulseResponse (
                    std::move (payload->samples), hostRate,
                    juce::dsp::Convolution::Stereo::yes, juce::dsp::Convolution::Trim::no,
                    juce::dsp::Convolution::Normalise::no);
                const juce::dsp::ProcessSpec spec { hostRate,
                    static_cast<juce::uint32> (owner.maximumBlockSize),
                    static_cast<juce::uint32> (owner.activeChannels) };
                payload->engine->prepare (spec);
                payload->engine->reset();
            }

            auto* raw = payload.release();
            const auto stage = static_cast<size_t> (request.stage);
            if (auto* superseded = owner.pendingInstalls[stage].exchange (raw, std::memory_order_acq_rel))
            {
                delete superseded;
                owner.outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
            }
            publishError ({});
        }
    }

    void run()
    {
        for (;;)
        {
            drainRetired();
            std::unique_ptr<LoadRequest> request;
            if (! popRequest (request))
            {
                std::unique_lock<std::mutex> lock (mutex);
                condition.wait_for (lock, std::chrono::milliseconds (5), [this]
                {
                    return stopping || queued[0] != nullptr || queued[1] != nullptr;
                });
                if (stopping && queued[0] == nullptr && queued[1] == nullptr)
                    break;
                continue;
            }
            process (*request);
            drainRetired();
        }
        drainRetired();
    }

    PkConvAudioProcessor& owner;
    std::thread thread;
    std::mutex mutex;
    std::condition_variable condition;
    std::array<std::unique_ptr<LoadRequest>, 2> queued;
    int nextStage = 0;
    bool stopping = false;
};

PkConvAudioProcessor::PkConvAudioProcessor()
    : AudioProcessor (BusesProperties().withInput ("Input", juce::AudioChannelSet::stereo(), true)
                                       .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      parameters (*this, nullptr, "PKCONV_STATE_V1", createParameterLayout())
{
    for (auto& pending : pendingInstalls)
        pending.store (nullptr, std::memory_order_relaxed);
    for (auto& retired : retiredPayloads)
        retired.store (nullptr, std::memory_order_relaxed);
    kernelWorker = std::make_unique<KernelWorker> (*this);
}

PkConvAudioProcessor::~PkConvAudioProcessor()
{
    if (kernelWorker != nullptr)
        kernelWorker->stop();
    for (auto& pending : pendingInstalls)
        delete pending.exchange (nullptr, std::memory_order_acq_rel);
    for (auto& retired : retiredPayloads)
        delete retired.exchange (nullptr, std::memory_order_acq_rel);
    for (auto* deferred : deferredRetirement)
        delete deferred;
    for (auto* active : activeEngines)
        delete active;
    for (auto* previous : previousEngines)
        delete previous;
}

juce::AudioProcessorValueTreeState::ParameterLayout PkConvAudioProcessor::createParameterLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;
    layout.add (std::make_unique<juce::AudioParameterBool> (
        juce::ParameterID { "pluginOn", 1 }, "Plugin On", true));
    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "wetDry", 1 }, "Wet/Dry",
        juce::NormalisableRange<float> { 0.0f, 1.0f, 0.001f }, 1.0f));
    return layout;
}

bool PkConvAudioProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto input = layouts.getMainInputChannelSet();
    const auto output = layouts.getMainOutputChannelSet();
    return input == output && (input == juce::AudioChannelSet::mono()
                               || input == juce::AudioChannelSet::stereo());
}

void PkConvAudioProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    std::array<KernelSnapshot, 2> kernelsToRestore;
    {
        const std::lock_guard<std::mutex> lock (preparationMutex);
        currentSampleRate = juce::jlimit (minimumKernelRate, maximumKernelRate, sampleRate);
        maximumBlockSize = juce::jmax (1, samplesPerBlock);
        activeChannels = juce::jlimit (1, 2, getTotalNumOutputChannels());
        dryBuffer.setSize (activeChannels, maximumBlockSize, false, true, true);
        stageOldBuffer.setSize (activeChannels, maximumBlockSize, false, true, true);
        stageNewBuffer.setSize (activeChannels, maximumBlockSize, false, true, true);
        wetDrySmoother.reset (currentSampleRate, 0.02);
        wetDrySmoother.setCurrentAndTargetValue (
            parameters.getRawParameterValue ("wetDry")->load (std::memory_order_relaxed));

        kernelTransitionSamples = juce::jmax (1, juce::roundToInt (currentSampleRate * 0.05));
        limiterLookAheadSamples = juce::jmax (1, juce::roundToInt (currentSampleRate * limiterLookAheadSeconds));
        const auto ringSize = static_cast<size_t> (limiterLookAheadSamples);
        limiterDelay.assign (ringSize, { 0.0f, 0.0f });
        const auto dequeSize = ringSize + 2;
        limiterPeakValues.assign (dequeSize, 0.0f);
        limiterPeakIndices.assign (dequeSize, 0);
        limiterDequeHead = limiterDequeTail = limiterDelayIndex = 0;
        limiterSampleIndex = 0;
        limiterGain = 1.0f;
        limiterReleaseCoefficient = static_cast<float> (
            std::exp (-1.0 / (currentSampleRate * limiterReleaseSeconds)));
        setLatencySamples (limiterLookAheadSamples);
        dspLoadPercent.store (0.0f, std::memory_order_relaxed);
        smoothedDspLoadPercent = 0.0f;

        for (auto& pending : pendingInstalls)
            if (pending.exchange (nullptr, std::memory_order_acq_rel) != nullptr)
                outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
        for (auto*& active : activeEngines)
        {
            delete active;
            active = nullptr;
        }
        for (auto*& previous : previousEngines)
        {
            delete previous;
            previous = nullptr;
        }
        for (auto*& deferred : deferredRetirement)
        {
            delete deferred;
            deferred = nullptr;
        }
        transitionActive = {};
        transitionProgress = {};

        const std::lock_guard<std::mutex> snapshotLock (snapshotMutex);
        kernelsToRestore = snapshots;
    }

    for (int stage = 0; stage < 2; ++stage)
        if (kernelsToRestore[static_cast<size_t> (stage)].samples.getNumSamples() > 0)
            enqueueBufferRequest (stage, std::move (kernelsToRestore[static_cast<size_t> (stage)]));
}

void PkConvAudioProcessor::releaseResources() {}

void PkConvAudioProcessor::retirePayloadFromAudioThread (int stage, InstallPayload* payload) noexcept
{
    if (payload == nullptr)
        return;
    auto& slot = retiredPayloads[static_cast<size_t> (stage)];
    InstallPayload* expected = nullptr;
    if (! slot.compare_exchange_strong (expected, payload, std::memory_order_release,
                                        std::memory_order_relaxed))
        deferredRetirement[static_cast<size_t> (stage)] = payload;
}

void PkConvAudioProcessor::processBlock (juce::AudioBuffer<float>& buffer,
                                         juce::MidiBuffer& midiMessages)
{
    juce::ignoreUnused (midiMessages);
    const auto start = std::chrono::steady_clock::now();
    juce::ScopedNoDenormals noDenormals;

    for (int stage = 0; stage < 2; ++stage)
    {
        const auto index = static_cast<size_t> (stage);
        auto*& deferred = deferredRetirement[static_cast<size_t> (stage)];
        if (deferred != nullptr)
        {
            InstallPayload* expected = nullptr;
            if (retiredPayloads[index].compare_exchange_strong (
                    expected, deferred, std::memory_order_release, std::memory_order_relaxed))
                deferred = nullptr;
        }

        if (deferred == nullptr && ! transitionActive[index] && previousEngines[index] != nullptr)
        {
            retirePayloadFromAudioThread (stage, previousEngines[index]);
            previousEngines[index] = nullptr;
        }

        if (deferred == nullptr && ! transitionActive[index] && previousEngines[index] == nullptr)
        {
            if (auto* payload = pendingInstalls[index].exchange (nullptr, std::memory_order_acq_rel))
            {
                previousEngines[index] = activeEngines[index];
                activeEngines[index] = payload;
                transitionActive[index] = true;
                transitionProgress[index] = 0;
                outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
            }
        }
    }

    const auto channels = juce::jmin (buffer.getNumChannels(), activeChannels);
    const auto samples = buffer.getNumSamples();
    if (channels <= 0 || samples <= 0 || dryBuffer.getNumSamples() <= 0)
        return;

    if (parameters.getRawParameterValue ("pluginOn")->load (std::memory_order_relaxed) < 0.5f)
        return;

    wetDrySmoother.setTargetValue (
        parameters.getRawParameterValue ("wetDry")->load (std::memory_order_relaxed));
    for (int offset = 0; offset < samples; offset += dryBuffer.getNumSamples())
    {
        const auto chunkSize = juce::jmin (dryBuffer.getNumSamples(), samples - offset);
        for (int channel = 0; channel < channels; ++channel)
            dryBuffer.copyFrom (channel, 0, buffer, channel, offset, chunkSize);

        for (int stage = 0; stage < 2; ++stage)
        {
            const auto index = static_cast<size_t> (stage);
            auto block = juce::dsp::AudioBlock<float> (buffer)
                .getSubBlock (static_cast<size_t> (offset), static_cast<size_t> (chunkSize))
                .getSubsetChannelBlock (0, static_cast<size_t> (channels));

            if (! transitionActive[index])
            {
                auto* active = activeEngines[index];
                if (active != nullptr && active->engine != nullptr)
                {
                    const juce::dsp::ProcessContextReplacing<float> context (block);
                    active->engine->process (context);
                }
                continue;
            }

            for (int channel = 0; channel < channels; ++channel)
            {
                stageOldBuffer.copyFrom (channel, 0, buffer, channel, offset, chunkSize);
                stageNewBuffer.copyFrom (channel, 0, buffer, channel, offset, chunkSize);
            }

            auto oldBlock = juce::dsp::AudioBlock<float> (stageOldBuffer)
                .getSubBlock (0, static_cast<size_t> (chunkSize))
                .getSubsetChannelBlock (0, static_cast<size_t> (channels));
            auto newBlock = juce::dsp::AudioBlock<float> (stageNewBuffer)
                .getSubBlock (0, static_cast<size_t> (chunkSize))
                .getSubsetChannelBlock (0, static_cast<size_t> (channels));
            auto* oldEngine = previousEngines[index];
            auto* newEngine = activeEngines[index];
            if (oldEngine != nullptr && oldEngine->engine != nullptr)
            {
                const juce::dsp::ProcessContextReplacing<float> context (oldBlock);
                oldEngine->engine->process (context);
            }
            if (newEngine != nullptr && newEngine->engine != nullptr)
            {
                const juce::dsp::ProcessContextReplacing<float> context (newBlock);
                newEngine->engine->process (context);
            }

            for (int sample = 0; sample < chunkSize; ++sample)
            {
                const auto alpha = juce::jmin (1.0f,
                    static_cast<float> (transitionProgress[index])
                        / static_cast<float> (kernelTransitionSamples));
                for (int channel = 0; channel < channels; ++channel)
                {
                    const auto oldValue = stageOldBuffer.getSample (channel, sample);
                    const auto newValue = stageNewBuffer.getSample (channel, sample);
                    buffer.setSample (channel, offset + sample,
                                      oldValue + alpha * (newValue - oldValue));
                }
                if (transitionProgress[index] < kernelTransitionSamples)
                    ++transitionProgress[index];
                if (transitionProgress[index] >= kernelTransitionSamples)
                    transitionActive[index] = false;
            }
        }

        for (int sample = 0; sample < chunkSize; ++sample)
        {
            const auto wet = wetDrySmoother.getNextValue();
            for (int channel = 0; channel < channels; ++channel)
            {
                const auto dry = dryBuffer.getSample (channel, sample);
                const auto processed = buffer.getSample (channel, offset + sample);
                buffer.setSample (channel, offset + sample, (1.0f - wet) * dry + wet * processed);
            }
        }
        processLimiter (buffer, offset, chunkSize);
    }

    const auto elapsed = std::chrono::duration<double> (std::chrono::steady_clock::now() - start).count();
    const auto blockSeconds = static_cast<double> (samples) / currentSampleRate;
    const auto measured = static_cast<float> (100.0 * elapsed / juce::jmax (1.0e-9, blockSeconds));
    const auto smoothing = 1.0f - std::exp (static_cast<float> (-blockSeconds / 0.25));
    smoothedDspLoadPercent += smoothing * (measured - smoothedDspLoadPercent);
    dspLoadPercent.store (smoothedDspLoadPercent, std::memory_order_relaxed);
}

void PkConvAudioProcessor::processLimiter (juce::AudioBuffer<float>& buffer,
                                           int startSample, int numSamples) noexcept
{
    const auto channels = juce::jmin (buffer.getNumChannels(), activeChannels);
    const auto dequeSize = limiterPeakValues.size();
    if (limiterDelay.empty() || dequeSize < 3)
        return;

    const auto endSample = juce::jmin (buffer.getNumSamples(), startSample + numSamples);
    for (int sample = startSample; sample < endSample; ++sample)
    {
        auto left = buffer.getSample (0, sample);
        auto right = channels > 1 ? buffer.getSample (1, sample) : left;
        if (! std::isfinite (left)) left = 0.0f;
        if (! std::isfinite (right)) right = 0.0f;
        const auto peak = juce::jmax (std::abs (left), std::abs (right));
        const auto index = limiterSampleIndex++;

        while (limiterDequeHead != limiterDequeTail)
        {
            const auto last = (limiterDequeTail + dequeSize - 1) % dequeSize;
            if (limiterPeakValues[last] > peak)
                break;
            limiterDequeTail = last;
        }
        limiterPeakValues[limiterDequeTail] = peak;
        limiterPeakIndices[limiterDequeTail] = index;
        limiterDequeTail = (limiterDequeTail + 1) % dequeSize;

        const auto earliest = index > static_cast<std::uint64_t> (limiterLookAheadSamples)
            ? index - static_cast<std::uint64_t> (limiterLookAheadSamples) : 0;
        while (limiterDequeHead != limiterDequeTail
               && limiterPeakIndices[limiterDequeHead] < earliest)
            limiterDequeHead = (limiterDequeHead + 1) % dequeSize;

        const auto windowPeak = limiterPeakValues[limiterDequeHead];
        auto targetGain = 1.0f;
        if (windowPeak > limiterSoftThreshold)
        {
            const auto width = 1.0f - limiterSoftThreshold;
            const auto softened = limiterSoftThreshold
                + width * std::tanh ((windowPeak - limiterSoftThreshold) / width);
            targetGain = softened / windowPeak;
        }
        if (targetGain < limiterGain)
            limiterGain = targetGain;
        else
            limiterGain = targetGain + limiterReleaseCoefficient * (limiterGain - targetGain);

        const auto delayed = limiterDelay[limiterDelayIndex];
        limiterDelay[limiterDelayIndex] = { left, right };
        limiterDelayIndex = (limiterDelayIndex + 1) % limiterDelay.size();
        auto outLeft = delayed[0] * limiterGain;
        auto outRight = delayed[1] * limiterGain;
        outLeft = juce::jlimit (-1.0f, 1.0f, outLeft);
        outRight = juce::jlimit (-1.0f, 1.0f, outRight);
        buffer.setSample (0, sample, outLeft);
        if (channels > 1)
            buffer.setSample (1, sample, outRight);
    }
}

void PkConvAudioProcessor::loadKernelFile (int stage, const juce::File& file)
{
    enqueueFileRequest (stage, file);
}

void PkConvAudioProcessor::clearKernel (int stage)
{
    enqueueClearRequest (stage);
}

void PkConvAudioProcessor::enqueueFileRequest (int stage, juce::File file)
{
    if (stage < 0 || stage > 1 || kernelWorker == nullptr)
        return;
    auto request = std::make_unique<LoadRequest>();
    request->kind = LoadRequest::Kind::file;
    request->stage = stage;
    request->file = std::move (file);
    kernelWorker->enqueue (std::move (request));
}

void PkConvAudioProcessor::enqueueBufferRequest (int stage, KernelSnapshot snapshot)
{
    auto request = std::make_unique<LoadRequest>();
    request->kind = LoadRequest::Kind::buffer;
    request->stage = stage;
    request->snapshot = std::move (snapshot);
    kernelWorker->enqueue (std::move (request));
}

void PkConvAudioProcessor::enqueueClearRequest (int stage)
{
    if (stage < 0 || stage > 1 || kernelWorker == nullptr)
        return;
    auto request = std::make_unique<LoadRequest>();
    request->kind = LoadRequest::Kind::clear;
    request->stage = stage;
    kernelWorker->enqueue (std::move (request));
}

void PkConvAudioProcessor::updateSnapshotFromPayload (const InstallPayload& payload)
{
    KernelSnapshot snapshot;
    snapshot.samples = payload.clear ? juce::AudioBuffer<float>() : juce::AudioBuffer<float> (payload.samples);
    snapshot.filename = payload.clear ? juce::String() : payload.filename;
    snapshot.sampleRate = payload.clear ? 0.0 : payload.sampleRate;
    snapshot.maxChannelEnergy = payload.clear ? 0.0 : payload.maxChannelEnergy;

    KernelDisplayData display;
    if (payload.hasDecodedFileDisplay)
        display = payload.decodedFileDisplay;
    else
    {
        display.filename = snapshot.filename;
        display.sampleRate = snapshot.sampleRate;
        display.channelCount = snapshot.samples.getNumChannels();
        display.durationSeconds = display.channelCount > 0 && snapshot.sampleRate > 0.0
            ? static_cast<double> (snapshot.samples.getNumSamples()) / snapshot.sampleRate : 0.0;
        display.waveform = makeWaveform (snapshot.samples);
    }
    display.maxChannelEnergy = snapshot.maxChannelEnergy;
    snapshot.displayWaveform = display.waveform;
    snapshot.displaySampleRate = display.sampleRate;
    snapshot.displayChannelCount = display.channelCount;

    const auto stage = static_cast<size_t> (payload.stage);
    const std::lock_guard<std::mutex> lock (snapshotMutex);
    snapshots[stage] = std::move (snapshot);
    displayData[stage] = std::move (display);
}

PkConvAudioProcessor::KernelDisplayData PkConvAudioProcessor::getKernelDisplayData (int stage) const
{
    if (stage < 0 || stage > 1)
        return {};
    const std::lock_guard<std::mutex> lock (snapshotMutex);
    return displayData[static_cast<size_t> (stage)];
}

juce::String PkConvAudioProcessor::getLastLoadError() const
{
    const std::lock_guard<std::mutex> lock (snapshotMutex);
    return lastLoadError;
}

bool PkConvAudioProcessor::waitForKernelRequests (int timeoutMilliseconds)
{
    const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32> (timeoutMilliseconds);
    while (juce::Time::getMillisecondCounter() < deadline)
    {
        if (outstandingRequests.load (std::memory_order_relaxed) == 0)
            return true;
        juce::Thread::sleep (2);
    }
    return outstandingRequests.load (std::memory_order_relaxed) == 0;
}

void PkConvAudioProcessor::getStateInformation (juce::MemoryBlock& destinationData)
{
    destinationData.reset();
    juce::MemoryOutputStream output (destinationData, false);
    output.writeString (stateMagic);
    const auto xml = parameters.copyState().createXml();
    output.writeString (xml != nullptr ? xml->toString() : juce::String());

    const std::lock_guard<std::mutex> lock (snapshotMutex);
    for (const auto& snapshot : snapshots)
    {
        const auto hasKernel = snapshot.samples.getNumChannels() > 0 && snapshot.samples.getNumSamples() > 0;
        output.writeBool (hasKernel);
        if (! hasKernel)
            continue;
        output.writeString (snapshot.filename);
        output.writeDouble (snapshot.sampleRate);
        output.writeInt (snapshot.samples.getNumChannels());
        output.writeInt (snapshot.samples.getNumSamples());
        for (int channel = 0; channel < snapshot.samples.getNumChannels(); ++channel)
            for (int sample = 0; sample < snapshot.samples.getNumSamples(); ++sample)
                output.writeFloat (snapshot.samples.getSample (channel, sample));
    }

    // The DSP snapshot above contains the resampled, unit-energy kernel. Save
    // the source-level waveform separately so state restore can reproduce the
    // same fixed-full-scale display as loading that source file manually.
    output.writeString (displayStateExtensionMagic);
    for (const auto& snapshot : snapshots)
    {
        const auto hasDisplay = snapshot.displayWaveform != nullptr
            && snapshot.displayChannelCount > 0
            && snapshot.displayChannelCount <= 2
            && snapshot.displaySampleRate >= minimumKernelRate
            && snapshot.displaySampleRate <= maximumKernelRate
            && ! snapshot.displayWaveform->channels[0].samples.empty();
        output.writeBool (hasDisplay);
        if (! hasDisplay)
            continue;

        const auto frames = snapshot.displayWaveform->channels[0].samples.size();
        output.writeDouble (snapshot.displaySampleRate);
        output.writeInt (snapshot.displayChannelCount);
        output.writeInt (static_cast<int> (frames));
        for (int channel = 0; channel < snapshot.displayChannelCount; ++channel)
            for (const auto sample : snapshot.displayWaveform->channels[static_cast<size_t> (channel)].samples)
                output.writeFloat (sample);
    }
}

void PkConvAudioProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (data == nullptr || sizeInBytes <= 0)
        return;
    juce::MemoryInputStream input (data, static_cast<size_t> (sizeInBytes), false);
    if (input.readString() != stateMagic)
        return;

    const auto xmlText = input.readString();
    auto xml = juce::XmlDocument::parse (xmlText);
    if (xml == nullptr)
        return;
    auto state = juce::ValueTree::fromXml (*xml);
    if (! state.isValid() || state.getType() != parameters.state.getType())
        return;

    std::array<KernelSnapshot, 2> restored;
    for (auto& snapshot : restored)
    {
        if (! input.readBool())
            continue;
        snapshot.filename = input.readString();
        snapshot.sampleRate = input.readDouble();
        const auto channels = input.readInt();
        const auto frames = input.readInt();
        if (channels < 1 || channels > 2 || frames < 1
            || static_cast<std::int64_t> (channels) * frames > maximumKernelFloatSamples
            || ! std::isfinite (snapshot.sampleRate) || snapshot.sampleRate < minimumKernelRate
            || snapshot.sampleRate > maximumKernelRate)
            return;
        const auto audioBytes = static_cast<std::uint64_t> (channels)
            * static_cast<std::uint64_t> (frames) * sizeof (float);
        const auto remainingBytes = input.getNumBytesRemaining();
        if (remainingBytes < 0 || audioBytes > static_cast<std::uint64_t> (remainingBytes))
            return;
        snapshot.samples.setSize (channels, frames, false, true, false);
        for (int channel = 0; channel < channels; ++channel)
            for (int sample = 0; sample < frames; ++sample)
            {
                const auto value = input.readFloat();
                if (! std::isfinite (value))
                    return;
                snapshot.samples.setSample (channel, sample, value);
            }
        snapshot.maxChannelEnergy = maxChannelEnergy (snapshot.samples);
    }

    // Older states end after the DSP kernels. New states append the original
    // source-level samples as an optional display-only extension.
    if (input.getNumBytesRemaining() > 0)
    {
        if (input.readString() != displayStateExtensionMagic)
            return;

        for (auto& snapshot : restored)
        {
            if (! input.readBool())
                continue;
            const auto displayRate = input.readDouble();
            const auto channels = input.readInt();
            const auto frames = input.readInt();
            if (snapshot.samples.getNumSamples() <= 0 || channels < 1 || channels > 2 || frames < 1
                || static_cast<std::int64_t> (channels) * frames > maximumKernelFloatSamples
                || ! std::isfinite (displayRate) || displayRate < minimumKernelRate
                || displayRate > maximumKernelRate)
                return;
            const auto audioBytes = static_cast<std::uint64_t> (channels)
                * static_cast<std::uint64_t> (frames) * sizeof (float);
            const auto remainingBytes = input.getNumBytesRemaining();
            if (remainingBytes < 0 || audioBytes > static_cast<std::uint64_t> (remainingBytes))
                return;

            auto display = std::make_shared<WaveformData>();
            snapshot.displayChannelCount = channels;
            snapshot.displaySampleRate = displayRate;
            for (int channel = 0; channel < channels; ++channel)
            {
                auto& samples = display->channels[static_cast<size_t> (channel)].samples;
                samples.resize (static_cast<size_t> (frames));
                for (auto& sample : samples)
                {
                    sample = input.readFloat();
                    if (! std::isfinite (sample))
                        return;
                }
            }
            snapshot.displayWaveform = std::move (display);
        }
        if (input.getNumBytesRemaining() != 0)
            return;
    }

    parameters.replaceState (state);
    for (int stage = 0; stage < 2; ++stage)
        enqueueBufferRequest (stage, std::move (restored[static_cast<size_t> (stage)]));
}

juce::AudioProcessorParameter* PkConvAudioProcessor::getBypassParameter() const
{
    return parameters.getParameter ("pluginOn");
}

juce::AudioProcessorEditor* PkConvAudioProcessor::createEditor()
{
    return new PkConvAudioProcessorEditor (*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new PkConvAudioProcessor();
}

