#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "BuildTimestamp.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <complex>

namespace
{
constexpr auto stateMagic = "PKCONV_STATE_3";
constexpr auto legacyStateMagic = "PKCONV_STATE_1";
constexpr auto stateMagicV2 = "PKCONV_STATE_2";
constexpr std::int64_t maximumKernelFloatSamples = 12 * 1024 * 1024;
constexpr double minimumKernelRate = 1000.0;
constexpr double maximumKernelRate = 768000.0;
constexpr double nearSilentEnergyThreshold = 1.0e-8;
constexpr std::array<int, 9> staticBlockSizes { 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384 };
constexpr std::array<int, 5> nonUniformSectionStarts { 0, 512, 2048, 8192, 32768 };
constexpr std::array<int, 5> nonUniformSectionBlockSizes { 64, 256, 1024, 4096, 16384 };
constexpr int defaultStaticBlockChoice = 2;
constexpr int dynamicConvolutionHeadSize = 256;
constexpr double dynamicOutputCrossfadeSeconds = 0.010;
constexpr double limiterLookAheadSeconds = 0.005;
constexpr float limiterSoftThreshold = 0.85f;
constexpr double limiterReleaseSeconds = 0.05;
constexpr double dynamicControlSettleSeconds = 0.005;

// The last Non-Uniform section has enough time before its output is due to
// spread its partition products over several audio-sample quanta.
class SlicedTailConvolver
{
public:
    static constexpr int blockSize = 16384;
    static constexpr int fftSize = blockSize * 2;
    static constexpr int fftOrder = 15;
    static constexpr int chunks = 16;
    static constexpr int quantum = 64;
    static constexpr int schedulingLatency = (chunks + 1) * quantum;

    SlicedTailConvolver (int channelCount, const juce::AudioBuffer<float>& kernel)
        : channels (juce::jlimit (1, 2, channelCount)),
          partitionCount ((kernel.getNumSamples() + blockSize - 1) / blockSize),
          bins (fftSize / 2 + 1),
          fft (fftOrder),
          impulseSpectra (static_cast<size_t> (channels * partitionCount) * static_cast<size_t> (bins)),
          inputSpectra (static_cast<size_t> (channels * partitionCount) * static_cast<size_t> (bins)),
          fftInput (static_cast<size_t> (fftSize)), fftOutput (static_cast<size_t> (fftSize)),
          accumulator (static_cast<size_t> (channels) * static_cast<size_t> (bins)),
          inputBlock (static_cast<size_t> (channels * blockSize)),
          overlap (static_cast<size_t> (channels * blockSize)),
          outputBlock (static_cast<size_t> (channels * blockSize))
    {
        for (int channel = 0; channel < channels; ++channel)
            for (int partition = 0; partition < partitionCount; ++partition)
            {
                std::fill (fftInput.begin(), fftInput.end(), juce::dsp::Complex<float> {});
                const auto start = partition * blockSize;
                const auto count = juce::jmax (0, juce::jmin (blockSize, kernel.getNumSamples() - start));
                for (int sample = 0; sample < count; ++sample)
                    fftInput[static_cast<size_t> (sample)] = {
                        kernel.getSample (juce::jmin (channel, kernel.getNumChannels() - 1), start + sample), 0.0f };
                fft.perform (fftInput.data(), fftOutput.data(), false);
                auto* destination = impulseSpectra.data()
                    + (static_cast<size_t> (channel * partitionCount + partition) * static_cast<size_t> (bins));
                std::copy_n (fftOutput.data(), bins, destination);
            }
    }

    void reset() noexcept
    {
        std::fill (inputSpectra.begin(), inputSpectra.end(), juce::dsp::Complex<float> {});
        std::fill (inputBlock.begin(), inputBlock.end(), 0.0f);
        std::fill (overlap.begin(), overlap.end(), 0.0f);
        std::fill (outputBlock.begin(), outputBlock.end(), 0.0f);
        inputPosition = 0;
        historyWrite = partitionCount - 1;
        absoluteSample = 0;
        outputStart = std::numeric_limits<std::uint64_t>::max();
        pending = false;
        inverseDue = false;
        taskSample = 0;
        nextChunk = 0;
    }

    void process (juce::AudioBuffer<float>& buffer, int offset, int numSamples) noexcept
    {
        for (int sample = 0; sample < numSamples; ++sample, ++absoluteSample)
        {
            if (pending && absoluteSample == taskSample)
            {
                if (inverseDue)
                {
                    finishAccumulation();
                    pending = false;
                }
                else
                {
                    accumulateChunk (nextChunk++);
                    if (nextChunk == chunks)
                    {
                        inverseDue = true;
                        taskSample += quantum;
                    }
                    else
                        taskSample += quantum;
                }
            }

            for (int channel = 0; channel < channels; ++channel)
            {
                const auto value = buffer.getSample (channel, offset + sample);
                inputBlock[static_cast<size_t> (channel * blockSize + inputPosition)] = value;
                float output = 0.0f;
                if (outputStart != std::numeric_limits<std::uint64_t>::max()
                    && absoluteSample >= outputStart
                    && absoluteSample < outputStart + static_cast<std::uint64_t> (blockSize))
                    output = outputBlock[static_cast<size_t> (channel * blockSize
                        + static_cast<int> (absoluteSample - outputStart))];
                buffer.setSample (channel, offset + sample, output);
            }

            if (++inputPosition == blockSize)
            {
                inputPosition = 0;
                historyWrite = (historyWrite + 1) % partitionCount;
                for (int channel = 0; channel < channels; ++channel)
                {
                    std::fill (fftInput.begin(), fftInput.end(), juce::dsp::Complex<float> {});
                    for (int i = 0; i < blockSize; ++i)
                        fftInput[static_cast<size_t> (i)] = {
                            inputBlock[static_cast<size_t> (channel * blockSize + i)], 0.0f };
                    fft.perform (fftInput.data(), fftOutput.data(), false);
                    auto* destination = inputSpectra.data()
                        + (static_cast<size_t> (channel * partitionCount + historyWrite) * static_cast<size_t> (bins));
                    std::copy_n (fftOutput.data(), bins, destination);
                }
                std::fill (accumulator.begin(), accumulator.end(), juce::dsp::Complex<float> {});
                pending = true;
                inverseDue = false;
                nextChunk = 0;
                taskSample = absoluteSample + 1 + quantum;
            }
        }
    }

    int getSchedulingLatency() const noexcept { return schedulingLatency; }

private:
    void accumulateChunk (int chunk) noexcept
    {
        const auto base = partitionCount / chunks;
        const auto extra = partitionCount % chunks;
        const auto first = chunk * base + juce::jmin (chunk, extra);
        const auto count = base + (chunk < extra ? 1 : 0);
        for (int partition = first; partition < first + count; ++partition)
            for (int channel = 0; channel < channels; ++channel)
            {
                auto historyIndex = historyWrite - partition;
                if (historyIndex < 0)
                    historyIndex += partitionCount;
                const auto* x = inputSpectra.data()
                    + (static_cast<size_t> (channel * partitionCount + historyIndex) * static_cast<size_t> (bins));
                const auto* h = impulseSpectra.data()
                    + (static_cast<size_t> (channel * partitionCount + partition) * static_cast<size_t> (bins));
                auto* sum = accumulator.data() + static_cast<size_t> (channel) * static_cast<size_t> (bins);
                for (int bin = 0; bin < bins; ++bin)
                    sum[bin] += x[bin] * h[bin];
            }
    }

    void finishAccumulation() noexcept
    {
        for (int channel = 0; channel < channels; ++channel)
        {
            std::fill (fftInput.begin(), fftInput.end(), juce::dsp::Complex<float> {});
            const auto* sum = accumulator.data() + static_cast<size_t> (channel) * static_cast<size_t> (bins);
            std::copy_n (sum, bins, fftInput.begin());
            for (int bin = 1; bin < fftSize / 2; ++bin)
                fftInput[static_cast<size_t> (fftSize - bin)] =
                    std::conj (sum[bin]);
            fft.perform (fftInput.data(), fftOutput.data(), true);
            auto* output = outputBlock.data() + static_cast<size_t> (channel * blockSize);
            auto* savedOverlap = overlap.data() + static_cast<size_t> (channel * blockSize);
            for (int sample = 0; sample < blockSize; ++sample)
            {
                output[sample] = fftOutput[static_cast<size_t> (sample)].real() + savedOverlap[sample];
                savedOverlap[sample] = fftOutput[static_cast<size_t> (blockSize + sample)].real();
            }
        }
        outputStart = absoluteSample;
    }

    int channels = 0;
    int partitionCount = 0;
    int bins = 0;
    juce::dsp::FFT fft;
    std::vector<juce::dsp::Complex<float>> impulseSpectra, inputSpectra;
    std::vector<juce::dsp::Complex<float>> fftInput, fftOutput, accumulator;
    std::vector<float> inputBlock, overlap, outputBlock;
    int inputPosition = 0;
    int historyWrite = 0;
    std::uint64_t absoluteSample = 0;
    std::uint64_t outputStart = std::numeric_limits<std::uint64_t>::max();
    bool pending = false, inverseDue = false;
    int nextChunk = 0;
    std::uint64_t taskSample = 0;
};

class SlicedUniformConvolver
{
public:
    static constexpr int chunkCount = 16;

    SlicedUniformConvolver (int channelCount, int size, const juce::AudioBuffer<float>& kernel,
                            const std::function<bool()>& shouldCancel = {})
        : channels (juce::jlimit (1, 2, channelCount)), blockSize (size), fftSize (size * 2),
          partitionCount ((kernel.getNumSamples() + size - 1) / size),
          olderPartitionCount (juce::jmax (0, partitionCount - 1)),
          activeChunks (juce::jmin (chunkCount,
              juce::jmin (olderPartitionCount, juce::jmax (1, size / 64)))),
          bins (fftSize / 2 + 1), fftOrder (juce::roundToInt (std::log2 (fftSize))), fft (fftOrder),
          impulseSpectra (static_cast<size_t> (channels * partitionCount) * static_cast<size_t> (bins)),
          inputSpectra (static_cast<size_t> (channels * partitionCount) * static_cast<size_t> (bins)),
          fftInput (static_cast<size_t> (fftSize)), fftOutput (static_cast<size_t> (fftSize)),
          accumulator (static_cast<size_t> (channels) * static_cast<size_t> (bins)),
          inputBlock (static_cast<size_t> (channels * blockSize)),
          overlap (static_cast<size_t> (channels * blockSize)),
          outputBlock (static_cast<size_t> (channels * blockSize))
    {
        for (int channel = 0; channel < channels; ++channel)
            for (int partition = 0; partition < partitionCount; ++partition)
            {
                if (shouldCancel && shouldCancel())
                {
                    cancelled = true;
                    return;
                }
                std::fill (fftInput.begin(), fftInput.end(), juce::dsp::Complex<float> {});
                const auto start = partition * blockSize;
                const auto count = juce::jmax (0, juce::jmin (blockSize, kernel.getNumSamples() - start));
                const auto sourceChannel = juce::jmin (channel, kernel.getNumChannels() - 1);
                for (int sample = 0; sample < count; ++sample)
                    fftInput[static_cast<size_t> (sample)] = { kernel.getSample (sourceChannel, start + sample), 0.0f };
                fft.perform (fftInput.data(), fftOutput.data(), false);
                auto* destination = impulseSpectra.data()
                    + static_cast<size_t> (channel * partitionCount + partition) * static_cast<size_t> (bins);
                std::copy_n (fftOutput.data(), bins, destination);
            }
    }

    bool wasCancelled() const noexcept { return cancelled; }

    void process (juce::AudioBuffer<float>& buffer, int offset, int numSamples) noexcept
    {
        for (int sample = 0; sample < numSamples; ++sample, ++absoluteSample)
        {
            if (nextChunk < activeChunks)
            {
                const auto chunkOffset = static_cast<std::uint64_t> (
                    static_cast<std::int64_t> (nextChunk) * blockSize / activeChunks);
                if (absoluteSample == blockStart + chunkOffset)
                    accumulateChunk (nextChunk++);
            }

            for (int channel = 0; channel < channels; ++channel)
            {
                const auto value = buffer.getSample (channel, offset + sample);
                inputBlock[static_cast<size_t> (channel * blockSize + inputPosition)] = value;
                float output = 0.0f;
                if (absoluteSample >= outputStart
                    && absoluteSample < outputStart + static_cast<std::uint64_t> (blockSize))
                    output = outputBlock[static_cast<size_t> (channel * blockSize
                        + static_cast<int> (absoluteSample - outputStart))];
                buffer.setSample (channel, offset + sample, output);
            }

            if (++inputPosition == blockSize)
            {
                inputPosition = 0;
                historyWrite = (historyWrite + 1) % partitionCount;
                for (int channel = 0; channel < channels; ++channel)
                {
                    std::fill (fftInput.begin(), fftInput.end(), juce::dsp::Complex<float> {});
                    for (int i = 0; i < blockSize; ++i)
                        fftInput[static_cast<size_t> (i)] = {
                            inputBlock[static_cast<size_t> (channel * blockSize + i)], 0.0f };
                    fft.perform (fftInput.data(), fftOutput.data(), false);
                    auto* history = inputSpectra.data()
                        + static_cast<size_t> (channel * partitionCount + historyWrite) * static_cast<size_t> (bins);
                    std::copy_n (fftOutput.data(), bins, history);
                    auto* sum = accumulator.data() + static_cast<size_t> (channel) * static_cast<size_t> (bins);
                    const auto* firstPartition = impulseSpectra.data()
                        + static_cast<size_t> (channel * partitionCount) * static_cast<size_t> (bins);
                    for (int bin = 0; bin < bins; ++bin)
                        sum[bin] += history[bin] * firstPartition[bin];
                }
                finishBlock();
                std::fill (accumulator.begin(), accumulator.end(), juce::dsp::Complex<float> {});
                blockStart = absoluteSample + 1;
                nextChunk = 0;
            }
        }
    }

private:
    void accumulateChunk (int chunk) noexcept
    {
        const auto base = olderPartitionCount / activeChunks;
        const auto extra = olderPartitionCount % activeChunks;
        const auto firstPartition = 1 + chunk * base + juce::jmin (chunk, extra);
        const auto count = base + (chunk < extra ? 1 : 0);
        for (int partition = firstPartition; partition < firstPartition + count; ++partition)
            for (int channel = 0; channel < channels; ++channel)
            {
                auto historyIndex = historyWrite - (partition - 1);
                if (historyIndex < 0)
                    historyIndex += partitionCount;
                const auto* history = inputSpectra.data()
                    + static_cast<size_t> (channel * partitionCount + historyIndex) * static_cast<size_t> (bins);
                const auto* impulse = impulseSpectra.data()
                    + static_cast<size_t> (channel * partitionCount + partition) * static_cast<size_t> (bins);
                auto* sum = accumulator.data() + static_cast<size_t> (channel) * static_cast<size_t> (bins);
                for (int bin = 0; bin < bins; ++bin)
                    sum[bin] += history[bin] * impulse[bin];
            }
    }

    void finishBlock() noexcept
    {
        for (int channel = 0; channel < channels; ++channel)
        {
            std::fill (fftInput.begin(), fftInput.end(), juce::dsp::Complex<float> {});
            const auto* sum = accumulator.data() + static_cast<size_t> (channel) * static_cast<size_t> (bins);
            std::copy_n (sum, bins, fftInput.begin());
            for (int bin = 1; bin < fftSize / 2; ++bin)
                fftInput[static_cast<size_t> (fftSize - bin)] = std::conj (sum[bin]);
            fft.perform (fftInput.data(), fftOutput.data(), true);
            auto* output = outputBlock.data() + static_cast<size_t> (channel * blockSize);
            auto* savedOverlap = overlap.data() + static_cast<size_t> (channel * blockSize);
            for (int sample = 0; sample < blockSize; ++sample)
            {
                output[sample] = fftOutput[static_cast<size_t> (sample)].real() + savedOverlap[sample];
                savedOverlap[sample] = fftOutput[static_cast<size_t> (blockSize + sample)].real();
            }
        }
        outputStart = absoluteSample + 1;
    }

