#pragma once

#include "PluginProcessor.h"

#include <cstdint>
#include <functional>
#include <vector>

namespace PkConvEditorUI
{
struct WaveformTimeTick
{
    std::int64_t value = 0;
    juce::String label;
    double normalizedPosition = 0.0;
    int labelX = 0;
    int labelWidth = 0;
    juce::Justification justification;
};

std::vector<WaveformTimeTick> makeWaveformTimeTicks (double durationSeconds,
                                                     int plotX, int plotWidth,
                                                     const juce::Font& labelFont);
}

class PkConvLookAndFeel final : public juce::LookAndFeel_V4
{
public:
    PkConvLookAndFeel();
    juce::Font getTextButtonFont (juce::TextButton&, int buttonHeight) override;
    juce::Font getComboBoxFont (juce::ComboBox&) override;
    void drawButtonBackground (juce::Graphics&, juce::Button&, const juce::Colour&,
                               bool highlighted, bool down) override;
    void drawComboBox (juce::Graphics&, int width, int height, bool isButtonDown,
                       int buttonX, int buttonY, int buttonW, int buttonH,
                       juce::ComboBox&) override;
    void drawGroupComponentOutline (juce::Graphics&, int width, int height,
                                   const juce::String&, const juce::Justification&,
                                   juce::GroupComponent&) override;
    void drawToggleButton (juce::Graphics&, juce::ToggleButton&, bool highlighted, bool down) override;
    void drawLinearSlider (juce::Graphics&, int x, int y, int width, int height,
                           float sliderPosition, float minSliderPosition, float maxSliderPosition,
                           juce::Slider::SliderStyle, juce::Slider&) override;
};

class KernelAuditionButton final : public juce::Component
{
public:
    std::function<void()> onClick;
    void setPlaying (bool playingIn);
    void paint (juce::Graphics& graphics) override;
    void mouseUp (const juce::MouseEvent& event) override;

private:
    bool playing = false;
};

class KernelDropGroup final : public juce::GroupComponent,
                              public juce::FileDragAndDropTarget
{
public:
    std::function<void (const juce::File&)> onFileDropped;
    bool isInterestedInFileDrag (const juce::StringArray& files) override;
    void fileDragEnter (const juce::StringArray& files, int x, int y) override;
    void fileDragExit (const juce::StringArray& files) override;
    void filesDropped (const juce::StringArray& files, int x, int y) override;
    void paint (juce::Graphics& graphics) override;
    bool isFileDropHighlighted() const noexcept { return fileDropHighlighted; }

private:
    bool fileDropHighlighted = false;
};

class KernelWaveform final : public juce::Component
{
public:
    KernelWaveform (juce::String titleIn, int stageIn, PkConvAudioProcessor& processorIn);
    void setData (PkConvAudioProcessor::KernelDisplayData dataIn, juce::String loadErrorIn);
    void setDecay (float decayValue);
    void setBandEq (float centreFrequency, float gainDb);
    float getDecay() const noexcept { return decay; }
    void paint (juce::Graphics& graphics) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent& event) override;

private:
    juce::String title;
    juce::String loadError;
    PkConvAudioProcessor::KernelDisplayData data;
    float decay = 1.0f;
    float bandCentreFrequency = 1000.0f;
    float bandGainDb = 0.0f;
    int stage = 0;
    PkConvAudioProcessor& processor;
    KernelAuditionButton auditionButton;
};

class SliderTouchListener final : public juce::MouseListener
{
public:
    std::function<void (juce::Slider*)> onSliderTouched;
    void mouseDown (const juce::MouseEvent& event) override;
};

class PkConvAudioProcessorEditor final : public juce::AudioProcessorEditor,
                                         private juce::Timer
{
public:
    explicit PkConvAudioProcessorEditor (PkConvAudioProcessor& processor);
    ~PkConvAudioProcessorEditor() override;
    void paint (juce::Graphics& graphics) override;
    void resized() override;

private:
    void timerCallback() override;
    bool keyPressed (const juce::KeyPress& key) override;
    void showKernelChooser (int stage);
    void updateStageDisplay (int stage);
    void updateDynamicControls (int stage);
    void updateRoutingControls();
    void updateStaticProcessingControls();
    void updateBlockSizeEnabledState();
    void updateControlValueDisplay (int stage, int control);
    int maximumWindowCount() const noexcept;
    int defaultWindowCount() const noexcept;
    void loadKernelFile (int stage, const juce::File& file);
    static juce::ApplicationProperties& getApplicationProperties();
    static juce::File getRememberedKernelFolder();
    static void rememberKernelFolder (const juce::File& folder);

    PkConvAudioProcessor& audioProcessor;
    PkConvLookAndFeel lookAndFeel;
    juce::Label titleLabel;
    juce::Label descriptionLabel;
    juce::Label buildTimestampLabel;
    juce::ToggleButton pluginOnToggle { "Plugin On" };
    juce::Slider wetDrySlider;
    juce::ComboBox blockSizeSelector;
    juce::Label wetDryLabel;
    juce::Label wetDryValue;
    juce::Label blockSizeLabel;
    juce::Label dspLoadLabel;
    juce::Label configurationLabel;
    juce::Label blockProcessingLabel;
    std::array<juce::TextButton, 2> staticProcessingButtons { juce::TextButton { "Uniform" },
                                                               juce::TextButton { "Non-Uniform" } };
    std::array<juce::TextButton, 2> routingButtons { juce::TextButton { "Serial" },
                                                     juce::TextButton { "Parallel" } };
    juce::AudioProcessorValueTreeState::ButtonAttachment pluginOnAttachment;
    juce::AudioProcessorValueTreeState::SliderAttachment wetDryAttachment;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> blockSizeAttachment;
    std::array<KernelDropGroup, 2> stageGroups;
    std::array<juce::TextButton, 2> loadButtons { juce::TextButton { "Load Kernel" },
                                                  juce::TextButton { "Load Kernel" } };
    std::array<juce::TextButton, 2> clearButtons { juce::TextButton { "Clear Kernel" },
                                                   juce::TextButton { "Clear Kernel" } };
    std::array<juce::Label, 2> filenameLabels;
    std::array<std::unique_ptr<KernelWaveform>, 2> waveforms;
    std::array<juce::Label, 2> convolutionTypeLabels;
    std::array<std::array<juce::TextButton, 2>, 2> convolutionTypeButtons;
    std::array<std::array<juce::Label, 10>, 2> controlValueLabels;
    std::array<std::array<juce::Label, 10>, 2> controlSliderLabels;
    std::array<std::array<juce::Slider, 10>, 2> controlSliders;
    std::array<juce::Label, 2> keepTailsLabels;
    std::array<juce::ToggleButton, 2> keepTailsButtons { juce::ToggleButton {},
                                                         juce::ToggleButton {} };
    std::array<std::unique_ptr<juce::FileChooser>, 2> fileChoosers;
    juce::String lastShownError;
    bool syncingDynamicControls = false;
    juce::Slider* lastTouchedSlider = nullptr;
    SliderTouchListener sliderTouchListener;
};

