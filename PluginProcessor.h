#pragma once

#include <JuceHeader.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

class PkConvAudioProcessor final : public juce::AudioProcessor
{
public:
    struct WaveformChannel
    {
        std::vector<float> samples;
    };

    struct WaveformData
    {
        std::array<WaveformChannel, 2> channels;
        int sourceSampleCount = 0;
    };

    struct KernelDisplayData
    {
        juce::String filename;
        double sampleRate = 0.0;
        double durationSeconds = 0.0;
        int channelCount = 0;
        double maxChannelEnergy = 0.0;
        std::shared_ptr<const WaveformData> waveform;
        float decay = 1.0f;
        int pitch = 0;
        float bandFrequency = 1000.0f;
        float bandGain = 0.0f;
    };

    struct ActiveKernelShape
    {
        int pitch = 0;
        float bandFrequency = 1000.0f;
        float bandGain = 0.0f;
        float decay = 1.0f;
        std::uint64_t transitionSamplesRemaining = 0;
    };

    PkConvAudioProcessor();
    ~PkConvAudioProcessor() override;

    void prepareToPlay (double sampleRate, int maximumExpectedSamplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 120.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock& destinationData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;
    juce::AudioProcessorParameter* getBypassParameter() const override;

    void loadKernelFile (int stage, const juce::File& file);
    static bool isSupportedKernelFileExtension (const juce::File& file);
    void clearKernel (int stage);
    KernelDisplayData getKernelDisplayData (int stage) const;
    ActiveKernelShape getActiveKernelShape (int stage) const noexcept;
    ActiveKernelShape getActiveAuditionKernelShape (int stage) const noexcept;
    void setAuditionHome (int stage, double seconds) noexcept;
    void playAudition (int stage) noexcept;
    void pauseAudition (int stage) noexcept;
    double getAuditionHead (int stage) const noexcept;
    double getAuditionHome (int stage) const noexcept;
    bool isAuditionPlaying (int stage) const noexcept;
    juce::String getKernelPath (int stage) const;
    juce::String getKernelLoadError (int stage) const;
    juce::String getLastLoadError() const;
    bool waitForKernelRequests (int timeoutMilliseconds);
    static juce::String dynamicParameterId (int stage, const juce::String& control);
    static juce::NormalisableRange<float> bandFrequencyRange();
    static float decayEnvelopeGain (float decay, int kernelSamples,
                                    double sampleRate, int sampleIndex) noexcept;
    static float effectiveBandFrequency (float centreFrequency, double sampleRate) noexcept;
    static float bandEqQ (float gainDb) noexcept;
    static float bandEqResponseDb (float frequency, float centreFrequency,
                                   float gainDb, double sampleRate) noexcept;
    float getDspLoad() const noexcept { return dspLoadPercent.load (std::memory_order_relaxed); }
    double getActiveSampleRateForUI() const noexcept
    { return activeSampleRateForUI.load (std::memory_order_relaxed); }
    int getDynamicScanPosition (int stage) const noexcept;
    int getDynamicKernelLength (int stage) const noexcept;
    int getPreparedStaticBlockSize (int stage) const noexcept
    {
        if (stage < 0 || stage >= 2)
            return 0;
        return activeStaticBlockSizes[static_cast<size_t> (stage)].load (std::memory_order_acquire);
    }
    juce::AudioProcessorValueTreeState parameters;

private:
    struct KernelSnapshot
    {
        juce::AudioBuffer<float> samples;
        juce::String filename;
        juce::String fullPath;
        double sampleRate = 0.0;
        double maxChannelEnergy = 0.0;
        float previewBasePeak = 0.0f;
        int processedPitch = 0;
        float processedBandFrequency = 1000.0f;
        float processedBandGain = 0.0f;
        float processedDecay = 1.0f;
        std::shared_ptr<const WaveformData> displayWaveform;
        std::shared_ptr<const juce::AudioBuffer<float>> auditionAudio;
        double displaySampleRate = 0.0;
        int displayChannelCount = 0;
    };

    struct InstallPayload;
    struct LoadRequest;
    struct InputHistory;
    class KernelWorker;

    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();
    void enqueueFileRequest (int stage, juce::File file);
    void enqueueRestoreRequest (int stage, juce::String path);
    void enqueueBufferRequest (int stage, KernelSnapshot snapshot);
    void enqueueClearRequest (int stage);
    bool updateSnapshotFromPayload (const InstallPayload& payload);
    void processPayload (InstallPayload& payload, juce::AudioBuffer<float>& buffer,
                         int offset, int numSamples, int channels) noexcept;
    bool payloadHasConvolver (const InstallPayload* payload) const noexcept;
    void retirePayloadFromAudioThread (int stage, InstallPayload* payload) noexcept;
    void renderAuditionBlock (juce::AudioBuffer<float>& buffer, int offset,
                              int numSamples, int channels) noexcept;
    void processLimiter (juce::AudioBuffer<float>& buffer, int startSample, int numSamples) noexcept;
    void updateDspLoad (std::chrono::steady_clock::time_point blockStart, int samples) noexcept;

    juce::dsp::ConvolutionMessageQueue convolutionQueue;
    std::unique_ptr<KernelWorker> kernelWorker;
    std::array<std::atomic<InstallPayload*>, 2> pendingInstalls {};
    std::array<std::atomic<InstallPayload*>, 2> retiredPayloads {};
    std::array<InstallPayload*, 2> deferredRetirement {};
    std::array<std::atomic<InstallPayload*>, 2> pendingAuditionPreviews {};
    std::array<std::atomic<InstallPayload*>, 2> retiredAuditionPreviews {};
    std::array<InstallPayload*, 2> deferredAuditionPreviewRetirement {};
    std::array<InstallPayload*, 2> activeAuditionPreviews {};
    std::array<std::atomic<int>, 2> activeAuditionPitch {};
    std::array<std::atomic<float>, 2> activeAuditionBandFrequency {};
    std::array<std::atomic<float>, 2> activeAuditionBandGain {};
    std::array<std::atomic<float>, 2> activeAuditionDecay {};
    std::array<InstallPayload*, 2> activeEngines {};
    std::array<InstallPayload*, 2> previousEngines {};
    std::array<float, 2> compressorEnvelope {};
    std::array<bool, 2> transitionActive {};
    std::array<int, 2> transitionProgress {};
    std::array<int, 2> transitionLengths {};
    std::array<std::unique_ptr<InputHistory>, 2> inputHistory;
    std::array<std::atomic<std::uint64_t>, 2> historyWriteClocks {};
    std::array<std::atomic<std::uint64_t>, 2> snapshotVersions {};
    std::array<std::atomic<std::uint64_t>, 2> kernelRequestVersions {};
    std::array<std::atomic<std::uint64_t>, 2> settledKernelRequestVersions {};
    std::atomic<std::uint64_t> processedSampleClock { 0 };
    std::array<std::atomic<bool>, 2> historyRefreshRequested {};
    std::array<std::atomic<bool>, 2> resetDynamicStateRequested {};
    std::array<std::atomic<int>, 2> activeDynamicStarts {};
    std::array<std::atomic<int>, 2> activeDynamicLengths {};
    std::array<std::atomic<int>, 2> activeStaticBlockSizes {};
    std::array<std::atomic<int>, 2> preparedStaticBlockSizes {};
    std::array<std::atomic<bool>, 2> restoredDynamicWindowCounts {};
    std::array<std::atomic<int>, 2> installedKernelPitch {};
    std::array<std::atomic<float>, 2> installedKernelBandFrequency {};
    std::array<std::atomic<float>, 2> installedKernelBandGain {};
    std::array<std::atomic<float>, 2> installedKernelDecay {};
    std::array<std::atomic<int>, 2> activeKernelPitch {};
    std::array<std::atomic<float>, 2> activeKernelBandFrequency {};
    std::array<std::atomic<float>, 2> activeKernelBandGain {};
    std::array<std::atomic<float>, 2> activeKernelDecay {};
    std::array<std::atomic<std::uint64_t>, 2> activeKernelShapeReadyAt {};
    std::array<std::vector<std::array<float, 2>>, 2> parallelLatencyDelays;
    std::array<std::size_t, 2> parallelLatencyDelayIndices {};
    std::array<std::atomic<double>, 2> auditionHome {};
    std::array<std::atomic<double>, 2> auditionHead {};
    std::array<std::atomic<bool>, 2> auditionRequested {};
    std::array<std::atomic<int>, 2> auditionCommandVersion {};
    std::array<int, 2> auditionSeenCommand {};
    int auditionStage = -1;
    int auditionPendingStage = -1;
    int auditionFadeOutRemaining = 0;

    mutable std::mutex snapshotMutex;
    std::array<KernelSnapshot, 2> snapshots;
    std::array<KernelDisplayData, 2> displayData;
    std::array<juce::String, 2> kernelPaths;
    std::array<juce::String, 2> kernelLoadErrors;
    juce::String lastLoadError;
    mutable std::mutex preparationMutex;
    std::atomic<int> outstandingRequests { 0 };

    juce::AudioBuffer<float> dryBuffer;
    juce::AudioBuffer<float> dryAlignedBuffer;
    std::vector<std::array<float, 2>> dryLatencyDelay;
    std::size_t dryLatencyDelayIndex = 0;
    juce::AudioBuffer<float> stageOldBuffer;
    juce::AudioBuffer<float> stageNewBuffer;
    juce::AudioBuffer<float> parallelStageOneBuffer;
    juce::SmoothedValue<float> wetDrySmoother;
    std::vector<float> limiterPeakValues;
    std::vector<std::uint64_t> limiterPeakIndices;
    std::size_t limiterDequeHead = 0;
    std::size_t limiterDequeTail = 0;
    std::vector<std::array<float, 2>> limiterDelay;
    std::size_t limiterDelayIndex = 0;
    std::uint64_t limiterSampleIndex = 0;
    float limiterGain = 1.0f;
    float limiterReleaseCoefficient = 0.0f;
    int limiterLookAheadSamples = 0;
    int kernelTransitionSamples = 0;
    double currentSampleRate = 44100.0;
    std::atomic<double> activeSampleRateForUI { 44100.0 };
    bool hasPreparedAtLeastOnce = false;
    int maximumBlockSize = 512;
    int activeChannels = 2;
    std::atomic<float> dspLoadPercent { 0.0f };
    float smoothedDspLoadPercent = 0.0f;
    int routingMode = 0;
    int routingTarget = 0;
    int routingFadePhase = 0;
    int routingFadeProgress = 0;

    friend class KernelWorker;
};