    int channels = 0;
    int blockSize = 0;
    int fftSize = 0;
    int partitionCount = 0;
    int olderPartitionCount = 0;
    int activeChunks = 0;
    int bins = 0;
    int fftOrder = 0;
    juce::dsp::FFT fft;
    std::vector<juce::dsp::Complex<float>> impulseSpectra, inputSpectra;
    std::vector<juce::dsp::Complex<float>> fftInput, fftOutput, accumulator;
    std::vector<float> inputBlock, overlap, outputBlock;
    int inputPosition = 0;
    int historyWrite = 0;
    int nextChunk = 0;
    std::uint64_t absoluteSample = 0;
    std::uint64_t blockStart = 0;
    std::uint64_t outputStart = std::numeric_limits<std::uint64_t>::max();
    bool cancelled = false;
};

int staticBlockSizeFromChoice (float choice) noexcept
{
    const auto index = juce::jlimit (0, static_cast<int> (staticBlockSizes.size()) - 1,
                                     juce::roundToInt (choice));
    return staticBlockSizes[static_cast<size_t> (index)];
}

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

juce::AudioBuffer<float> pitchShiftKernel (const juce::AudioBuffer<float>& source,
                                           int semitones, double sampleRate)
{
    if (source.getNumSamples() <= 1 || semitones == 0)
        return source;

    const auto ratio = std::pow (2.0, static_cast<double> (semitones) / 12.0);
    auto shortened = resampleKernel (source, sampleRate, sampleRate / ratio);
    // A 512 point phase-vocoder frame with approximately 31% overlap keeps normalized
    // reconstruction coverage while bounding long-kernel edit latency.
    constexpr int fftSize = 512;
    constexpr int synthesisHop = fftSize * 11 / 16;
    constexpr int bins = fftSize / 2 + 1;
    const auto analysisHop = juce::jmax (1, juce::roundToInt (
        static_cast<double> (synthesisHop) / ratio));
    const auto order = juce::roundToInt (std::log2 (fftSize));
    juce::dsp::FFT fft (order);
    juce::AudioBuffer<float> output (source.getNumChannels(), source.getNumSamples());
    output.clear();
    std::vector<float> weight (static_cast<size_t> (output.getNumSamples()), 0.0f);
    std::vector<float> window (static_cast<size_t> (fftSize));
    for (int sample = 0; sample < fftSize; ++sample)
        window[static_cast<size_t> (sample)] = static_cast<float> (0.5 - 0.5 * std::cos (
            juce::MathConstants<double>::twoPi * static_cast<double> (sample)
                / static_cast<double> (fftSize)));
    std::vector<juce::dsp::Complex<float>> time (static_cast<size_t> (fftSize));
    std::vector<juce::dsp::Complex<float>> spectrum (static_cast<size_t> (fftSize));
    std::vector<double> previousPhase (static_cast<size_t> (bins));
    std::vector<double> phaseSum (static_cast<size_t> (bins));
    const auto frameCount = juce::jmax (1,
        (shortened.getNumSamples() + analysisHop - 1) / analysisHop + 1);
    std::vector<bool> transientFrame (static_cast<size_t> (frameCount), false);
    const auto transientRms = [&] (int centre)
    {
        const auto first = juce::jlimit (0, shortened.getNumSamples(), centre - 64);
        const auto last = juce::jlimit (first, shortened.getNumSamples(), centre + 64);
        if (last <= first)
            return 0.0;
        double energy = 0.0;
        int count = 0;
        for (int channel = 0; channel < shortened.getNumChannels(); ++channel)
            for (int sample = first; sample < last; ++sample)
            {
                const auto value = static_cast<double> (shortened.getSample (channel, sample));
                energy += value * value;
                ++count;
            }
        return count > 0 ? std::sqrt (energy / count) : 0.0;
    };
    auto previousRms = transientRms (0);
    for (int frame = 1; frame < frameCount; ++frame)
    {
        const auto currentRms = transientRms (frame * analysisHop);
        transientFrame[static_cast<size_t> (frame)] = currentRms > 1.0e-4
            && currentRms > previousRms * 2.5;
        previousRms = currentRms;
    }

    for (int channel = 0; channel < source.getNumChannels(); ++channel)
    {
        std::fill (previousPhase.begin(), previousPhase.end(), 0.0);
        std::fill (phaseSum.begin(), phaseSum.end(), 0.0);
        auto phaseReady = false;
        for (int frame = 0; frame < frameCount; ++frame)
        {
            const auto inputStart = frame * analysisHop - fftSize / 2;
            std::fill (time.begin(), time.end(), juce::dsp::Complex<float> {});
            for (int i = 0; i < fftSize; ++i)
            {
                const auto sourceIndex = inputStart + i;
                if (sourceIndex < 0 || sourceIndex >= shortened.getNumSamples())
                    continue;
                time[static_cast<size_t> (i)] = { static_cast<float> (
                    shortened.getSample (channel, sourceIndex)
                        * window[static_cast<size_t> (i)]), 0.0f };
            }
            fft.perform (time.data(), spectrum.data(), false);
            const auto outputStart = frame * synthesisHop
                - fftSize / 2;
            for (int bin = 0; bin < bins; ++bin)
            {
                const auto value = spectrum[static_cast<size_t> (bin)];
                const auto magnitude = std::abs (value);
                const auto phase = std::arg (value);
                const auto expected = juce::MathConstants<double>::twoPi
                    * static_cast<double> (bin * analysisHop) / static_cast<double> (fftSize);
                if (! phaseReady || transientFrame[static_cast<size_t> (frame)])
                    phaseSum[static_cast<size_t> (bin)] = phase;
                else
                {
                    auto delta = phase - previousPhase[static_cast<size_t> (bin)] - expected;
                    delta -= juce::MathConstants<double>::twoPi * std::floor (
                        (delta + juce::MathConstants<double>::pi)
                        / juce::MathConstants<double>::twoPi);
                    const auto trueFrequency = expected + delta;
                    phaseSum[static_cast<size_t> (bin)] += trueFrequency * synthesisHop / analysisHop;
                }
                previousPhase[static_cast<size_t> (bin)] = phase;
                spectrum[static_cast<size_t> (bin)] = std::polar (
                    magnitude, static_cast<float> (phaseSum[static_cast<size_t> (bin)]));
            }
            phaseReady = true;
            spectrum[0] = { spectrum[0].real(), 0.0f };
            spectrum[static_cast<size_t> (fftSize / 2)] = {
                spectrum[static_cast<size_t> (fftSize / 2)].real(), 0.0f };
            for (int bin = 1; bin < fftSize / 2; ++bin)
                spectrum[static_cast<size_t> (fftSize - bin)] =
                    std::conj (spectrum[static_cast<size_t> (bin)]);
            fft.perform (spectrum.data(), time.data(), true);
            for (int i = 0; i < fftSize; ++i)
            {
                const auto destination = outputStart + i;
                if (destination < 0 || destination >= output.getNumSamples())
                    continue;
                output.addSample (channel, destination,
                    time[static_cast<size_t> (i)].real() * window[static_cast<size_t> (i)]);
                if (channel == 0)
                    weight[static_cast<size_t> (destination)] += window[static_cast<size_t> (i)]
                        * window[static_cast<size_t> (i)];
            }
        }
    }
    for (int sample = 0; sample < output.getNumSamples(); ++sample)
    {
        const auto normalizer = weight[static_cast<size_t> (sample)];
        if (normalizer > 1.0e-4f)
            for (int channel = 0; channel < output.getNumChannels(); ++channel)
                output.setSample (channel, sample, output.getSample (channel, sample) / normalizer);
    }
    const auto sourceEnergy = maxChannelEnergy (source);
    const auto shiftedEnergy = maxChannelEnergy (output);
    if (sourceEnergy > nearSilentEnergyThreshold && shiftedEnergy > nearSilentEnergyThreshold)
        output.applyGain (static_cast<float> (std::sqrt (sourceEnergy / shiftedEnergy)));
    return output;
}

struct PeakingBiquadCoefficients
{
    double b0 = 1.0, b1 = 0.0, b2 = 0.0;
    double a1 = 0.0, a2 = 0.0;
};

PeakingBiquadCoefficients makePeakingBiquad (double frequency, double gainDb,
                                             double sampleRate)
{
    const auto validRate = juce::jmax (1.0, sampleRate);
    const auto centre = juce::jlimit (50.0, juce::jmax (50.0,
        juce::jmin (12800.0, validRate * 0.49)), frequency);
    const auto q = 1.5 * std::pow (1.0 / 6.0, std::abs (gainDb) / 30.0);
    const auto amplitude = std::pow (10.0, gainDb / 40.0);
    const auto omega = juce::MathConstants<double>::twoPi * centre / validRate;
    const auto alpha = std::sin (omega) / (2.0 * q);
    const auto cosine = std::cos (omega);
    const auto a0 = 1.0 + alpha / amplitude;
    return { (1.0 + alpha * amplitude) / a0,
             (-2.0 * cosine) / a0,
             (1.0 - alpha * amplitude) / a0,
             (-2.0 * cosine) / a0,
             (1.0 - alpha / amplitude) / a0 };
}

juce::AudioBuffer<float> makePostPitchKernel (const juce::AudioBuffer<float>& pitched,
                                               double sampleRate, float bandFrequency,
                                               float bandGainDb, float decay)
{
    auto result = pitched;
    if (std::abs (bandGainDb) > 1.0e-5f && result.getNumSamples() > 0)
    {
        const auto coefficients = makePeakingBiquad (bandFrequency, bandGainDb, sampleRate);
        for (int channel = 0; channel < result.getNumChannels(); ++channel)
        {
            double x1 = 0.0, x2 = 0.0, y1 = 0.0, y2 = 0.0;
            for (int sample = 0; sample < result.getNumSamples(); ++sample)
            {
                const auto x = static_cast<double> (result.getSample (channel, sample));
                const auto y = coefficients.b0 * x + coefficients.b1 * x1
                    + coefficients.b2 * x2 - coefficients.a1 * y1 - coefficients.a2 * y2;
                result.setSample (channel, sample, std::isfinite (y) ? static_cast<float> (y) : 0.0f);
                x2 = x1; x1 = x; y2 = y1; y1 = y;
            }
        }
    }
    if (decay < 0.999999f && result.getNumSamples() > 1)
    {
        for (int sample = 0; sample < result.getNumSamples(); ++sample)
        {
            const auto gain = PkConvAudioProcessor::decayEnvelopeGain (
                decay, result.getNumSamples(), sampleRate, sample);
            for (int channel = 0; channel < result.getNumChannels(); ++channel)
                result.setSample (channel, sample, result.getSample (channel, sample)
                    * gain);
        }
    }
    return result;
}

juce::AudioBuffer<float> makeProcessedKernel (const juce::AudioBuffer<float>& source,
                                               double sampleRate, int pitch,
                                               float bandFrequency, float bandGainDb,
                                               float decay)
{
    return makePostPitchKernel (pitchShiftKernel (source, pitch, sampleRate),
                                sampleRate, bandFrequency, bandGainDb, decay);
}

juce::AudioBuffer<float> makeDynamicKernel (const juce::AudioBuffer<float>& source,
                                             int start, int windowFrames)
{
    if (source.getNumSamples() <= 0)
        return {};
    const auto length = juce::jmax (1, windowFrames);
    const auto first = source.getNumSamples() >= length
        ? juce::jlimit (0, source.getNumSamples() - length, start) : 0;
    juce::AudioBuffer<float> slice (source.getNumChannels(), length);
    slice.clear();
    for (int channel = 0; channel < source.getNumChannels(); ++channel)
        slice.copyFrom (channel, 0, source, channel, first,
                        juce::jmin (length, source.getNumSamples() - first));
    return slice;
}

std::shared_ptr<const PkConvAudioProcessor::WaveformData> makeWaveform (
    const juce::AudioBuffer<float>& buffer, float displayGain = 1.0f)
{
    if (buffer.getNumSamples() <= 0)
        return {};

    auto result = std::make_shared<PkConvAudioProcessor::WaveformData>();

    // The editor cannot resolve millions of individual points. Preserve the
    // full duration and transients while storing two extrema per time bucket.
    constexpr size_t maximumBuckets = 32768;
    constexpr size_t fullResolutionLimit = maximumBuckets * 2;
    const auto sourceFrames = static_cast<size_t> (buffer.getNumSamples());
    const auto bucketCount = sourceFrames <= fullResolutionLimit
        ? sourceFrames : maximumBuckets;
    result->sourceSampleCount = buffer.getNumSamples();

    for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
    {
        auto& wave = result->channels[static_cast<size_t> (channel)].samples;
        const auto* samples = buffer.getReadPointer (channel);
        if (sourceFrames <= fullResolutionLimit)
        {
            wave.assign (samples, samples + buffer.getNumSamples());
            if (std::abs (displayGain - 1.0f) > 1.0e-6f)
                for (auto& value : wave)
                    value *= displayGain;
            continue;
        }
        wave.reserve (bucketCount * 2);
        for (size_t bucket = 0; bucket < bucketCount; ++bucket)
        {
            const auto begin = bucket * sourceFrames / bucketCount;
            const auto end = juce::jmax (begin + 1, (bucket + 1) * sourceFrames / bucketCount);
            auto minimum = samples[begin];
            auto maximum = minimum;
            for (auto sample = begin + 1; sample < end; ++sample)
            {
                minimum = juce::jmin (minimum, samples[sample]);
                maximum = juce::jmax (maximum, samples[sample]);
            }
            wave.push_back (maximum * displayGain);
            wave.push_back (minimum * displayGain);
        }
    }

    return result;
}

float maxAbsoluteSample (const juce::AudioBuffer<float>& buffer) noexcept
{
    auto peak = 0.0f;
    for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
        for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
            peak = juce::jmax (peak, std::abs (buffer.getSample (channel, sample)));
    return peak;
}

std::shared_ptr<const juce::AudioBuffer<float>> makeProcessedPreview (
    const juce::AudioBuffer<float>& processed)
{
    if (processed.getNumSamples() <= 0 || processed.getNumChannels() <= 0)
        return {};
    return std::make_shared<const juce::AudioBuffer<float>> (processed);
}

}

juce::NormalisableRange<float> PkConvAudioProcessor::bandFrequencyRange()
{
    return { 50.0f, 12800.0f,
        [] (float start, float end, float proportion)
        {
            return start * std::pow (end / start, juce::jlimit (0.0f, 1.0f, proportion));
        },
        [] (float start, float end, float value)
        {
            return std::log (juce::jlimit (start, end, value) / start) / std::log (end / start);
        },
        [] (float start, float end, float value)
        {
            return juce::jlimit (start, end, std::round (value * 100.0f) / 100.0f);
        } };
}

namespace
{
juce::NormalisableRange<float> logarithmicCompRatioRange()
{
    return { 1.0f, 100.0f,
        [] (float start, float end, float proportion)
        {
            return start * std::pow (end / start, juce::jlimit (0.0f, 1.0f, proportion));
        },
        [] (float start, float end, float value)
        {
            return std::log (juce::jlimit (start, end, value) / start) / std::log (end / start);
        },
        [] (float start, float end, float value)
        {
            return juce::jlimit (start, end, std::round (value * 100.0f) / 100.0f);
        } };
}
}

float PkConvAudioProcessor::effectiveBandFrequency (float centreFrequency,
                                                     double sampleRate) noexcept
{
    const auto validRate = juce::jmax (1.0, sampleRate);
    return static_cast<float> (juce::jlimit (50.0,
        juce::jmax (50.0, juce::jmin (12800.0, validRate * 0.49)),
        static_cast<double> (centreFrequency)));
}

float PkConvAudioProcessor::bandEqQ (float gainDb) noexcept
{
    return static_cast<float> (1.5 * std::pow (1.0 / 6.0,
        std::abs (static_cast<double> (gainDb)) / 30.0));
}

float PkConvAudioProcessor::bandEqResponseDb (float frequency, float centreFrequency,
                                               float gainDb, double sampleRate) noexcept
{
    if (std::abs (gainDb) < 1.0e-6f)
        return 0.0f;
    const auto validRate = juce::jmax (1.0, sampleRate);
    const auto boundedFrequency = juce::jlimit (1.0, validRate * 0.499999,
        static_cast<double> (frequency));
    const auto coefficients = makePeakingBiquad (centreFrequency, gainDb, validRate);
    const auto phase = juce::MathConstants<double>::twoPi * boundedFrequency / validRate;
    const auto z1 = std::polar (1.0, -phase);
    const auto z2 = z1 * z1;
    const auto numerator = coefficients.b0 + coefficients.b1 * z1 + coefficients.b2 * z2;
    const auto denominator = 1.0 + coefficients.a1 * z1 + coefficients.a2 * z2;
    const auto magnitude = std::abs (numerator / denominator);
    return static_cast<float> (20.0 * std::log10 (juce::jmax (1.0e-12, magnitude)));
}

float PkConvAudioProcessor::decayEnvelopeGain (float decay, int kernelSamples,
                                                double sampleRate, int sampleIndex) noexcept
{
    decay = juce::jlimit (0.0f, 1.0f, decay);
    if (decay >= 0.999999f || kernelSamples <= 1)
        return 1.0f;
    const auto last = kernelSamples - 1;
    const auto q = juce::jlimit (1.0e-6, 0.5,
        (juce::jmax (1.0, sampleRate) * 0.001) / static_cast<double> (last));
    const auto maxPower = std::log (0.01) / std::log (1.0 - q);
    const auto power = std::pow (maxPower, std::abs (2.0 * static_cast<double> (decay) - 1.0));
    const auto u = static_cast<double> (juce::jlimit (0, last, sampleIndex)) / static_cast<double> (last);
    const auto gain = decay <= 0.5f ? std::pow (1.0 - u, power) : 1.0 - std::pow (u, power);
    return static_cast<float> (juce::jmax (0.0, gain));
}

struct PkConvAudioProcessor::InstallPayload
{
    juce::AudioBuffer<float> samples;
    std::shared_ptr<const juce::AudioBuffer<float>> auditionSamples;
    KernelDisplayData decodedFileDisplay;
    std::unique_ptr<juce::dsp::Convolution> engine;
    std::unique_ptr<SlicedUniformConvolver> slicedUniformEngine;
    std::array<std::unique_ptr<juce::dsp::Convolution>, 5> sectionEngines;
    std::unique_ptr<SlicedTailConvolver> slicedTailEngine;
    std::array<juce::AudioBuffer<float>, 5> sectionBuffers;
    juce::AudioBuffer<float> sectionSum;
    std::array<std::vector<std::array<float, 2>>, 5> sectionDelayBuffers;
    std::array<size_t, 5> sectionDelayIndices {};
    std::array<int, 5> sectionDelaySamples {};
    int sectionCount = 0;
    int stage = 0;
    juce::String filename;
    double sampleRate = 0.0;
    double maxChannelEnergy = 0.0;
    float previewBasePeak = 0.0f;
    float auditionGain = 1.0f;
    int processedPitch = 0;
    float processedBandFrequency = 1000.0f;
    float processedBandGain = 0.0f;
    float processedDecay = 1.0f;
    bool hasDecodedFileDisplay = false;
    bool restoreAuditionHome = false;
    bool preserveAuditionTransport = false;
    bool clear = false;
    bool dynamic = false;
    std::uint64_t historyEndSample = 0;
    std::uint64_t requestVersion = 0;
    juce::String fullPath;
    bool restorePath = false;
    bool retainPathOnClear = false;
    bool preservePath = false;
    bool warmedFromHistory = false;
    bool shapingEdit = false;
    bool directStaticBlockSwitch = false;
    bool nonUniformStatic = false;
    bool dynamicKeepTails = false;
    int staticBlockSize = 0;
    int staticLatencySamples = 0;
    int dynamicStartSample = 0;
    int dynamicKernelFrames = 0;
    int dynamicFadeFrames = 0;
};

struct PkConvAudioProcessor::LoadRequest
{
    enum class Kind { file, buffer, clear };
    Kind kind = Kind::clear;
    int stage = 0;
    std::uint64_t requestVersion = 0;
    juce::File file;
    bool restorePath = false;
    KernelSnapshot snapshot;
};

struct PkConvAudioProcessor::InputHistory
{
    struct Frame
    {
        std::atomic<std::uint64_t> sequence { 0 };
        std::atomic<float> left { 0.0f }, right { 0.0f };
    };

    explicit InputHistory (std::size_t capacityIn) : capacity (capacityIn), frames (new Frame[capacityIn]) {}
    std::size_t capacity = 0;
    std::unique_ptr<Frame[]> frames;

    void write (std::uint64_t index, float leftSample, float rightSample) noexcept
    {
        auto& frame = frames[static_cast<std::size_t> (index % capacity)];
        frame.sequence.store (0, std::memory_order_relaxed);
        frame.left.store (leftSample, std::memory_order_relaxed);
        frame.right.store (rightSample, std::memory_order_relaxed);
        frame.sequence.store (index + 1, std::memory_order_release);
    }

    bool read (std::uint64_t index, float& leftSample, float& rightSample) const noexcept
    {
        const auto& frame = frames[static_cast<std::size_t> (index % capacity)];
        if (frame.sequence.load (std::memory_order_acquire) != index + 1)
            return false;
        leftSample = frame.left.load (std::memory_order_relaxed);
        rightSample = frame.right.load (std::memory_order_relaxed);
        return frame.sequence.load (std::memory_order_acquire) == index + 1;
    }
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
        const auto stage = static_cast<size_t> (request->stage);
        {
            const std::lock_guard<std::mutex> snapshotLock (owner.snapshotMutex);
            request->requestVersion = owner.kernelRequestVersions[stage].fetch_add (
                1, std::memory_order_acq_rel) + 1;
        }
        {
            const std::lock_guard<std::mutex> lock (mutex);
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
    struct DynamicState
    {
        int mode = -1, movement = -1, window = -1, speedHundredths = 0, pitch = 0;
        int staticBlockSize = -1, staticProcessingMode = -1;
        int lastStart = -1;
        int lastPreparedWindow = -1, lastPreparedPitch = 0;
        std::uint64_t modeStartClock = 0, nextSnapshotClock = 0;
        double cursorSample = 0.0;
        std::uint64_t kernelVersion = 0;
        std::uint32_t randomState = 0;
        std::chrono::steady_clock::time_point controlSettleTime {};
        juce::AudioBuffer<float> pitchedKernel;
        juce::AudioBuffer<float> processedKernel;
        bool processedPresentationPending = false;
        std::uint64_t pitchedKernelVersion = 0;
        int pitchedKernelPitch = std::numeric_limits<int>::min();
        double pitchedKernelRate = 0.0;
        float decay = 1.0f, bandFrequency = 1000.0f, bandGain = 0.0f;
        float overlap = 25.0f, scatter = 0.0f;
        bool keepTails = false;
    };

    void drainRetired()
    {
        for (auto& retired : owner.retiredPayloads)
            delete retired.exchange (nullptr, std::memory_order_acq_rel);
        for (auto& retired : owner.retiredAuditionPreviews)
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
        if (! PkConvAudioProcessor::isSupportedKernelFileExtension (file))
        {
            error = "Choose a WAV, AIFF, MP3, M4A or MP4 audio kernel.";
            return false;
        }
        if (! file.exists())
        {
            error = "The kernel file could not be found.";
            return false;
        }
        if (! file.existsAsFile())
        {
            error = "The kernel path is not a readable file.";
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
            if (file.getFileExtension().equalsIgnoreCase (".mp4")
                && (reader == nullptr || reader->numChannels < 1))
                error = "The MP4 file has no readable audio track or uses an unsupported audio codec. "
                        "The previous kernel was kept.";
            else
                error = "The selected file is not a supported mono/stereo audio kernel. "
                        "The previous kernel was kept.";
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
        if (message.isEmpty()) owner.lastLoadError.clear();
        else if (owner.lastLoadError.isEmpty()) owner.lastLoadError = message;
        else if (! owner.lastLoadError.contains (message)) owner.lastLoadError += "\n" + message;
    }

    float parameter (int stage, const juce::String& control) const
    {
        const auto* value = owner.parameters.getRawParameterValue (
            PkConvAudioProcessor::dynamicParameterId (stage, control));
        return value != nullptr ? value->load (std::memory_order_relaxed) : 0.0f;
    }

    void updateProcessedKernelCache (DynamicState& state,
                                     const PkConvAudioProcessor::KernelSnapshot& source,
                                     double hostRate, std::uint64_t sourceVersion, int pitch,
                                     float bandFrequency, float bandGain, float decay)
    {
        if (state.pitchedKernelVersion != sourceVersion || state.pitchedKernelPitch != pitch
            || std::abs (state.pitchedKernelRate - hostRate) > 0.01
            || state.pitchedKernel.getNumSamples() != source.samples.getNumSamples())
        {
            state.pitchedKernel = pitchShiftKernel (source.samples, pitch, hostRate);
            state.pitchedKernelVersion = sourceVersion;
            state.pitchedKernelPitch = pitch;
            state.pitchedKernelRate = hostRate;
        }
        state.processedKernel = makePostPitchKernel (state.pitchedKernel, hostRate,
            bandFrequency, bandGain, decay);
    }

    std::uint32_t nextRandom (DynamicState& state)
    {
        auto value = state.randomState;
        value ^= value << 13;
        value ^= value >> 17;
        value ^= value << 5;
        state.randomState = value == 0 ? 0x6d2b79f5u : value;
        return state.randomState;
    }

    int uniformRandomStart (DynamicState& state, int maximumStart)
    {
        const auto bound = static_cast<std::uint32_t> (maximumStart + 1);
        if (bound <= 1)
            return 0;
        const auto threshold = static_cast<std::uint32_t> (-bound) % bound;
        auto value = nextRandom (state);
        for (int attempt = 0; attempt < 8 && value < threshold; ++attempt)
            value = nextRandom (state);
        return static_cast<int> (value % bound);
    }

    bool warmEngine (juce::dsp::Convolution& engine, int stage, int kernelFrames,
                     std::uint64_t& historyEnd)
    {
        const auto index = static_cast<size_t> (stage);
        historyEnd = owner.historyWriteClocks[index].load (std::memory_order_acquire);
        const auto capacity = owner.inputHistory[index]->capacity;
        const auto frames = static_cast<std::uint64_t> (juce::jmax (0, kernelFrames));
        if (frames > capacity)
            return false;
        const auto first = historyEnd > frames ? historyEnd - frames : 0;
        juce::AudioBuffer<float> scratch (owner.activeChannels, owner.maximumBlockSize);
        auto cursor = first;
        while (cursor < historyEnd)
        {
            const auto count = static_cast<int> (juce::jmin<std::uint64_t> (
                static_cast<std::uint64_t> (owner.maximumBlockSize), historyEnd - cursor));
            for (int sample = 0; sample < count; ++sample)
            {
                float left = 0.0f, right = 0.0f;
                if (! owner.inputHistory[index]->read (cursor + static_cast<std::uint64_t> (sample), left, right))
                    return false;
                scratch.setSample (0, sample, left);
                if (owner.activeChannels > 1)
                    scratch.setSample (1, sample, right);
            }
            auto block = juce::dsp::AudioBlock<float> (scratch)
                .getSubBlock (0, static_cast<std::size_t> (count))
                .getSubsetChannelBlock (0, static_cast<std::size_t> (owner.activeChannels));
            const juce::dsp::ProcessContextReplacing<float> context (block);
            engine.process (context);
            cursor += static_cast<std::uint64_t> (count);
        }
        return true;
    }

    bool prepareStaticEngines (InstallPayload& payload, double sampleRate, bool nonUniform,
                               const std::function<bool()>& shouldCancel = {})
    {
        payload.nonUniformStatic = nonUniform;
        payload.staticLatencySamples = nonUniform ? 0 : payload.staticBlockSize;
        if (! nonUniform)
        {
            if (payload.staticBlockSize >= 512)
            {
                payload.slicedUniformEngine = std::make_unique<SlicedUniformConvolver> (
                    owner.activeChannels, payload.staticBlockSize, payload.samples, shouldCancel);
                if (payload.slicedUniformEngine->wasCancelled())
                    return false;
                payload.samples.setSize (0, 0);
                return true;
            }

            payload.engine = std::make_unique<juce::dsp::Convolution> (
                juce::dsp::Convolution::Latency { payload.staticBlockSize }, owner.convolutionQueue);
            payload.engine->loadImpulseResponse (std::move (payload.samples), sampleRate,
                juce::dsp::Convolution::Stereo::yes, juce::dsp::Convolution::Trim::no,
                juce::dsp::Convolution::Normalise::no);
            const juce::dsp::ProcessSpec spec { sampleRate,
                static_cast<juce::uint32> (payload.staticBlockSize),
                static_cast<juce::uint32> (owner.activeChannels) };
            payload.engine->prepare (spec);
            payload.engine->reset();
            return true;
        }

        const auto kernelFrames = payload.samples.getNumSamples();
        for (size_t section = 0; section < nonUniformSectionStarts.size(); ++section)
        {
            if (shouldCancel && shouldCancel())
                return false;
            const auto start = nonUniformSectionStarts[section];
            const auto end = section + 1 < nonUniformSectionStarts.size()
                ? juce::jmin (kernelFrames, nonUniformSectionStarts[section + 1]) : kernelFrames;
            const auto length = juce::jmax (0, end - start);
            if (length == 0)
                continue;

            const auto index = static_cast<size_t> (payload.sectionCount++);
            const auto blockSize = nonUniformSectionBlockSizes[section];
            auto sectionKernel = juce::AudioBuffer<float> (payload.samples.getNumChannels(), length);
            for (int channel = 0; channel < sectionKernel.getNumChannels(); ++channel)
                sectionKernel.copyFrom (channel, 0, payload.samples, channel, start, length);

            if (section == nonUniformSectionStarts.size() - 1)
            {
                payload.slicedTailEngine = std::make_unique<SlicedTailConvolver> (
                    owner.activeChannels, sectionKernel);
                payload.sectionBuffers[index].setSize (owner.activeChannels, owner.maximumBlockSize,
                                                        false, false, true);
                payload.sectionDelaySamples[index] = start + payload.staticLatencySamples
                    - (SlicedTailConvolver::blockSize + payload.slicedTailEngine->getSchedulingLatency());
                const auto delayLength = payload.sectionDelaySamples[index];
                if (delayLength > 0)
                    payload.sectionDelayBuffers[index].assign (static_cast<size_t> (delayLength), { 0.0f, 0.0f });
                continue;
            }

            auto& engine = payload.sectionEngines[index];
            engine = std::make_unique<juce::dsp::Convolution> (
                juce::dsp::Convolution::Latency { blockSize }, owner.convolutionQueue);
            engine->loadImpulseResponse (std::move (sectionKernel), sampleRate,
                juce::dsp::Convolution::Stereo::yes, juce::dsp::Convolution::Trim::no,
                juce::dsp::Convolution::Normalise::no);
            const juce::dsp::ProcessSpec spec { sampleRate,
                static_cast<juce::uint32> (blockSize),
                static_cast<juce::uint32> (owner.activeChannels) };
            engine->prepare (spec);
            engine->reset();
            if (index == 0)
            {
                const auto measuredLatency = engine->getLatency();
                payload.staticLatencySamples = measuredLatency > 0 ? measuredLatency : blockSize;
            }

            payload.sectionBuffers[index].setSize (owner.activeChannels, owner.maximumBlockSize,
                                                    false, false, true);
            payload.sectionDelaySamples[index] = start + payload.staticLatencySamples - engine->getLatency();
            const auto delayLength = payload.sectionDelaySamples[index];
            if (delayLength > 0)
                payload.sectionDelayBuffers[index].assign (static_cast<size_t> (delayLength), { 0.0f, 0.0f });
        }
        payload.sectionSum.setSize (owner.activeChannels, owner.maximumBlockSize, false, false, true);
        payload.samples.setSize (0, 0);
        return payload.sectionCount > 0;
    }

    bool warmStaticPayload (InstallPayload& payload, int kernelFrames)
    {
        if (! payload.nonUniformStatic && payload.slicedUniformEngine == nullptr)
            return warmEngine (*payload.engine, payload.stage, kernelFrames, payload.historyEndSample);

        const auto stage = static_cast<size_t> (payload.stage);
        payload.historyEndSample = owner.historyWriteClocks[stage].load (std::memory_order_acquire);
        const auto frames = static_cast<std::uint64_t> (juce::jmin (
            kernelFrames, static_cast<int> (owner.inputHistory[stage]->capacity)));
        const auto first = payload.historyEndSample > frames ? payload.historyEndSample - frames : 0;
        juce::AudioBuffer<float> scratch (owner.activeChannels, owner.maximumBlockSize);
        auto cursor = first;
        while (cursor < payload.historyEndSample)
        {
            const auto count = static_cast<int> (juce::jmin<std::uint64_t> (
                static_cast<std::uint64_t> (owner.maximumBlockSize), payload.historyEndSample - cursor));
            for (int sample = 0; sample < count; ++sample)
            {
                float left = 0.0f, right = 0.0f;
                if (! owner.inputHistory[stage]->read (cursor + static_cast<std::uint64_t> (sample), left, right))
                    return false;
                scratch.setSample (0, sample, left);
                if (owner.activeChannels > 1)
                    scratch.setSample (1, sample, right);
            }
            owner.processPayload (payload, scratch, 0, count, owner.activeChannels);
            cursor += static_cast<std::uint64_t> (count);
        }
        return true;
    }

    void publishDynamic (std::unique_ptr<InstallPayload> payload)
    {
        const auto stage = static_cast<size_t> (payload->stage);
        auto* raw = payload.release();
        if (auto* superseded = owner.pendingInstalls[stage].exchange (raw, std::memory_order_acq_rel))
        {
            delete superseded;
            owner.outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
        }
        owner.outstandingRequests.fetch_add (1, std::memory_order_relaxed);
    }

    void prepareProcessedPresentation (InstallPayload& payload,
                                       const juce::AudioBuffer<float>& processed,
                                       float sourcePeak)
    {
        payload.previewBasePeak = sourcePeak;
        payload.auditionGain = sourcePeak > 1.0e-12f
            ? juce::jlimit (0.0f, 256.0f, 0.35f / sourcePeak) : 1.0f;
        payload.auditionSamples = makeProcessedPreview (processed);
        payload.decodedFileDisplay.filename = payload.filename;
        payload.decodedFileDisplay.sampleRate = payload.sampleRate;
        payload.decodedFileDisplay.channelCount = processed.getNumChannels();
        payload.decodedFileDisplay.durationSeconds = payload.sampleRate > 0.0
            ? static_cast<double> (processed.getNumSamples()) / payload.sampleRate : 0.0;
        payload.decodedFileDisplay.maxChannelEnergy = payload.maxChannelEnergy;
        payload.decodedFileDisplay.decay = payload.processedDecay;
        payload.decodedFileDisplay.pitch = payload.processedPitch;
        payload.decodedFileDisplay.bandFrequency = payload.processedBandFrequency;
        payload.decodedFileDisplay.bandGain = payload.processedBandGain;
        payload.decodedFileDisplay.waveform = makeWaveform (
            payload.auditionSamples != nullptr ? *payload.auditionSamples : processed,
            payload.auditionGain);
        payload.hasDecodedFileDisplay = true;
    }

    void publishProcessedPresentation (const InstallPayload& payload)
    {
        const auto stage = static_cast<size_t> (payload.stage);
        {
            const std::lock_guard<std::mutex> lock (owner.snapshotMutex);
            if (owner.kernelRequestVersions[stage].load (std::memory_order_acquire)
                    != payload.requestVersion || payload.clear)
                return;
            owner.snapshots[stage].auditionAudio = payload.auditionSamples;
            owner.snapshots[stage].processedPitch = payload.processedPitch;
            owner.snapshots[stage].processedBandFrequency = payload.processedBandFrequency;
            owner.snapshots[stage].processedBandGain = payload.processedBandGain;
            owner.snapshots[stage].processedDecay = payload.processedDecay;
            owner.displayData[stage] = payload.decodedFileDisplay;
        }

        auto preview = std::make_unique<InstallPayload>();
        preview->stage = payload.stage;
        preview->auditionSamples = payload.auditionSamples;
        preview->auditionGain = payload.auditionGain;
        preview->processedPitch = payload.processedPitch;
        preview->processedBandFrequency = payload.processedBandFrequency;
        preview->processedBandGain = payload.processedBandGain;
        preview->processedDecay = payload.processedDecay;
        auto* rawPreview = preview.release();
        if (auto* superseded = owner.pendingAuditionPreviews[stage].exchange (
                rawPreview, std::memory_order_acq_rel))
            delete superseded;
    }

    void markKernelPrepared (const InstallPayload& payload)
    {
        const auto stage = static_cast<size_t> (payload.stage);
        owner.installedKernelPitch[stage].store (payload.processedPitch, std::memory_order_release);
        owner.installedKernelBandFrequency[stage].store (payload.processedBandFrequency,
                                                          std::memory_order_release);
        owner.installedKernelBandGain[stage].store (payload.processedBandGain, std::memory_order_release);
        owner.installedKernelDecay[stage].store (payload.processedDecay, std::memory_order_release);
    }

    std::shared_ptr<const juce::AudioBuffer<float>> makeAuditionSamples (
        const PkConvAudioProcessor::KernelSnapshot& source, double hostRate)
    {
        if (source.displayWaveform == nullptr || source.displayChannelCount < 1
            || source.displayChannelCount > 2 || source.displaySampleRate <= 0.0
            || source.displayWaveform->channels[0].samples.empty())
            return {};
        const auto frames = static_cast<int> (source.displayWaveform->channels[0].samples.size());
        juce::AudioBuffer<float> original (source.displayChannelCount, frames);
        for (int channel = 0; channel < source.displayChannelCount; ++channel)
            original.copyFrom (channel, 0,
                source.displayWaveform->channels[static_cast<size_t> (channel)].samples.data(), frames);
        return std::make_shared<const juce::AudioBuffer<float>> (
            resampleKernel (original, source.displaySampleRate, hostRate));
    }

    bool makeStaticReplacement (int stage, const PkConvAudioProcessor::KernelSnapshot& source,
                                int blockSize, bool nonUniform, bool directBlockSizeSwitch,
                                bool shapingEdit)
    {
        if (source.samples.getNumSamples() == 0)
            return true;
        auto payload = std::make_unique<InstallPayload>();
        payload->stage = stage;
        payload->requestVersion = owner.kernelRequestVersions[static_cast<size_t> (stage)]
                                      .load (std::memory_order_acquire);
        payload->sampleRate = source.sampleRate;
        payload->filename = source.filename;
        payload->fullPath = source.fullPath;
        payload->preservePath = true;
        payload->staticBlockSize = blockSize;
        payload->directStaticBlockSwitch = directBlockSizeSwitch;
        payload->shapingEdit = shapingEdit;
        payload->maxChannelEnergy = source.maxChannelEnergy;
        payload->previewBasePeak = source.previewBasePeak > 0.0f
            ? source.previewBasePeak : maxAbsoluteSample (source.samples);
        payload->processedPitch = juce::roundToInt (parameter (stage, "Pitch"));
        payload->processedBandFrequency = parameter (stage, "BandFreq");
        payload->processedBandGain = parameter (stage, "BandGain");
        payload->processedDecay = parameter (stage, "Decay");
        payload->samples = source.samples;
        payload->restoreAuditionHome = true;
        payload->preserveAuditionTransport = true;
        payload->auditionSamples = source.auditionAudio;
        const auto pitch = payload->processedPitch;
        const auto bandFrequency = payload->processedBandFrequency;
        const auto bandGain = payload->processedBandGain;
        const auto decay = payload->processedDecay;
        auto& state = dynamicStates[static_cast<size_t> (stage)];
        const auto sourceVersion = owner.snapshotVersions[static_cast<size_t> (stage)]
                                       .load (std::memory_order_acquire);
        updateProcessedKernelCache (state, source, source.sampleRate, sourceVersion,
                                    pitch, bandFrequency, bandGain, decay);
        payload->samples = state.processedKernel;
        prepareProcessedPresentation (*payload, payload->samples, payload->previewBasePeak);
        const auto presentationStillCurrent = owner.kernelRequestVersions[static_cast<size_t> (stage)]
                .load (std::memory_order_acquire) == payload->requestVersion
            && juce::roundToInt (parameter (stage, "Mode")) == 0
            && juce::roundToInt (parameter (stage, "Pitch")) == pitch
            && std::abs (parameter (stage, "BandFreq") - bandFrequency) <= 0.01f
            && std::abs (parameter (stage, "BandGain") - bandGain) <= 0.001f
            && std::abs (parameter (stage, "Decay") - decay) <= 1.0e-5f;
        if (! presentationStillCurrent)
            return false;
        publishProcessedPresentation (*payload);
        const auto engineStillCurrent = [&]
        {
            return owner.kernelRequestVersions[static_cast<size_t> (stage)].load (
                       std::memory_order_acquire) == payload->requestVersion
                && owner.snapshotVersions[static_cast<size_t> (stage)].load (
                       std::memory_order_acquire) == sourceVersion
                && juce::roundToInt (parameter (stage, "Mode")) == 0
                && juce::roundToInt (parameter (stage, "Pitch")) == pitch
                && std::abs (parameter (stage, "BandFreq") - bandFrequency) <= 0.01f
                && std::abs (parameter (stage, "BandGain") - bandGain) <= 0.001f
                && std::abs (parameter (stage, "Decay") - decay) <= 1.0e-5f
                && (nonUniform || staticBlockSizeFromChoice (
                    owner.parameters.getRawParameterValue ("blockSize")->load (
                        std::memory_order_relaxed)) == blockSize)
                && juce::roundToInt (owner.parameters.getRawParameterValue (
                    "staticProcessing")->load (std::memory_order_relaxed)) == (nonUniform ? 1 : 0);
        };
        if (! prepareStaticEngines (*payload, source.sampleRate, nonUniform, engineStillCurrent))
            return false;
        // A kernel-shaping edit is allowed to cut the old wet tail. Replaying
        // the full input history through a newly built 132-second kernel made
        // these edits take many seconds without improving the requested edit.
        if (! directBlockSizeSwitch && ! shapingEdit)
        {
            const auto historyFrames = juce::jmin (source.samples.getNumSamples(),
                static_cast<int> (owner.inputHistory[static_cast<size_t> (stage)]->capacity));
            if (! warmStaticPayload (*payload, historyFrames))
                return false;
            payload->warmedFromHistory = true;
        }
        if (owner.kernelRequestVersions[static_cast<size_t> (stage)].load (std::memory_order_acquire)
                != payload->requestVersion
            || (! nonUniform && staticBlockSizeFromChoice (
                    owner.parameters.getRawParameterValue ("blockSize")->load (
                        std::memory_order_relaxed)) != blockSize)
            || juce::roundToInt (owner.parameters.getRawParameterValue ("staticProcessing")->load (
                   std::memory_order_relaxed)) != (nonUniform ? 1 : 0)
            || juce::roundToInt (parameter (stage, "Mode")) != 0
            || juce::roundToInt (parameter (stage, "Pitch")) != pitch
            || std::abs (parameter (stage, "BandFreq") - bandFrequency) > 0.01f
            || std::abs (parameter (stage, "BandGain") - bandGain) > 0.001f
            || std::abs (parameter (stage, "Decay") - decay) > 1.0e-5f)
            return false;
        markKernelPrepared (*payload);
        publishDynamic (std::move (payload));
        return true;
    }

    void updateDynamicRequests()
    {
        const std::lock_guard<std::mutex> preparationLock (owner.preparationMutex);
        const auto hostRate = owner.currentSampleRate;
        const auto currentClock = owner.processedSampleClock.load (std::memory_order_acquire);
        const auto selectedBlockSize = staticBlockSizeFromChoice (
            owner.parameters.getRawParameterValue ("blockSize")->load (std::memory_order_relaxed));
        const auto selectedStaticProcessingMode = juce::roundToInt (
            owner.parameters.getRawParameterValue ("staticProcessing")->load (std::memory_order_relaxed));
        const auto nonUniformStatic = selectedStaticProcessingMode == 1;
        const auto routing = juce::roundToInt (
            owner.parameters.getRawParameterValue ("routing")->load (std::memory_order_relaxed));
        auto serialLatency = 0;
        auto parallelLatency = 0;
        {
            const std::lock_guard<std::mutex> snapshotLock (owner.snapshotMutex);
            for (int stage = 0; stage < 2; ++stage)
            {
                const auto activeBlockSize = owner.activeStaticBlockSizes[static_cast<size_t> (stage)]
                                                 .load (std::memory_order_acquire);
                if (activeBlockSize > 0)
                {
                    serialLatency += activeBlockSize;
                    parallelLatency = juce::jmax (parallelLatency, activeBlockSize);
                }
            }
        }
        const auto convolutionLatency = routing == 0 ? serialLatency : parallelLatency;
        if (owner.limiterLookAheadSamples > 0)
            owner.setLatencySamples (owner.limiterLookAheadSamples + convolutionLatency);

        int windowBudget = 1;
        const auto requestedBudget = static_cast<std::uint64_t> (juce::jmax (1.0,
            std::floor (hostRate * 2.0)));
        while (static_cast<std::uint64_t> (windowBudget) * 2u <= requestedBudget)
            windowBudget *= 2;

        for (int stage = 0; stage < 2; ++stage)
        {
            if (owner.inputHistory[static_cast<size_t> (stage)] == nullptr)
                continue;
            if (owner.kernelRequestVersions[static_cast<size_t> (stage)].load (std::memory_order_acquire)
                != owner.settledKernelRequestVersions[static_cast<size_t> (stage)].load (std::memory_order_acquire))
                continue;
            auto& state = dynamicStates[static_cast<size_t> (stage)];
            if (owner.resetDynamicStateRequested[static_cast<size_t> (stage)]
                    .exchange (false, std::memory_order_acq_rel))
            {
                state = DynamicState {};
                continue;
            }
            const auto mode = juce::roundToInt (parameter (stage, "Mode"));
            const auto movement = juce::roundToInt (parameter (stage, "Movement") * 1000.0f);
            const auto window = juce::roundToInt (parameter (stage, "Window"));
            const auto speed = juce::roundToInt (parameter (stage, "Speed") * 100.0f);
            const auto pitch = juce::roundToInt (parameter (stage, "Pitch"));
            const auto decay = parameter (stage, "Decay");
            const auto bandFrequency = parameter (stage, "BandFreq");
            const auto bandGain = parameter (stage, "BandGain");
            const auto overlap = parameter (stage, "Overlap");
            const auto keepTails = parameter (stage, "KeepTails") >= 0.5f;
            const auto maximumWindowCount = juce::jlimit (1, 999,
                windowBudget / juce::jmax (1, selectedBlockSize));
            auto requestedWindow = window;
            if (state.mode < 0 && ! owner.restoredDynamicWindowCounts[static_cast<size_t> (stage)]
                    .load (std::memory_order_acquire) && window == 17)
                requestedWindow = juce::jmax (1, juce::roundToInt (0.1 * hostRate / selectedBlockSize));
            else if (state.mode == 1 && state.staticBlockSize > 0
                     && state.staticBlockSize != selectedBlockSize && state.window > 0)
                requestedWindow = juce::jmax (1, juce::roundToInt (
                    static_cast<double> (state.window) * state.staticBlockSize / selectedBlockSize));

            const auto latestWindow = juce::roundToInt (parameter (stage, "Window"));
            if (latestWindow != window)
                requestedWindow = latestWindow;
            const auto windowCount = juce::jlimit (1, maximumWindowCount, requestedWindow);
            if (windowCount != latestWindow)
                if (auto* parameterObject = owner.parameters.getParameter (
                        PkConvAudioProcessor::dynamicParameterId (stage, "Window")))
                    parameterObject->setValueNotifyingHost (parameterObject->convertTo0to1 (
                        static_cast<float> (windowCount)));
            const auto version = owner.snapshotVersions[static_cast<size_t> (stage)].load (std::memory_order_acquire);
            const auto modeChanged = mode != state.mode;
            const auto kernelChanged = version != state.kernelVersion;
            const auto controlsChanged = movement != state.movement || window != state.window
                || speed != state.speedHundredths || pitch != state.pitch
                || std::abs (decay - state.decay) > 1.0e-5f
                || std::abs (bandFrequency - state.bandFrequency) > 0.01f
                || std::abs (bandGain - state.bandGain) > 0.001f
                || std::abs (overlap - state.overlap) > 0.01f || keepTails != state.keepTails;
            const auto sharedKernelChanged = kernelChanged || modeChanged
                || pitch != state.pitch || std::abs (decay - state.decay) > 1.0e-5f
                || std::abs (bandFrequency - state.bandFrequency) > 0.01f
                || std::abs (bandGain - state.bandGain) > 0.001f;
            const auto installedShapeMismatch = pitch != owner.installedKernelPitch[static_cast<size_t> (stage)]
                .load (std::memory_order_acquire)
                || std::abs (bandFrequency - owner.installedKernelBandFrequency[static_cast<size_t> (stage)]
                    .load (std::memory_order_acquire)) > 0.01f
                || std::abs (bandGain - owner.installedKernelBandGain[static_cast<size_t> (stage)]
                    .load (std::memory_order_acquire)) > 0.001f
                || std::abs (decay - owner.installedKernelDecay[static_cast<size_t> (stage)]
                    .load (std::memory_order_acquire)) > 1.0e-5f;
            if (controlsChanged)
            {
                state.controlSettleTime = std::chrono::steady_clock::now()
                    + std::chrono::duration_cast<std::chrono::steady_clock::duration> (
                        std::chrono::duration<double> (dynamicControlSettleSeconds));
                state.nextSnapshotClock = currentClock;
            }
            const auto refresh = owner.historyRefreshRequested[static_cast<size_t> (stage)]
                                     .exchange (false, std::memory_order_acq_rel);
            const auto requestVersion = owner.kernelRequestVersions[static_cast<size_t> (stage)]
                                            .load (std::memory_order_acquire);

            if (mode == 0)
            {
                const auto directBlockSizeSwitch = state.mode == 0
                    && (state.staticProcessingMode != selectedStaticProcessingMode
                        || (! nonUniformStatic && state.staticBlockSize != selectedBlockSize))
                    && ! kernelChanged;
                const auto needsStaticReplacement = (state.mode == 1 || sharedKernelChanged
                    || installedShapeMismatch
                    || directBlockSizeSwitch
                    || refresh)
                    && (! kernelChanged || installedShapeMismatch);
                if (needsStaticReplacement)
                {
                    PkConvAudioProcessor::KernelSnapshot snapshot;
                    {
                        const std::lock_guard<std::mutex> lock (owner.snapshotMutex);
                        snapshot = owner.snapshots[static_cast<size_t> (stage)];
                    }
                    if (! makeStaticReplacement (stage, snapshot, selectedBlockSize, nonUniformStatic,
                                                 directBlockSizeSwitch, sharedKernelChanged))
                        state.staticBlockSize = -1;
                    else
                        state.staticBlockSize = selectedBlockSize;
                }
                else if (kernelChanged || state.mode < 0)
                    state.staticBlockSize = state.mode < 0 ? selectedBlockSize
                        : owner.preparedStaticBlockSizes[static_cast<size_t> (stage)].load (
                            std::memory_order_acquire);
                state.mode = mode;
                state.staticProcessingMode = selectedStaticProcessingMode;
                state.movement = movement;
                state.window = window;
                state.speedHundredths = speed;
                state.pitch = pitch;
                state.decay = decay;
                state.bandFrequency = bandFrequency;
                state.bandGain = bandGain;
                state.overlap = overlap;
                state.keepTails = keepTails;
                state.kernelVersion = version;
                continue;
            }

            if (windowCount != window)
            {
                // Re-read after notifying the host so a simultaneous newer UI edit wins.
                const auto current = juce::roundToInt (parameter (stage, "Window"));
                if (current != windowCount)
                    continue;
            }

            PkConvAudioProcessor::KernelSnapshot source;
            {
                const std::lock_guard<std::mutex> lock (owner.snapshotMutex);
                source = owner.snapshots[static_cast<size_t> (stage)];
            }
            if (source.samples.getNumSamples() <= 0)
            {
                state.mode = mode;
                state.kernelVersion = version;
                state.staticBlockSize = selectedBlockSize;
                state.window = windowCount;
                state.movement = movement;
                state.speedHundredths = speed;
                state.pitch = pitch;
                state.decay = decay;
                state.bandFrequency = bandFrequency;
                state.bandGain = bandGain;
                state.overlap = overlap;
                state.keepTails = keepTails;
                continue;
            }
            const auto windowFrames = windowCount * selectedBlockSize;
            const auto processedChanged = state.processedKernel.getNumSamples() == 0 || sharedKernelChanged;
            if (processedChanged)
            {
                updateProcessedKernelCache (state, source, hostRate, version, pitch,
                    bandFrequency, bandGain, decay);
                state.kernelVersion = version;
                state.processedPresentationPending = true;
            }

            if (modeChanged || kernelChanged || controlsChanged || selectedBlockSize != state.staticBlockSize)
            {
                state.modeStartClock = currentClock;
                if (modeChanged || kernelChanged || state.lastStart < 0)
                {
                    state.randomState = 0x9e3779b9u
                        ^ (0x85ebca6bu * static_cast<std::uint32_t> (stage + 1));
                    state.cursorSample = speed < 0 ? juce::jmax (0,
                        state.processedKernel.getNumSamples() - windowFrames) : 0.0;
                    state.lastStart = -1;
                }
                state.nextSnapshotClock = currentClock;
            }
            state.mode = mode;
            state.movement = movement;
            state.window = windowCount;
            state.speedHundredths = speed;
            state.pitch = pitch;
            state.decay = decay;
            state.bandFrequency = bandFrequency;
            state.bandGain = bandGain;
            state.overlap = overlap;
            state.keepTails = keepTails;
            state.staticBlockSize = selectedBlockSize;
            state.kernelVersion = version;

            if (! modeChanged && ! kernelChanged && controlsChanged
                && std::chrono::steady_clock::now() < state.controlSettleTime)
                continue;

            const auto fadeFrames = juce::jlimit (0, windowFrames / 2,
                juce::roundToInt (windowFrames * static_cast<double> (overlap) / 100.0));
            const auto hopFrames = juce::jmax (1, windowFrames - fadeFrames);
            const auto due = modeChanged || kernelChanged || controlsChanged || refresh
                || windowCount != state.lastPreparedWindow
                || state.lastStart < 0 || currentClock >= state.nextSnapshotClock;
            if (! due)
                continue;

            const auto sourceFrames = state.processedKernel.getNumSamples();
            const auto maximumStart = juce::jmax (0, sourceFrames - windowFrames);
            const auto span = maximumStart + 1;
            double sequential = juce::jlimit (0.0, static_cast<double> (maximumStart), state.cursorSample);
            const auto scatter = juce::jlimit (0.0, 1.0, static_cast<double> (movement) / 1000.0);
            if (scatter >= 0.9995)
                sequential = uniformRandomStart (state, maximumStart);
            else if (scatter > 0.0 && maximumStart > 0)
            {
                const auto offsetLimit = 0.5 * static_cast<double> (maximumStart)
                    * scatter * scatter * scatter;
                const auto randomUnit = static_cast<double> (nextRandom (state))
                    / static_cast<double> (std::numeric_limits<std::uint32_t>::max());
                sequential += (2.0 * randomUnit - 1.0) * offsetLimit;
            }
            auto wrapped = std::fmod (sequential, static_cast<double> (span));
            if (wrapped < 0.0)
                wrapped += span;
            const auto start = juce::jlimit (0, maximumStart, juce::roundToInt (wrapped));

            if (start == state.lastStart && windowCount == state.lastPreparedWindow
                && ! modeChanged && ! kernelChanged && ! refresh && ! controlsChanged
                && ! state.processedPresentationPending)
            {
                state.cursorSample += static_cast<double> (speed)
                    * static_cast<double> (windowFrames) / 100.0;
                if (span > 0)
                {
                    state.cursorSample = std::fmod (state.cursorSample,
                        static_cast<double> (span));
                    if (state.cursorSample < 0.0)
                        state.cursorSample += span;
                }
                state.nextSnapshotClock = currentClock + static_cast<std::uint64_t> (
                    keepTails ? hopFrames : windowFrames);
                continue;
            }

            auto kernel = makeDynamicKernel (state.processedKernel, start, windowFrames);
            auto payload = std::make_unique<InstallPayload>();
            payload->stage = stage;
            payload->dynamic = true;
            payload->requestVersion = requestVersion;
            payload->restoreAuditionHome = true;
            payload->preserveAuditionTransport = true;
            payload->auditionSamples = source.auditionAudio;
            payload->dynamicStartSample = start;
            payload->dynamicKernelFrames = kernel.getNumSamples();
            payload->filename = source.filename;
            payload->fullPath = source.fullPath;
            payload->preservePath = true;
            payload->sampleRate = hostRate;
            payload->staticBlockSize = selectedBlockSize;
            // JUCE's latency floor follows the host's prepared maximum block size.
            payload->staticLatencySamples = juce::jmax (selectedBlockSize, owner.maximumBlockSize);
            payload->dynamicKeepTails = keepTails;
            payload->dynamicFadeFrames = fadeFrames;
            payload->processedPitch = pitch;
            payload->processedBandFrequency = bandFrequency;
            payload->processedBandGain = bandGain;
            payload->processedDecay = decay;
            const auto publishPresentation = state.processedPresentationPending;
            payload->shapingEdit = publishPresentation;
            if (publishPresentation)
                prepareProcessedPresentation (*payload, state.processedKernel, source.previewBasePeak);
            if (juce::roundToInt (parameter (stage, "Mode")) != 1
                || juce::roundToInt (parameter (stage, "Movement") * 1000.0f) != movement
                || juce::roundToInt (parameter (stage, "Window")) != window
                || juce::roundToInt (parameter (stage, "Pitch")) != pitch
                || std::abs (parameter (stage, "Decay") - decay) > 1.0e-5f
                || std::abs (parameter (stage, "BandFreq") - bandFrequency) > 0.01f
                || std::abs (parameter (stage, "BandGain") - bandGain) > 0.001f
                || owner.snapshotVersions[static_cast<size_t> (stage)].load (std::memory_order_acquire) != version)
                continue;
            if (publishPresentation)
            {
                publishProcessedPresentation (*payload);
                state.processedPresentationPending = false;
            }
            const juce::dsp::ProcessSpec spec { hostRate,
                static_cast<juce::uint32> (owner.maximumBlockSize),
                static_cast<juce::uint32> (owner.activeChannels) };
            payload->engine = std::make_unique<juce::dsp::Convolution> (
                juce::dsp::Convolution::Latency { selectedBlockSize }, owner.convolutionQueue);
            payload->engine->loadImpulseResponse (std::move (kernel), hostRate,
                juce::dsp::Convolution::Stereo::yes, juce::dsp::Convolution::Trim::no,
                juce::dsp::Convolution::Normalise::no);
            payload->engine->prepare (spec);
            payload->engine->reset();
            if (! warmEngine (*payload->engine, stage, windowFrames, payload->historyEndSample))
            {
                owner.historyRefreshRequested[static_cast<size_t> (stage)].store (true, std::memory_order_release);
                continue;
            }
            if (juce::roundToInt (parameter (stage, "Mode")) != 1
                || juce::roundToInt (parameter (stage, "Movement") * 1000.0f) != movement
                || juce::roundToInt (parameter (stage, "Window")) != window
                || juce::roundToInt (parameter (stage, "Pitch")) != pitch
                || std::abs (parameter (stage, "Decay") - decay) > 1.0e-5f
                || std::abs (parameter (stage, "BandFreq") - bandFrequency) > 0.01f
                || std::abs (parameter (stage, "BandGain") - bandGain) > 0.001f
                || owner.snapshotVersions[static_cast<size_t> (stage)].load (std::memory_order_acquire) != version)
                continue;
            if (owner.kernelRequestVersions[static_cast<size_t> (stage)].load (std::memory_order_acquire)
                    != requestVersion
                || owner.settledKernelRequestVersions[static_cast<size_t> (stage)].load (std::memory_order_acquire)
                    != requestVersion)
                continue;
            markKernelPrepared (*payload);
            publishDynamic (std::move (payload));
            state.lastStart = start;
            state.lastPreparedWindow = windowCount;
            state.lastPreparedPitch = pitch;
            state.cursorSample += static_cast<double> (speed)
                * static_cast<double> (windowFrames) / 100.0;
            if (span > 0)
            {
                state.cursorSample = std::fmod (state.cursorSample, static_cast<double> (span));
                if (state.cursorSample < 0.0)
                    state.cursorSample += span;
            }
            state.nextSnapshotClock = currentClock + static_cast<std::uint64_t> (
                keepTails ? hopFrames : windowFrames);
        }
    }

    void updateRestoreClear (std::unique_ptr<InstallPayload> payload,
                             const LoadRequest& request, const juce::String& error)
    {
        const auto stage = static_cast<size_t> (request.stage);
        if (owner.kernelRequestVersions[stage].load (std::memory_order_acquire) != request.requestVersion)
        {
            owner.outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
            return;
        }
        if (! owner.updateSnapshotFromPayload (*payload))
        {
            owner.outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
            return;
        }
        auto* raw = payload.release();
        if (auto* superseded = owner.pendingInstalls[stage].exchange (raw, std::memory_order_acq_rel))
        {
            delete superseded;
            owner.outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
        }
        owner.settledKernelRequestVersions[stage].store (request.requestVersion, std::memory_order_release);
        const auto message = error == "The kernel file could not be found."
            ? "Missing kernel: " + request.file.getFullPathName()
            : "Kernel load failed: " + request.file.getFullPathName();
        {
            const std::lock_guard<std::mutex> lock (owner.snapshotMutex);
            if (owner.kernelRequestVersions[stage].load (std::memory_order_acquire)
                == request.requestVersion)
                owner.kernelLoadErrors[stage] = message;
        }
        publishError (message);
    }

    void process (LoadRequest& request)
    {
        const auto requestStage = static_cast<size_t> (request.stage);
        if (owner.kernelRequestVersions[requestStage].load (std::memory_order_acquire)
            != request.requestVersion)
        {
            owner.outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
            return;
        }
        auto payload = std::make_unique<InstallPayload>();
        payload->stage = request.stage;
        payload->requestVersion = request.requestVersion;
        payload->restorePath = request.restorePath;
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
            payload->fullPath = request.file.getFullPathName();
            juce::String error;
            if (! decodeFile (request.file, payload->samples, sourceRate, error))
            {
                if (request.requestVersion != owner.kernelRequestVersions[static_cast<size_t> (request.stage)]
                    .load (std::memory_order_acquire))
                {
                    owner.outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
                    return;
                }
                if (request.restorePath)
                {
                    payload->clear = true;
                    payload->retainPathOnClear = true;
                    payload->samples.setSize (1, 1);
                    payload->samples.setSample (0, 0, 1.0f);
                    updateRestoreClear (std::move (payload), request, error);
                    return;
                }
                if (error.isEmpty())
                    error = "Kernel load failed.";
                error += "\nFile: " + request.file.getFullPathName();
                publishError (error);
                owner.settledKernelRequestVersions[static_cast<size_t> (request.stage)].store (
                    request.requestVersion, std::memory_order_release);
                owner.outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
                return;
            }
            filename = request.file.getFileName();
            payload->fullPath = request.file.getFullPathName();
        }
        else
        {
            payload->restoreAuditionHome = true;
            payload->samples = std::move (request.snapshot.samples);
            filename = request.snapshot.filename;
            payload->fullPath = request.snapshot.fullPath;
            payload->preservePath = true;
            payload->auditionSamples = request.snapshot.auditionAudio;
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
                owner.settledKernelRequestVersions[static_cast<size_t> (request.stage)].store (
                    request.requestVersion, std::memory_order_release);
                owner.outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
                return;
            }
            auto normalized = resampleKernel (payload->samples, sourceRate, hostRate);
            if (request.kind == LoadRequest::Kind::buffer && std::abs (sourceRate - hostRate) < 0.01)
                payload->maxChannelEnergy = maxChannelEnergy (normalized);
            else
                payload->maxChannelEnergy = normaliseUnitEnergy (normalized);
            payload->previewBasePeak = maxAbsoluteSample (normalized);
            payload->samples = std::move (normalized);
            payload->sampleRate = hostRate;
            payload->filename = filename;
            if (! payload->clear)
            {
                payload->processedPitch = juce::roundToInt (parameter (request.stage, "Pitch"));
                payload->processedBandFrequency = parameter (request.stage, "BandFreq");
                payload->processedBandGain = parameter (request.stage, "BandGain");
                payload->processedDecay = parameter (request.stage, "Decay");
            }

            if (! payload->clear && payload->hasDecodedFileDisplay
                && payload->decodedFileDisplay.waveform != nullptr)
            {
                payload->auditionSamples = std::make_shared<const juce::AudioBuffer<float>> (
                    payload->samples);
            }

            if (owner.kernelRequestVersions[requestStage].load (std::memory_order_acquire)
                != request.requestVersion || ! owner.updateSnapshotFromPayload (*payload))
            {
                owner.outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
                return;
            }

            if (! payload->clear)
            {
                payload->samples = makeProcessedKernel (payload->samples, hostRate,
                    payload->processedPitch, payload->processedBandFrequency,
                    payload->processedBandGain, payload->processedDecay);
                prepareProcessedPresentation (*payload, payload->samples, payload->previewBasePeak);
                const auto shapingStillCurrent = juce::roundToInt (parameter (request.stage, "Pitch"))
                        == payload->processedPitch
                    && std::abs (parameter (request.stage, "BandFreq")
                        - payload->processedBandFrequency) <= 0.01f
                    && std::abs (parameter (request.stage, "BandGain")
                        - payload->processedBandGain) <= 0.001f
                    && std::abs (parameter (request.stage, "Decay")
                        - payload->processedDecay) <= 1.0e-5f;
                if (shapingStillCurrent)
                    publishProcessedPresentation (*payload);
                const auto isStatic = juce::roundToInt (parameter (request.stage, "Mode")) == 0;
                const auto engineBlockSize = isStatic
                    ? staticBlockSizeFromChoice (owner.parameters.getRawParameterValue ("blockSize")->load (
                        std::memory_order_relaxed)) : dynamicConvolutionHeadSize;
                const auto nonUniformStatic = isStatic && juce::roundToInt (
                    owner.parameters.getRawParameterValue ("staticProcessing")->load (
                        std::memory_order_relaxed)) == 1;
                payload->dynamic = ! isStatic;
                payload->staticBlockSize = isStatic ? engineBlockSize : 0;
                owner.preparedStaticBlockSizes[static_cast<size_t> (request.stage)].store (
                    payload->staticBlockSize, std::memory_order_release);
                if (isStatic)
                {
                    const auto initialEngineStillCurrent = [&]
                    {
                        return owner.kernelRequestVersions[requestStage].load (
                                   std::memory_order_acquire) == request.requestVersion
                            && juce::roundToInt (parameter (request.stage, "Mode")) == 0
                            && juce::roundToInt (parameter (request.stage, "Pitch"))
                                == payload->processedPitch
                            && std::abs (parameter (request.stage, "BandFreq")
                                - payload->processedBandFrequency) <= 0.01f
                            && std::abs (parameter (request.stage, "BandGain")
                                - payload->processedBandGain) <= 0.001f
                            && std::abs (parameter (request.stage, "Decay")
                                - payload->processedDecay) <= 1.0e-5f
                            && (nonUniformStatic || staticBlockSizeFromChoice (
                                owner.parameters.getRawParameterValue ("blockSize")->load (
                                    std::memory_order_relaxed)) == engineBlockSize)
                            && juce::roundToInt (owner.parameters.getRawParameterValue (
                                "staticProcessing")->load (std::memory_order_relaxed))
                                == (nonUniformStatic ? 1 : 0);
                    };
                    if (! prepareStaticEngines (*payload, hostRate, nonUniformStatic,
                                                initialEngineStillCurrent))
                    {
                        if (owner.kernelRequestVersions[requestStage].load (
                                std::memory_order_acquire) == request.requestVersion)
                            owner.settledKernelRequestVersions[requestStage].store (
                                request.requestVersion, std::memory_order_release);
                        owner.outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
                        return;
                    }
                }
                else
                {
                    payload->engine = std::make_unique<juce::dsp::Convolution> (
                        juce::dsp::Convolution::NonUniform { engineBlockSize }, owner.convolutionQueue);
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
            }

            if (owner.kernelRequestVersions[requestStage].load (std::memory_order_acquire)
                != request.requestVersion)
            {
                owner.outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
                return;
            }
            if (! payload->clear)
                markKernelPrepared (*payload);
            auto* raw = payload.release();
            const auto stage = static_cast<size_t> (request.stage);
            if (auto* superseded = owner.pendingInstalls[stage].exchange (raw, std::memory_order_acq_rel))
            {
                delete superseded;
                owner.outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
            }
            if (owner.kernelRequestVersions[stage].load (std::memory_order_acquire) == request.requestVersion)
                owner.settledKernelRequestVersions[stage].store (request.requestVersion, std::memory_order_release);
            else
            {
                auto* stale = owner.pendingInstalls[stage].exchange (nullptr, std::memory_order_acq_rel);
                if (stale != nullptr && stale->requestVersion == request.requestVersion)
                {
                    delete stale;
                    owner.outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
                }
            }
            if (! request.restorePath)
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
                updateDynamicRequests();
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
    std::array<DynamicState, 2> dynamicStates;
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
    for (auto& pending : pendingAuditionPreviews)
        pending.store (nullptr, std::memory_order_relaxed);
    for (auto& retired : retiredPayloads)
        retired.store (nullptr, std::memory_order_relaxed);
    for (auto& retired : retiredAuditionPreviews)
        retired.store (nullptr, std::memory_order_relaxed);
    for (auto& position : activeDynamicStarts)
        position.store (-1, std::memory_order_relaxed);
    for (auto& blockSize : activeStaticBlockSizes)
        blockSize.store (0, std::memory_order_relaxed);
    for (size_t stage = 0; stage < 2; ++stage)
    {
        installedKernelPitch[stage].store (0, std::memory_order_relaxed);
        installedKernelBandFrequency[stage].store (1000.0f, std::memory_order_relaxed);
        installedKernelBandGain[stage].store (0.0f, std::memory_order_relaxed);
        installedKernelDecay[stage].store (1.0f, std::memory_order_relaxed);
        activeKernelPitch[stage].store (0, std::memory_order_relaxed);
        activeKernelBandFrequency[stage].store (1000.0f, std::memory_order_relaxed);
        activeKernelBandGain[stage].store (0.0f, std::memory_order_relaxed);
        activeKernelDecay[stage].store (1.0f, std::memory_order_relaxed);
        activeKernelShapeReadyAt[stage].store (0, std::memory_order_relaxed);
        activeAuditionPitch[stage].store (0, std::memory_order_relaxed);
        activeAuditionBandFrequency[stage].store (1000.0f, std::memory_order_relaxed);
        activeAuditionBandGain[stage].store (0.0f, std::memory_order_relaxed);
        activeAuditionDecay[stage].store (1.0f, std::memory_order_relaxed);
    }
    kernelWorker = std::make_unique<KernelWorker> (*this);
}

bool PkConvAudioProcessor::isSupportedKernelFileExtension (const juce::File& file)
{
    const auto extension = file.getFileExtension().toLowerCase();
    return extension == ".wav" || extension == ".aif" || extension == ".aiff"
        || extension == ".mp3" || extension == ".m4a" || extension == ".mp4";
}

PkConvAudioProcessor::~PkConvAudioProcessor()
{
    if (kernelWorker != nullptr)
        kernelWorker->stop();
    for (auto& pending : pendingInstalls)
        delete pending.exchange (nullptr, std::memory_order_acq_rel);
    for (auto& pending : pendingAuditionPreviews)
        delete pending.exchange (nullptr, std::memory_order_acq_rel);
    for (auto& retired : retiredPayloads)
        delete retired.exchange (nullptr, std::memory_order_acq_rel);
    for (auto& retired : retiredAuditionPreviews)
        delete retired.exchange (nullptr, std::memory_order_acq_rel);
    for (auto* deferred : deferredRetirement)
        delete deferred;
    for (auto* active : activeEngines)
        delete active;
    for (auto* previous : previousEngines)
        delete previous;
    for (auto* activePreview : activeAuditionPreviews)
        delete activePreview;
    for (auto* deferredPreview : deferredAuditionPreviewRetirement)
        delete deferredPreview;
}

juce::AudioProcessorValueTreeState::ParameterLayout PkConvAudioProcessor::createParameterLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;
    layout.add (std::make_unique<juce::AudioParameterBool> (
        juce::ParameterID { "pluginOn", 1 }, "Plugin On", true));
    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "wetDry", 1 }, "Wet/Dry",
        juce::NormalisableRange<float> { 0.0f, 1.0f, 0.001f }, 1.0f));
    layout.add (std::make_unique<juce::AudioParameterChoice> (
        juce::ParameterID { "routing", 1 }, "Routing", juce::StringArray { "Serial", "Parallel" }, 0));
    layout.add (std::make_unique<juce::AudioParameterChoice> (
        juce::ParameterID { "blockSize", 1 }, "Block Size",
        juce::StringArray { "64", "128", "256", "512", "1K", "2K", "4K", "8K", "16K" },
        defaultStaticBlockChoice));
    layout.add (std::make_unique<juce::AudioParameterChoice> (
        juce::ParameterID { "staticProcessing", 1 }, "Static Processing",
        juce::StringArray { "Uniform", "Non-Uniform" }, 0));
    for (int stage = 0; stage < 2; ++stage)
    {
        const auto prefix = "conv" + juce::String (stage + 1);
        layout.add (std::make_unique<juce::AudioParameterChoice> (
            juce::ParameterID { prefix + "Mode", 1 }, prefix + " Mode",
            juce::StringArray { "Static", "Dynamic" }, 0));
        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { prefix + "Decay", 1 }, prefix + " Decay",
            juce::NormalisableRange<float> { 0.0f, 1.0f, 0.001f }, 1.0f));
        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { prefix + "BandFreq", 1 }, prefix + " Band Freq",
            bandFrequencyRange(), 1000.0f));
        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { prefix + "BandGain", 1 }, prefix + " Band Gain",
            juce::NormalisableRange<float> { -30.0f, 30.0f, 0.01f }, 0.0f));
        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { prefix + "CompRatio", 1 }, prefix + " Comp Ratio",
            logarithmicCompRatioRange(), 1.0f));
        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { prefix + "WindowBlocks", 1 }, prefix + " Window Size",
            juce::NormalisableRange<float> { 1.0f, 999.0f, 1.0f }, 17.0f));
        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { prefix + "Speed", 1 }, prefix + " Progress",
            juce::NormalisableRange<float> { -4.0f, 4.0f, 0.01f }, 1.0f));
        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { prefix + "Movement", 1 }, prefix + " Scatter",
            juce::NormalisableRange<float> { 0.0f, 1.0f, 0.001f }, 0.0f));
        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { prefix + "Overlap", 1 }, prefix + " Overlap",
            juce::NormalisableRange<float> { 0.0f, 50.0f, 1.0f }, 25.0f));
        layout.add (std::make_unique<juce::AudioParameterBool> (
            juce::ParameterID { prefix + "KeepTails", 1 }, prefix + " Keep Tails", false));
        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { prefix + "Pitch", 1 }, prefix + " Pitch",
            juce::NormalisableRange<float> { -24.0f, 24.0f, 1.0f }, 0.0f));
    }
    return layout;
}

juce::String PkConvAudioProcessor::dynamicParameterId (int stage, const juce::String& control)
{
    const auto mapped = control == "Window" ? juce::String ("WindowBlocks") : control;
    return "conv" + juce::String (stage + 1) + mapped;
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
        const auto previousRate = currentSampleRate;
        const auto nextRate = juce::jlimit (minimumKernelRate, maximumKernelRate, sampleRate);
        auto preserveWindowDuration = hasPreparedAtLeastOnce;
        for (const auto& restored : restoredDynamicWindowCounts)
            preserveWindowDuration = preserveWindowDuration || restored.load (std::memory_order_acquire);
        if (preserveWindowDuration && previousRate > 0.0
            && std::abs (nextRate - previousRate) > 0.01)
        {
            const auto blockChoice = juce::jlimit (0, 8, juce::roundToInt (
                parameters.getRawParameterValue ("blockSize")->load (std::memory_order_relaxed)));
            const auto block = staticBlockSizes[static_cast<size_t> (blockChoice)];
            std::uint64_t budget = 1;
            const auto requested = static_cast<std::uint64_t> (std::floor (nextRate * 2.0));
            while (budget * 2u <= requested) budget *= 2u;
            const auto maximumCount = juce::jlimit (1, 999, static_cast<int> (budget / static_cast<unsigned> (block)));
            for (int stage = 0; stage < 2; ++stage)
            {
                auto* window = parameters.getParameter (dynamicParameterId (stage, "Window"));
                if (window == nullptr) continue;
                const auto count = parameters.getRawParameterValue (dynamicParameterId (stage, "Window"))
                    ->load (std::memory_order_relaxed);
                const auto remapped = juce::jlimit (1, maximumCount,
                    juce::roundToInt (count * nextRate / previousRate));
                window->setValueNotifyingHost (window->convertTo0to1 (static_cast<float> (remapped)));
            }
        }
        currentSampleRate = nextRate;
        activeSampleRateForUI.store (nextRate, std::memory_order_relaxed);
        hasPreparedAtLeastOnce = true;
        auditionStage = -1;
        for (auto& requested : auditionRequested) requested.store (false, std::memory_order_release);
        maximumBlockSize = juce::jmax (1, samplesPerBlock);
        activeChannels = juce::jlimit (1, 2, getTotalNumOutputChannels());
        dryBuffer.setSize (activeChannels, maximumBlockSize, false, true, true);
        dryAlignedBuffer.setSize (activeChannels, maximumBlockSize, false, true, true);
        stageOldBuffer.setSize (activeChannels, maximumBlockSize, false, true, true);
        stageNewBuffer.setSize (activeChannels, maximumBlockSize, false, true, true);
        parallelStageOneBuffer.setSize (activeChannels, maximumBlockSize, false, true, true);
        const auto latencyBufferSize = static_cast<size_t> (32768 + maximumBlockSize + 1);
        dryLatencyDelay.assign (latencyBufferSize, { 0.0f, 0.0f });
        dryLatencyDelayIndex = 0;
        for (size_t stage = 0; stage < parallelLatencyDelays.size(); ++stage)
        {
            parallelLatencyDelays[stage].assign (latencyBufferSize, { 0.0f, 0.0f });
            parallelLatencyDelayIndices[stage] = 0;
        }
        routingMode = juce::jlimit (0, 1, juce::roundToInt (
            parameters.getRawParameterValue ("routing")->load (std::memory_order_relaxed)));
        routingTarget = routingMode;
        routingFadePhase = routingFadeProgress = 0;
        wetDrySmoother.reset (currentSampleRate, 0.02);
        wetDrySmoother.setCurrentAndTargetValue (
            parameters.getRawParameterValue ("wetDry")->load (std::memory_order_relaxed));

        kernelTransitionSamples = juce::jmax (1, juce::roundToInt (currentSampleRate * 0.05));
        const auto historyCapacity = static_cast<std::size_t> (
            juce::jmax (maximumBlockSize + 1,
                juce::roundToInt (currentSampleRate * 1.61) + maximumBlockSize));
        for (auto& history : inputHistory)
            history = std::make_unique<InputHistory> (historyCapacity);
        for (auto& clock : historyWriteClocks)
            clock.store (0, std::memory_order_relaxed);
        processedSampleClock.store (0, std::memory_order_relaxed);
        for (auto& refresh : historyRefreshRequested)
            refresh.store (false, std::memory_order_relaxed);
        for (auto& reset : resetDynamicStateRequested)
            reset.store (true, std::memory_order_release);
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
        for (auto& pending : pendingAuditionPreviews)
            delete pending.exchange (nullptr, std::memory_order_acq_rel);
        for (auto& retired : retiredAuditionPreviews)
            delete retired.exchange (nullptr, std::memory_order_acq_rel);
        for (auto*& preview : activeAuditionPreviews)
        {
            delete preview;
            preview = nullptr;
        }
        for (auto*& preview : deferredAuditionPreviewRetirement)
        {
            delete preview;
            preview = nullptr;
        }
        for (size_t stage = 0; stage < 2; ++stage)
        {
            activeKernelPitch[stage].store (0, std::memory_order_relaxed);
            activeKernelBandFrequency[stage].store (1000.0f, std::memory_order_relaxed);
            activeKernelBandGain[stage].store (0.0f, std::memory_order_relaxed);
            activeKernelDecay[stage].store (1.0f, std::memory_order_relaxed);
            activeKernelShapeReadyAt[stage].store (0, std::memory_order_relaxed);
            activeAuditionPitch[stage].store (0, std::memory_order_relaxed);
            activeAuditionBandFrequency[stage].store (1000.0f, std::memory_order_relaxed);
            activeAuditionBandGain[stage].store (0.0f, std::memory_order_relaxed);
            activeAuditionDecay[stage].store (1.0f, std::memory_order_relaxed);
        }
        for (auto*& active : activeEngines)
        {
            delete active;
            active = nullptr;
        }
        for (auto& blockSize : activeStaticBlockSizes)
            blockSize.store (0, std::memory_order_release);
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

bool PkConvAudioProcessor::payloadHasConvolver (const InstallPayload* payload) const noexcept
{
    if (payload == nullptr)
        return false;
    if (payload->engine != nullptr)
        return true;
    if (payload->slicedUniformEngine != nullptr)
        return true;
    if (payload->slicedTailEngine != nullptr)
        return true;
    for (const auto& engine : payload->sectionEngines)
        if (engine != nullptr)
            return true;
    return false;
}

void PkConvAudioProcessor::processPayload (InstallPayload& payload, juce::AudioBuffer<float>& buffer,
                                          int offset, int numSamples, int channels) noexcept
{
    if (payload.sectionCount == 0)
    {
        if (payload.slicedUniformEngine != nullptr)
            payload.slicedUniformEngine->process (buffer, offset, numSamples);
        else if (payload.engine != nullptr)
        {
            auto block = juce::dsp::AudioBlock<float> (buffer)
                .getSubBlock (static_cast<size_t> (offset), static_cast<size_t> (numSamples))
                .getSubsetChannelBlock (0, static_cast<size_t> (channels));
            const juce::dsp::ProcessContextReplacing<float> context (block);
            payload.engine->process (context);
        }
        return;
    }

    payload.sectionSum.clear (0, numSamples);
    for (int section = 0; section < payload.sectionCount; ++section)
    {
        const auto index = static_cast<size_t> (section);
        auto& sectionBuffer = payload.sectionBuffers[index];
        for (int channel = 0; channel < channels; ++channel)
            sectionBuffer.copyFrom (channel, 0, buffer, channel, offset, numSamples);
        if (payload.slicedTailEngine != nullptr && index == static_cast<size_t> (payload.sectionCount - 1))
            payload.slicedTailEngine->process (sectionBuffer, 0, numSamples);
        else
        {
            auto& engine = payload.sectionEngines[index];
            auto block = juce::dsp::AudioBlock<float> (sectionBuffer)
                .getSubBlock (0, static_cast<size_t> (numSamples))
                .getSubsetChannelBlock (0, static_cast<size_t> (channels));
            const juce::dsp::ProcessContextReplacing<float> context (block);
            engine->process (context);
        }

        auto& delay = payload.sectionDelayBuffers[index];
        auto& delayIndex = payload.sectionDelayIndices[index];
        for (int sample = 0; sample < numSamples; ++sample)
        {
            auto left = sectionBuffer.getSample (0, sample);
            auto right = channels > 1 ? sectionBuffer.getSample (1, sample) : left;
            if (! delay.empty())
            {
                auto& delayed = delay[delayIndex];
                const auto delayedLeft = delayed[0];
                const auto delayedRight = delayed[1];
                delayed = { left, right };
                left = delayedLeft;
                right = delayedRight;
                delayIndex = (delayIndex + 1) % delay.size();
            }
            payload.sectionSum.addSample (0, sample, left);
            if (channels > 1)
                payload.sectionSum.addSample (1, sample, right);
        }
    }

    for (int channel = 0; channel < channels; ++channel)
        buffer.copyFrom (channel, offset, payload.sectionSum, channel, 0, numSamples);
}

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

void PkConvAudioProcessor::renderAuditionBlock (juce::AudioBuffer<float>& buffer, int offset,
                                                int numSamples, int channels) noexcept
{
    if (auditionStage < 0)
        return;

    const auto renderStage = auditionStage;
    auto* preview = activeAuditionPreviews[static_cast<size_t> (renderStage)];
    if (preview == nullptr || preview->auditionSamples == nullptr
        || preview->auditionSamples->getNumSamples() <= 0)
        return;

    const auto& audition = *preview->auditionSamples;
    const auto total = audition.getNumSamples();
    const auto count = audition.getNumChannels();
    auto position = auditionHead[static_cast<size_t> (renderStage)].load (std::memory_order_relaxed)
        * currentSampleRate;
    const auto home = auditionHome[static_cast<size_t> (renderStage)].load (std::memory_order_relaxed);
    for (int sample = 0; sample < numSamples; ++sample)
    {
        if (position >= total)
        {
            position = total;
            auditionRequested[static_cast<size_t> (renderStage)].store (false, std::memory_order_release);
            auditionStage = -1;
            break;
        }
        const auto frame = static_cast<int> (position);
        const auto next = juce::jmin (total - 1, frame + 1);
        const auto fraction = static_cast<float> (position - frame);
        const auto fadeIn = juce::jmin (1.0f, static_cast<float> ((position - home * currentSampleRate) / 128.0));
        const auto fadeOut = juce::jmin (1.0f, static_cast<float> ((total - position) / 128.0));
        auto gain = juce::jlimit (0.0f, 1.0f, juce::jmin (fadeIn, fadeOut));
        auto fadeCompleted = false;
        if (auditionFadeOutRemaining > 0)
        {
            gain *= static_cast<float> (auditionFadeOutRemaining) / 128.0f;
            --auditionFadeOutRemaining;
            if (auditionFadeOutRemaining == 0)
            {
                fadeCompleted = true;
                auditionStage = auditionPendingStage;
                auditionPendingStage = -1;
                if (auditionStage >= 0)
                {
                    const auto nextStage = static_cast<size_t> (auditionStage);
                    auditionHead[nextStage].store (auditionHome[nextStage].load (std::memory_order_acquire),
                                                   std::memory_order_release);
                }
            }
        }
        const auto left0 = audition.getSample (0, frame);
        const auto left1 = audition.getSample (0, next);
        const auto left = (left0 + fraction * (left1 - left0)) * gain * preview->auditionGain;
        const auto right0 = count > 1 ? audition.getSample (1, frame) : left0;
        const auto right1 = count > 1 ? audition.getSample (1, next) : left1;
        const auto right = (right0 + fraction * (right1 - right0)) * gain * preview->auditionGain;
        buffer.setSample (0, offset + sample, left);
        if (channels > 1)
            buffer.setSample (1, offset + sample, right);
        position += 1.0;
        if (fadeCompleted)
            break;
    }
    auditionHead[static_cast<size_t> (renderStage)].store (position / currentSampleRate,
                                                           std::memory_order_release);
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
        if (deferredAuditionPreviewRetirement[index] != nullptr)
        {
            InstallPayload* expected = nullptr;
            if (retiredAuditionPreviews[index].compare_exchange_strong (
                    expected, deferredAuditionPreviewRetirement[index],
                    std::memory_order_release, std::memory_order_relaxed))
                deferredAuditionPreviewRetirement[index] = nullptr;
        }
        if (auto* newPreview = pendingAuditionPreviews[index].exchange (
                nullptr, std::memory_order_acq_rel))
        {
            auto* oldPreview = activeAuditionPreviews[index];
            activeAuditionPreviews[index] = newPreview;
            activeAuditionPitch[index].store (newPreview->processedPitch, std::memory_order_release);
            activeAuditionBandFrequency[index].store (newPreview->processedBandFrequency,
                                                       std::memory_order_release);
            activeAuditionBandGain[index].store (newPreview->processedBandGain, std::memory_order_release);
            activeAuditionDecay[index].store (newPreview->processedDecay, std::memory_order_release);
            if (oldPreview != nullptr)
            {
                InstallPayload* expected = nullptr;
                if (! retiredAuditionPreviews[index].compare_exchange_strong (
                        expected, oldPreview, std::memory_order_release, std::memory_order_relaxed))
                    deferredAuditionPreviewRetirement[index] = oldPreview;
            }
        }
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
                if (payload->clear)
                {
                    if (auto* pendingPreview = pendingAuditionPreviews[index].exchange (
                            nullptr, std::memory_order_acq_rel))
                    {
                        InstallPayload* expectedPreview = nullptr;
                        if (! retiredAuditionPreviews[index].compare_exchange_strong (
                                expectedPreview, pendingPreview, std::memory_order_release,
                                std::memory_order_relaxed))
                            deferredAuditionPreviewRetirement[index] = pendingPreview;
                    }
                    auto* oldPreview = activeAuditionPreviews[index];
                    activeAuditionPreviews[index] = nullptr;
                    activeAuditionPitch[index].store (0, std::memory_order_release);
                    activeAuditionBandFrequency[index].store (1000.0f, std::memory_order_release);
                    activeAuditionBandGain[index].store (0.0f, std::memory_order_release);
                    activeAuditionDecay[index].store (1.0f, std::memory_order_release);
                    if (oldPreview != nullptr)
                    {
                        InstallPayload* expectedPreview = nullptr;
                        if (! retiredAuditionPreviews[index].compare_exchange_strong (
                                expectedPreview, oldPreview, std::memory_order_release,
                                std::memory_order_relaxed))
                            deferredAuditionPreviewRetirement[index] = oldPreview;
                    }
                }
                if (payload->requestVersion != 0
                    && payload->requestVersion != kernelRequestVersions[index].load (std::memory_order_acquire))
                {
                    retirePayloadFromAudioThread (stage, payload);
                    outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
                    continue;
                }
                const auto selectedStaticProcessing = juce::roundToInt (
                    parameters.getRawParameterValue ("staticProcessing")->load (std::memory_order_relaxed));
                const auto selectedBlockSize = staticBlockSizeFromChoice (
                    parameters.getRawParameterValue ("blockSize")->load (std::memory_order_relaxed));
                if (payload->directStaticBlockSwitch
                    && (selectedStaticProcessing != (payload->nonUniformStatic ? 1 : 0)
                        || (! payload->nonUniformStatic && payload->staticBlockSize != selectedBlockSize)
                        || juce::roundToInt (parameters.getRawParameterValue (
                               dynamicParameterId (stage, "Mode"))->load (std::memory_order_relaxed)) != 0))
                {
                    retirePayloadFromAudioThread (stage, payload);
                    outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
                    continue;
                }
                const auto historyNow = historyWriteClocks[index].load (std::memory_order_acquire);
                const auto needsHistorySync = (payload->dynamic && ! payload->dynamicKeepTails)
                    || payload->warmedFromHistory;
                const auto caughtUp = ! needsHistorySync || (historyNow >= payload->historyEndSample
                    && historyNow - payload->historyEndSample <= static_cast<std::uint64_t> (maximumBlockSize));
                if (! caughtUp)
                {
                    historyRefreshRequested[index].store (true, std::memory_order_release);
                    retirePayloadFromAudioThread (stage, payload);
                    outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
                    continue;
                }
                previousEngines[index] = activeEngines[index];
                activeEngines[index] = payload;
                if (! payload->preserveAuditionTransport)
                {
                    auditionRequested[index].store (false, std::memory_order_release);
                    if (! payload->restoreAuditionHome || payload->clear || payload->auditionSamples == nullptr
                        || payload->auditionSamples->getNumSamples() == 0)
                        auditionHome[index].store (0.0, std::memory_order_release);
                    auditionHead[index].store (payload->clear || payload->auditionSamples == nullptr
                        || payload->auditionSamples->getNumSamples() == 0
                        ? 0.0 : auditionHome[index].load (std::memory_order_acquire), std::memory_order_release);
                    if (auditionStage == stage)
                        auditionStage = -1;
                }
                activeDynamicStarts[index].store (payload->dynamic ? payload->dynamicStartSample : -1,
                                                  std::memory_order_release);
                activeStaticBlockSizes[index].store (payload->staticLatencySamples,
                                                     std::memory_order_release);
                activeDynamicLengths[index].store (payload->dynamic ? payload->dynamicKernelFrames : 0,
                                                   std::memory_order_release);
                transitionActive[index] = ! payload->directStaticBlockSwitch
                    && (! payload->dynamic || payload->dynamicFadeFrames > 0);
                transitionProgress[index] = 0;
                transitionLengths[index] = payload->shapingEdit
                    ? juce::jmax (1, juce::roundToInt (currentSampleRate * 0.002))
                    : payload->dynamic
                    ? previousEngines[index] != nullptr && previousEngines[index]->dynamic
                        ? payload->dynamicFadeFrames
                        : juce::jmax (1, juce::roundToInt (currentSampleRate * dynamicOutputCrossfadeSeconds))
                    : transitionActive[index]
                    ? payload->dynamic
                        || (previousEngines[index] != nullptr && previousEngines[index]->dynamic)
                        ? juce::jmax (1, juce::roundToInt (currentSampleRate * dynamicOutputCrossfadeSeconds))
                        : kernelTransitionSamples
                    : 0;
                activeKernelPitch[index].store (payload->clear ? 0 : payload->processedPitch,
                                                std::memory_order_release);
                activeKernelBandFrequency[index].store (payload->clear
                    ? 1000.0f : payload->processedBandFrequency, std::memory_order_release);
                activeKernelBandGain[index].store (payload->clear
                    ? 0.0f : payload->processedBandGain, std::memory_order_release);
                activeKernelDecay[index].store (payload->clear
                    ? 1.0f : payload->processedDecay, std::memory_order_release);
                activeKernelShapeReadyAt[index].store (
                    processedSampleClock.load (std::memory_order_relaxed)
                        + static_cast<std::uint64_t> (juce::jmax (0, transitionLengths[index])),
                    std::memory_order_release);
                if (payload->directStaticBlockSwitch && previousEngines[index] != nullptr)
                {
                    retirePayloadFromAudioThread (stage, previousEngines[index]);
                    previousEngines[index] = nullptr;
                }
                outstandingRequests.fetch_sub (1, std::memory_order_relaxed);
            }
        }
    }

    const auto channels = juce::jmin (buffer.getNumChannels(), activeChannels);
    const auto samples = buffer.getNumSamples();
    if (channels <= 0 || samples <= 0 || dryBuffer.getNumSamples() <= 0)
    {
        updateDspLoad (start, samples);
        return;
    }

    const auto activeConvolutionLatencyForRouting = [this] (int route)
    {
        auto serialLatency = 0;
        auto parallelLatency = 0;
        for (const auto& blockSize : activeStaticBlockSizes)
        {
            const auto activeBlockSize = blockSize.load (std::memory_order_acquire);
            serialLatency += activeBlockSize;
            parallelLatency = juce::jmax (parallelLatency, activeBlockSize);
        }
        return route == 0 ? serialLatency : parallelLatency;
    };
    const auto pluginEnabled = parameters.getRawParameterValue ("pluginOn")->load (
        std::memory_order_relaxed) >= 0.5f;
    auto auditionNeedsProcessing = auditionStage >= 0 || auditionPendingStage >= 0;
    for (const auto& requested : auditionRequested)
        auditionNeedsProcessing = auditionNeedsProcessing || requested.load (std::memory_order_acquire);
    if (! pluginEnabled && activeConvolutionLatencyForRouting (routingMode) == 0
        && ! auditionNeedsProcessing)
    {
        updateDspLoad (start, samples);
        return;
    }

    for (int stage = 0; stage < 2; ++stage)
    {
        const auto i = static_cast<size_t> (stage);
        const auto command = auditionCommandVersion[i].load (std::memory_order_acquire);
        if (command != auditionSeenCommand[i])
        {
            auditionSeenCommand[i] = command;
            if (auditionRequested[i].load (std::memory_order_acquire)
                && activeAuditionPreviews[i] != nullptr
                && activeAuditionPreviews[i]->auditionSamples != nullptr
                && activeAuditionPreviews[i]->auditionSamples->getNumSamples() > 0)
            {
                if (auditionStage >= 0 && auditionStage != stage)
                {
                    auditionRequested[static_cast<size_t> (auditionStage)].store (false, std::memory_order_release);
                    auditionPendingStage = stage;
                    auditionFadeOutRemaining = 128;
                }
                else if (auditionStage < 0)
                    auditionStage = stage;
            }
            else if (auditionStage == stage)
                auditionFadeOutRemaining = 128;
            else if (auditionPendingStage == stage)
                auditionPendingStage = -1;
        }
    }

    wetDrySmoother.setTargetValue (
        parameters.getRawParameterValue ("wetDry")->load (std::memory_order_relaxed));
    for (int offset = 0; offset < samples; offset += dryBuffer.getNumSamples())
    {
        const auto chunkSize = juce::jmin (dryBuffer.getNumSamples(), samples - offset);
        for (int channel = 0; channel < channels; ++channel)
            dryBuffer.copyFrom (channel, 0, buffer, channel, offset, chunkSize);

        const auto dryDelay = juce::jlimit (0, static_cast<int> (dryLatencyDelay.size()) - 1,
            activeConvolutionLatencyForRouting (routingMode));
        for (int sample = 0; sample < chunkSize; ++sample)
        {
            const auto writeIndex = dryLatencyDelayIndex;
            auto& delayedFrame = dryLatencyDelay[writeIndex];
            delayedFrame[0] = dryBuffer.getSample (0, sample);
            delayedFrame[1] = channels > 1 ? dryBuffer.getSample (1, sample) : delayedFrame[0];
            const auto readIndex = (writeIndex + dryLatencyDelay.size()
                - static_cast<size_t> (dryDelay)) % dryLatencyDelay.size();
            dryAlignedBuffer.setSample (0, sample, dryLatencyDelay[readIndex][0]);
            if (channels > 1)
                dryAlignedBuffer.setSample (1, sample, dryLatencyDelay[readIndex][1]);
            dryLatencyDelayIndex = (writeIndex + 1) % dryLatencyDelay.size();
        }

        if (! pluginEnabled)
        {
            for (int channel = 0; channel < channels; ++channel)
                buffer.copyFrom (channel, offset, dryAlignedBuffer, channel, 0, chunkSize);
            processLimiter (buffer, offset, chunkSize);
            renderAuditionBlock (buffer, offset, chunkSize, channels);
            continue;
        }

        const auto routeRequested = juce::jlimit (0, 1, juce::roundToInt (
            parameters.getRawParameterValue ("routing")->load (std::memory_order_relaxed)));
        if (routingFadePhase == 0 && routeRequested != routingMode)
        {
            routingTarget = routeRequested;
            routingFadePhase = 1;
            routingFadeProgress = 0;
        }
        else if (routingFadePhase == 1)
            routingTarget = routeRequested;

        const auto chunkRouting = routingMode;
        const auto routeFadeLength = juce::jmax (1, juce::roundToInt (currentSampleRate * 0.01));
        bool routeSwitchedThisChunk = false;
        const auto processStage = [&] (int stage)
        {
            const auto index = static_cast<size_t> (stage);
            const auto blockClock = processedSampleClock.load (std::memory_order_relaxed)
                + static_cast<std::uint64_t> (offset);
            const auto ratioId = "conv" + juce::String (stage + 1) + "CompRatio";
            const auto ratio = parameters.getRawParameterValue (ratioId)->load (std::memory_order_relaxed);
            const auto compress = [&] (int bufferOffset, int count)
            {
                if (ratio <= 1.0001f)
                    return;
                const auto attack = static_cast<float> (std::exp (-1.0 / (currentSampleRate * 0.005)));
                const auto release = static_cast<float> (std::exp (-1.0 / (currentSampleRate * 0.1)));
                auto& envelope = compressorEnvelope[index];
                for (int n = 0; n < count; ++n)
                {
                    auto peak = std::abs (buffer.getSample (0, bufferOffset + n));
                    if (channels > 1)
                        peak = juce::jmax (peak, std::abs (buffer.getSample (1, bufferOffset + n)));
                    const auto coefficient = peak > envelope ? attack : release;
                    envelope = coefficient * envelope + (1.0f - coefficient) * peak;
                    const auto levelDb = 20.0f * std::log10 (juce::jmax (1.0e-8f, envelope));
                    constexpr float thresholdDb = -24.0f;
                    constexpr float kneeDb = 6.0f;
                    float outputDb = levelDb;
                    const auto over = levelDb - thresholdDb;
                    if (over > kneeDb * 0.5f)
                        outputDb = thresholdDb + over / ratio;
                    else if (over > -kneeDb * 0.5f)
                    {
                        const auto x = over + kneeDb * 0.5f;
                        outputDb += (1.0f / ratio - 1.0f) * x * x / (2.0f * kneeDb);
                    }
                    const auto gain = std::pow (10.0f, (outputDb - levelDb) / 20.0f);
                    for (int channel = 0; channel < channels; ++channel)
                        buffer.setSample (channel, bufferOffset + n,
                                          buffer.getSample (channel, bufferOffset + n) * gain);
                }
            };
            for (int sample = 0; sample < chunkSize; ++sample)
            {
                const auto left = buffer.getSample (0, offset + sample);
                const auto right = channels > 1 ? buffer.getSample (1, offset + sample) : left;
                inputHistory[index]->write (blockClock + static_cast<std::uint64_t> (sample), left, right);
            }
            historyWriteClocks[index].store (blockClock + static_cast<std::uint64_t> (chunkSize),
                                             std::memory_order_release);
            if (! transitionActive[index])
            {
                auto* active = activeEngines[index];
                if (payloadHasConvolver (active))
                {
                    processPayload (*active, buffer, offset, chunkSize, channels);
                    compress (offset, chunkSize);
                }
                return;
            }

            for (int channel = 0; channel < channels; ++channel)
            {
                stageOldBuffer.copyFrom (channel, 0, buffer, channel, offset, chunkSize);
                stageNewBuffer.copyFrom (channel, 0, buffer, channel, offset, chunkSize);
            }

            auto* oldEngine = previousEngines[index];
            auto* newEngine = activeEngines[index];
            if (payloadHasConvolver (oldEngine))
                processPayload (*oldEngine, stageOldBuffer, 0, chunkSize, channels);
            if (payloadHasConvolver (newEngine))
                processPayload (*newEngine, stageNewBuffer, 0, chunkSize, channels);

            for (int sample = 0; sample < chunkSize; ++sample)
            {
                const auto alpha = juce::jmin (1.0f,
                    static_cast<float> (transitionProgress[index])
                        / static_cast<float> (juce::jmax (1, transitionLengths[index])));
                for (int channel = 0; channel < channels; ++channel)
                {
                    const auto oldValue = stageOldBuffer.getSample (channel, sample);
                    const auto newValue = stageNewBuffer.getSample (channel, sample);
                    buffer.setSample (channel, offset + sample,
                                      oldValue + alpha * (newValue - oldValue));
                }
                if (transitionProgress[index] < transitionLengths[index])
                    ++transitionProgress[index];
                if (transitionProgress[index] >= transitionLengths[index])
                    transitionActive[index] = false;
            }
            compress (offset, chunkSize);

        };

        if (chunkRouting == 0)
        {
            processStage (0);
            processStage (1);
        }
        else
        {
            const auto isActiveStatic = [this] (int stage)
            {
                const auto* payload = activeEngines[static_cast<size_t> (stage)];
                return payloadHasConvolver (payload) && ! payload->dynamic;
            };
            const auto selectedParallelDelay = juce::jmax (
                activeStaticBlockSizes[0].load (std::memory_order_acquire),
                activeStaticBlockSizes[1].load (std::memory_order_acquire));
            for (int stage = 0; stage < 2; ++stage)
            {
                for (int channel = 0; channel < channels; ++channel)
                    buffer.copyFrom (channel, offset, dryBuffer, channel, 0, chunkSize);
                processStage (stage);
                const auto otherStage = 1 - stage;
                const auto* current = activeEngines[static_cast<size_t> (stage)];
                const auto currentLatency = activeStaticBlockSizes[static_cast<size_t> (stage)]
                                                .load (std::memory_order_acquire);
                const auto delaySamples = selectedParallelDelay - currentLatency;
                if (delaySamples > 0 && current != nullptr && isActiveStatic (stage)
                    && activeEngines[static_cast<size_t> (otherStage)] != nullptr
                    && activeEngines[static_cast<size_t> (otherStage)]->dynamic)
                {
                    auto& delay = parallelLatencyDelays[static_cast<size_t> (stage)];
                    auto& delayIndex = parallelLatencyDelayIndices[static_cast<size_t> (stage)];
                    for (int sample = 0; sample < chunkSize; ++sample)
                    {
                        const auto writeIndex = delayIndex;
                        delay[writeIndex][0] = buffer.getSample (0, offset + sample);
                        delay[writeIndex][1] = channels > 1
                            ? buffer.getSample (1, offset + sample) : delay[writeIndex][0];
                        const auto readIndex = (writeIndex + delay.size()
                            - static_cast<size_t> (delaySamples)) % delay.size();
                        buffer.setSample (0, offset + sample, delay[readIndex][0]);
                        if (channels > 1)
                            buffer.setSample (1, offset + sample, delay[readIndex][1]);
                        delayIndex = (writeIndex + 1) % delay.size();
                    }
                }
                if (stage == 0)
                    for (int channel = 0; channel < channels; ++channel)
                        parallelStageOneBuffer.copyFrom (channel, 0, buffer, channel, offset, chunkSize);
            }
            const auto hasKernel = [&] (int stage)
            {
                const auto index = static_cast<size_t> (stage);
                return payloadHasConvolver (activeEngines[index])
                    || (transitionActive[index] && previousEngines[index] != nullptr
                        && payloadHasConvolver (previousEngines[index]));
            };
            const auto firstLoaded = hasKernel (0);
            const auto secondLoaded = hasKernel (1);
            for (int channel = 0; channel < channels; ++channel)
                for (int sample = 0; sample < chunkSize; ++sample)
                {
                    const auto first = parallelStageOneBuffer.getSample (channel, sample);
                    const auto second = buffer.getSample (channel, offset + sample);
                    const auto dry = dryBuffer.getSample (channel, sample);
                    const auto combined = firstLoaded && secondLoaded ? 0.5f * (first + second)
                        : firstLoaded ? first : secondLoaded ? second : dry;
                    buffer.setSample (channel, offset + sample, combined);
                }
        }

        for (int sample = 0; sample < chunkSize; ++sample)
        {
            const auto wet = wetDrySmoother.getNextValue();
            auto routeGain = 1.0f;
            if (routingFadePhase == 1)
            {
                routeGain = juce::jmax (0.0f, 1.0f
                    - static_cast<float> (routingFadeProgress) / static_cast<float> (routeFadeLength));
                if (++routingFadeProgress >= routeFadeLength)
                {
                    routingMode = routingTarget;
                    routingFadePhase = 2;
                    routingFadeProgress = 0;
                    routeSwitchedThisChunk = true;
                }
            }
            else if (routingFadePhase == 2 && ! routeSwitchedThisChunk)
            {
                routeGain = juce::jmin (1.0f, static_cast<float> (routingFadeProgress)
                    / static_cast<float> (routeFadeLength));
                if (++routingFadeProgress >= routeFadeLength)
                    routingFadePhase = 0;
            }
            for (int channel = 0; channel < channels; ++channel)
            {
                const auto dry = dryAlignedBuffer.getSample (channel, sample);
                const auto processed = dry + routeGain
                    * (buffer.getSample (channel, offset + sample) - dry);
                buffer.setSample (channel, offset + sample, (1.0f - wet) * dry + wet * processed);
            }
        }
        processLimiter (buffer, offset, chunkSize);
        renderAuditionBlock (buffer, offset, chunkSize, channels);
    }

    processedSampleClock.fetch_add (static_cast<std::uint64_t> (samples), std::memory_order_release);

    updateDspLoad (start, samples);
}

void PkConvAudioProcessor::updateDspLoad (std::chrono::steady_clock::time_point blockStart,
                                          int samples) noexcept
{
    const auto elapsed = std::chrono::duration<double> (
        std::chrono::steady_clock::now() - blockStart).count();
    const auto blockSeconds = static_cast<double> (juce::jmax (0, samples)) / currentSampleRate;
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

void PkConvAudioProcessor::setAuditionHome (int stage, double seconds) noexcept
{
    if (stage < 0 || stage > 1 || ! std::isfinite (seconds)) return;
    const auto data = getKernelDisplayData (stage);
    if (data.durationSeconds <= 0.0) return;
    const auto position = juce::jlimit (0.0, data.durationSeconds, seconds);
    auditionHome[static_cast<size_t> (stage)].store (position, std::memory_order_release);
    if (auditionRequested[static_cast<size_t> (stage)].load (std::memory_order_acquire))
        auditionHead[static_cast<size_t> (stage)].store (position, std::memory_order_release);
}

void PkConvAudioProcessor::playAudition (int stage) noexcept
{
    if (stage < 0 || stage > 1) return;
    auditionRequested[static_cast<size_t> (stage)].store (true, std::memory_order_release);
    auditionHead[static_cast<size_t> (stage)].store (
        auditionHome[static_cast<size_t> (stage)].load (std::memory_order_acquire), std::memory_order_release);
    auditionCommandVersion[static_cast<size_t> (stage)].fetch_add (1, std::memory_order_release);
}

void PkConvAudioProcessor::pauseAudition (int stage) noexcept
{
    if (stage < 0 || stage > 1) return;
    auditionRequested[static_cast<size_t> (stage)].store (false, std::memory_order_release);
    auditionCommandVersion[static_cast<size_t> (stage)].fetch_add (1, std::memory_order_release);
}

double PkConvAudioProcessor::getAuditionHead (int stage) const noexcept
{ return stage >= 0 && stage < 2 ? auditionHead[static_cast<size_t> (stage)].load (std::memory_order_acquire) : 0.0; }
double PkConvAudioProcessor::getAuditionHome (int stage) const noexcept
{ return stage >= 0 && stage < 2 ? auditionHome[static_cast<size_t> (stage)].load (std::memory_order_acquire) : 0.0; }
bool PkConvAudioProcessor::isAuditionPlaying (int stage) const noexcept
{ return stage >= 0 && stage < 2 && auditionRequested[static_cast<size_t> (stage)].load (std::memory_order_acquire); }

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

void PkConvAudioProcessor::enqueueRestoreRequest (int stage, juce::String path)
{
    if (stage < 0 || stage > 1 || kernelWorker == nullptr) return;
    auto request = std::make_unique<LoadRequest>();
    request->stage = stage;
    request->restorePath = true;
    if (path.isEmpty()) request->kind = LoadRequest::Kind::clear;
    else
    {
        request->kind = LoadRequest::Kind::file;
        request->file = juce::File (path);
    }
    kernelWorker->enqueue (std::move (request));
}

juce::String PkConvAudioProcessor::getKernelPath (int stage) const
{
    if (stage < 0 || stage > 1) return {};
    const std::lock_guard<std::mutex> lock (snapshotMutex);
    return kernelPaths[static_cast<size_t> (stage)];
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

bool PkConvAudioProcessor::updateSnapshotFromPayload (const InstallPayload& payload)
{
    KernelSnapshot snapshot;
    snapshot.samples = payload.clear ? juce::AudioBuffer<float>() : juce::AudioBuffer<float> (payload.samples);
    snapshot.filename = payload.clear ? juce::String() : payload.filename;
    snapshot.fullPath = payload.fullPath;
    snapshot.sampleRate = payload.clear ? 0.0 : payload.sampleRate;
    snapshot.maxChannelEnergy = payload.clear ? 0.0 : payload.maxChannelEnergy;
    snapshot.previewBasePeak = payload.clear ? 0.0f : payload.previewBasePeak;
    snapshot.processedPitch = payload.clear ? 0 : payload.processedPitch;
    snapshot.processedBandFrequency = payload.clear ? 1000.0f : payload.processedBandFrequency;
    snapshot.processedBandGain = payload.clear ? 0.0f : payload.processedBandGain;
    snapshot.processedDecay = payload.clear ? 1.0f : payload.processedDecay;
    snapshot.auditionAudio = payload.auditionSamples;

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
    display.decay = snapshot.processedDecay;
    snapshot.displayWaveform = display.waveform;
    snapshot.displaySampleRate = display.sampleRate;
    snapshot.displayChannelCount = display.channelCount;

    const auto stage = static_cast<size_t> (payload.stage);
    const std::lock_guard<std::mutex> lock (snapshotMutex);
    if (kernelRequestVersions[stage].load (std::memory_order_acquire) != payload.requestVersion)
        return false;
    snapshots[stage] = std::move (snapshot);
    displayData[stage] = std::move (display);
    if (! payload.preservePath)
        kernelPaths[stage] = payload.clear && payload.retainPathOnClear ? payload.fullPath
                                                                         : payload.clear ? juce::String() : payload.fullPath;
    if (! payload.clear || ! payload.retainPathOnClear)
        kernelLoadErrors[stage].clear();
    snapshotVersions[stage].fetch_add (1, std::memory_order_release);
    return true;
}

PkConvAudioProcessor::KernelDisplayData PkConvAudioProcessor::getKernelDisplayData (int stage) const
{
    if (stage < 0 || stage > 1)
        return {};
    const std::lock_guard<std::mutex> lock (snapshotMutex);
    return displayData[static_cast<size_t> (stage)];
}

PkConvAudioProcessor::ActiveKernelShape PkConvAudioProcessor::getActiveKernelShape (int stage) const noexcept
{
    if (stage < 0 || stage > 1)
        return {};
    const auto index = static_cast<size_t> (stage);
    const auto readyAt = activeKernelShapeReadyAt[index].load (std::memory_order_acquire);
    const auto current = processedSampleClock.load (std::memory_order_acquire);
    return { activeKernelPitch[index].load (std::memory_order_acquire),
             activeKernelBandFrequency[index].load (std::memory_order_acquire),
             activeKernelBandGain[index].load (std::memory_order_acquire),
             activeKernelDecay[index].load (std::memory_order_acquire),
             readyAt > current ? readyAt - current : 0 };
}

PkConvAudioProcessor::ActiveKernelShape PkConvAudioProcessor::getActiveAuditionKernelShape (int stage) const noexcept
{
    if (stage < 0 || stage > 1)
        return {};
    const auto index = static_cast<size_t> (stage);
    return { activeAuditionPitch[index].load (std::memory_order_acquire),
             activeAuditionBandFrequency[index].load (std::memory_order_acquire),
             activeAuditionBandGain[index].load (std::memory_order_acquire),
             activeAuditionDecay[index].load (std::memory_order_acquire), 0 };
}

juce::String PkConvAudioProcessor::getLastLoadError() const
{
    const std::lock_guard<std::mutex> lock (snapshotMutex);
    return lastLoadError;
}

juce::String PkConvAudioProcessor::getKernelLoadError (int stage) const
{
    if (stage < 0 || stage > 1) return {};
    const std::lock_guard<std::mutex> lock (snapshotMutex);
    return kernelLoadErrors[static_cast<size_t> (stage)];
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

int PkConvAudioProcessor::getDynamicScanPosition (int stage) const noexcept
{
    return stage >= 0 && stage < 2
        ? activeDynamicStarts[static_cast<size_t> (stage)].load (std::memory_order_acquire) : -1;
}

int PkConvAudioProcessor::getDynamicKernelLength (int stage) const noexcept
{
    return stage >= 0 && stage < 2
        ? activeDynamicLengths[static_cast<size_t> (stage)].load (std::memory_order_acquire) : 0;
}

void PkConvAudioProcessor::getStateInformation (juce::MemoryBlock& destinationData)
{
    destinationData.reset();
    juce::MemoryOutputStream output (destinationData, false);
    output.writeString (stateMagic);
    const auto xml = parameters.copyState().createXml();
    output.writeString (xml != nullptr ? xml->toString() : juce::String());

    const std::lock_guard<std::mutex> lock (snapshotMutex);
    for (const auto& path : kernelPaths)
        output.writeString (path);
}

void PkConvAudioProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (data == nullptr || sizeInBytes <= 0)
        return;
    juce::MemoryInputStream input (data, static_cast<size_t> (sizeInBytes), false);
    const auto magic = input.readString();
    const auto isLegacyState = magic == legacyStateMagic;
    const auto isV2State = magic == stateMagicV2;
    if (! isLegacyState && ! isV2State && magic != stateMagic)
        return;

    const auto xmlText = input.readString();
    auto xml = juce::XmlDocument::parse (xmlText);
    if (xml == nullptr)
        return;
    auto state = juce::ValueTree::fromXml (*xml);
    if (! state.isValid() || state.getType() != parameters.state.getType())
        return;
    std::array<juce::String, 2> restoredPaths;
    if (! isLegacyState)
        for (auto& path : restoredPaths)
            path = input.readString();

    const auto oldValue = [&] (const juce::String& id, float fallback)
    {
        for (int child = 0; child < state.getNumChildren(); ++child)
            if (state.getChild (child).getProperty ("id").toString() == id)
                return static_cast<float> (state.getChild (child).getProperty ("value", fallback));
        return fallback;
    };
    if (isV2State)
    {
        const auto blockChoice = juce::jlimit (0, 8, juce::roundToInt (oldValue ("blockSize", defaultStaticBlockChoice)));
        const auto block = staticBlockSizeFromChoice (static_cast<float> (blockChoice));
        for (int stage = 0; stage < 2; ++stage)
        {
            const auto prefix = "conv" + juce::String (stage + 1);
            const auto oldWindow = oldValue (prefix + "Window", 100.0f);
            const auto count = juce::jlimit (1, 999, juce::roundToInt (
                oldWindow * currentSampleRate / (1000.0 * juce::jmax (1, block))));
            for (int child = state.getNumChildren() - 1; child >= 0; --child)
            {
                const auto id = state.getChild (child).getProperty ("id").toString();
                if (id == prefix + "Window")
                    state.removeChild (child, nullptr);
                else if (id == prefix + "Movement")
                {
                    auto parameterState = state.getChild (child);
                    parameterState.setProperty ("value", oldValue (prefix + "Movement", 0.0f) > 0.5f ? 1.0f : 0.0f, nullptr);
                }
            }
            auto windowState = juce::ValueTree { "PARAM" };
            windowState.setProperty ("id", prefix + "WindowBlocks", nullptr);
            windowState.setProperty ("value", static_cast<float> (count), nullptr);
            state.addChild (windowState, -1, nullptr);
            if (juce::roundToInt (oldValue (prefix + "Mode", 0.0f)) == 0)
                for (int child = 0; child < state.getNumChildren(); ++child)
                    if (state.getChild (child).getProperty ("id").toString() == prefix + "Pitch")
                        state.getChild (child).setProperty ("value", 0.0f, nullptr);
        }
    }
    for (int stage = 0; stage < 2; ++stage)
    {
        const auto id = dynamicParameterId (stage, "Window");
        auto found = false;
        for (int child = 0; child < state.getNumChildren(); ++child)
            found = found || state.getChild (child).getProperty ("id").toString() == id;
        restoredDynamicWindowCounts[static_cast<size_t> (stage)].store (found, std::memory_order_release);
    }
    // New controls receive their neutral defaults when absent from an older state.
    const std::array<std::pair<juce::String, float>, 20> parameterDefaults {{
        { "conv1Mode", 0.0f }, { "conv1Decay", 1.0f }, { "conv1BandFreq", 1000.0f },
        { "conv1BandGain", 0.0f }, { "conv1CompRatio", 1.0f }, { "conv1WindowBlocks", 17.0f },
        { "conv1Speed", 1.0f }, { "conv1Movement", 0.0f }, { "conv1Overlap", 25.0f }, { "conv1KeepTails", 0.0f },
        { "conv2Mode", 0.0f }, { "conv2Decay", 1.0f }, { "conv2BandFreq", 1000.0f },
        { "conv2BandGain", 0.0f }, { "conv2CompRatio", 1.0f }, { "conv2WindowBlocks", 17.0f },
        { "conv2Speed", 1.0f }, { "conv2Movement", 0.0f }, { "conv2Overlap", 25.0f }, { "conv2KeepTails", 0.0f }
    }};
    for (const auto& item : parameterDefaults)
    {
        bool found = false;
        for (int child = 0; child < state.getNumChildren(); ++child)
            found = found || state.getChild (child).getProperty ("id").toString() == item.first;
        if (! found)
        {
            juce::ValueTree parameterState { "PARAM" };
            parameterState.setProperty ("id", item.first, nullptr);
            parameterState.setProperty ("value", item.second, nullptr);
            state.addChild (parameterState, -1, nullptr);
        }
    }
    parameters.replaceState (state);
    {
        const std::lock_guard<std::mutex> lock (snapshotMutex);
        for (auto& version : kernelRequestVersions)
            version.fetch_add (1, std::memory_order_acq_rel);
        kernelPaths = restoredPaths;
        lastLoadError.clear();
    }
    for (int stage = 0; stage < 2; ++stage)
    {
        const auto index = static_cast<size_t> (stage);
        auditionRequested[index].store (false, std::memory_order_release);
        auditionHome[index].store (0.0, std::memory_order_release);
        auditionHead[index].store (0.0, std::memory_order_release);
        auditionCommandVersion[index].fetch_add (1, std::memory_order_release);
        enqueueRestoreRequest (stage, restoredPaths[index]);
    }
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

