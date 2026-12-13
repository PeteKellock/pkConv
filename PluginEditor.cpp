#include "PluginEditor.h"
#include "BuildTimestamp.h"

#include <cmath>

namespace
{
const juce::Colour backgroundColour { 0xff303234 };
const juce::Colour panelColour { 0xff252728 };
const juce::Colour borderColour { 0xff4a4d50 };
const juce::Colour accentColour { 0xff438fee };
const juce::Colour primaryTextColour { 0xfff2f2f2 };
const juce::Colour secondaryTextColour { 0xffb4b7ba };
const juce::Colour inactiveTrackColour { 0xff50545a };

juce::Font uiFont (float referenceHeight, bool bold = false)
{
    return juce::Font (juce::FontOptions (juce::jmax (8.0f, referenceHeight * 0.6f))
                           .withStyle (bold ? "Bold" : "Regular"));
}

void configureLabel (juce::Label& label, const juce::String& text, float referenceHeight,
                     juce::Colour colour = primaryTextColour, bool bold = false)
{
    label.setText (text, juce::dontSendNotification);
    label.setFont (uiFont (referenceHeight, bold));
    label.setColour (juce::Label::textColourId, colour);
    label.setBorderSize ({ 0, 0, 0, 0 });
    label.setJustificationType (juce::Justification::centredLeft);
}

juce::String fitFilename (const juce::String& filename, const juce::Font& font, float width)
{
    const auto ellipsis = juce::String::fromUTF8 ("…");
    if (juce::GlyphArrangement::getStringWidth (font, filename) <= width)
        return filename;
    auto shortened = filename;
    while (shortened.isNotEmpty()
           && juce::GlyphArrangement::getStringWidth (font, shortened + ellipsis) > width)
        shortened = shortened.dropLastCharacters (1);
    return shortened.isEmpty() ? juce::String() : shortened + ellipsis;
}
}

PkConvLookAndFeel::PkConvLookAndFeel()
{
    setColour (juce::ResizableWindow::backgroundColourId, backgroundColour);
    setColour (juce::Slider::thumbColourId, juce::Colour (0xffe1e4e8));
    setColour (juce::Slider::trackColourId, accentColour);
    setColour (juce::Slider::backgroundColourId, inactiveTrackColour);
    setColour (juce::TextButton::buttonColourId, juce::Colour (0xff51555a));
    setColour (juce::TextButton::buttonOnColourId, accentColour);
    setColour (juce::TextButton::textColourOffId, primaryTextColour);
    setColour (juce::TextButton::textColourOnId, primaryTextColour);
    setColour (juce::GroupComponent::outlineColourId, borderColour);
    setColour (juce::GroupComponent::textColourId, primaryTextColour);
    setColour (juce::ToggleButton::textColourId, primaryTextColour);
}

juce::Font PkConvLookAndFeel::getTextButtonFont (juce::TextButton&, int buttonHeight)
{
    juce::ignoreUnused (buttonHeight);
    return uiFont (19.0f);
}

void PkConvLookAndFeel::drawButtonBackground (juce::Graphics& g, juce::Button& button,
                                               const juce::Colour& background,
                                               bool highlighted, bool down)
{
    auto colour = background;
    if (down)
        colour = colour.brighter (0.16f);
    else if (highlighted)
        colour = colour.brighter (0.08f);
    const auto bounds = button.getLocalBounds().toFloat().reduced (0.6f);
    g.setColour (colour);
    g.fillRoundedRectangle (bounds, 4.2f);
    g.setColour (juce::Colour (0xff686c71));
    g.drawRoundedRectangle (bounds, 4.2f, 0.6f);
}

void PkConvLookAndFeel::drawGroupComponentOutline (juce::Graphics& g, int width, int height,
                                                   const juce::String& text,
                                                   const juce::Justification& position,
                                                   juce::GroupComponent& group)
{
    g.saveState();
    constexpr auto scale = 0.8f;
    g.addTransform (juce::AffineTransform::scale (scale));
    juce::LookAndFeel_V4::drawGroupComponentOutline (
        g, juce::roundToInt (static_cast<float> (width) / scale),
        juce::roundToInt (static_cast<float> (height) / scale), text, position, group);
    g.restoreState();
}

void PkConvLookAndFeel::drawToggleButton (juce::Graphics& g, juce::ToggleButton& button,
                                          bool highlighted, bool down)
{
    auto bounds = button.getLocalBounds().toFloat().reduced (1.2f, 1.8f);
    constexpr auto switchWidth = 28.8f;
    constexpr auto switchHeight = 18.0f;
    const auto switchX = bounds.getRight() - switchWidth;
    const auto switchY = bounds.getCentreY() - switchHeight * 0.5f;
    const auto track = juce::Rectangle<float> (switchX, switchY, switchWidth, switchHeight);
    auto trackColour = button.getToggleState() ? accentColour : juce::Colour (0xff55595e);
    if (down) trackColour = trackColour.darker (0.12f);
    else if (highlighted) trackColour = trackColour.brighter (0.08f);
    g.setColour (trackColour);
    g.fillRoundedRectangle (track, switchHeight * 0.5f);
    constexpr auto thumbDiameter = 13.8f;
    const auto thumbX = button.getToggleState() ? track.getRight() - thumbDiameter - 1.8f
                                                : track.getX() + 1.8f;
    g.setColour (juce::Colour (0xfff2f3f4));
    g.fillEllipse (thumbX, track.getCentreY() - thumbDiameter * 0.5f,
                   thumbDiameter, thumbDiameter);
    const auto textArea = bounds.withRight (switchX - 4.2f);
    g.setColour (button.findColour (juce::ToggleButton::textColourId));
    g.setFont (uiFont (20.0f));
    g.drawFittedText (button.getButtonText(), textArea.toNearestInt(),
                      juce::Justification::centredLeft, 1);
}

void PkConvLookAndFeel::drawLinearSlider (juce::Graphics& g, int x, int y, int width, int height,
                                          float sliderPosition, float minSliderPosition,
                                          float maxSliderPosition, juce::Slider::SliderStyle style,
                                          juce::Slider& slider)
{
    if (style != juce::Slider::LinearHorizontal)
    {
        juce::LookAndFeel_V4::drawLinearSlider (g, x, y, width, height, sliderPosition,
                                               minSliderPosition, maxSliderPosition, style, slider);
        return;
    }
    const auto centreY = static_cast<float> (y) + static_cast<float> (height) * 0.5f;
    constexpr auto thumbDiameter = 10.2f;
    const auto left = static_cast<float> (x) + 4.2f;
    const auto right = static_cast<float> (x + width) - 4.2f;
    const auto thumbX = juce::jlimit (left, right, sliderPosition);
    g.setColour (slider.findColour (juce::Slider::backgroundColourId));
    g.fillRoundedRectangle (left, centreY - 2.0f, right - left, 4.0f, 2.0f);
    g.setColour (slider.findColour (juce::Slider::trackColourId));
    g.fillRoundedRectangle (left, centreY - 2.0f, juce::jmax (0.0f, thumbX - left), 4.0f, 2.0f);
    g.setColour (juce::Colour (0xffbfc4ca));
    g.fillEllipse (thumbX - thumbDiameter * 0.5f, centreY - thumbDiameter * 0.5f,
                   thumbDiameter, thumbDiameter);
}

KernelWaveform::KernelWaveform (juce::String titleIn, int stageIn)
    : title (std::move (titleIn))
{
    juce::ignoreUnused (stageIn);
}

void KernelWaveform::setData (PkConvAudioProcessor::KernelDisplayData dataIn)
{
    data = std::move (dataIn);
    repaint();
}

void KernelWaveform::paint (juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat();
    g.setColour (panelColour);
    g.fillRoundedRectangle (bounds, 4.0f);
    g.setColour (borderColour);
    g.drawRoundedRectangle (bounds, 4.0f, 1.0f);

    auto area = getLocalBounds().reduced (12, 9);
    auto heading = area.removeFromTop (22);
    g.setColour (primaryTextColour);
    g.setFont (uiFont (20.0f, true));
    g.drawText (title, heading, juce::Justification::centredLeft);
    if (data.channelCount == 0 || data.durationSeconds <= 0.0)
    {
        g.setColour (secondaryTextColour);
        g.setFont (uiFont (16.0f));
        g.drawText ("No kernel loaded", area, juce::Justification::centred);
        return;
    }

    const auto labelHeight = 18;
    auto plot = area;
    plot.removeFromBottom (labelHeight + 6);
    const auto laneCount = data.channelCount == 2 ? 2 : 1;
    const auto laneHeight = plot.getHeight() / laneCount;
    const auto plotWidth = juce::jmax (1, plot.getWidth());
    auto tickCount = juce::jlimit (5, 10, static_cast<int> (std::ceil (data.durationSeconds / 0.5)) + 1);
    tickCount = juce::jmin (tickCount, juce::jmax (2, plotWidth / 58));

    g.setFont (uiFont (13.0f));
    for (int tick = 0; tick < tickCount; ++tick)
    {
        const auto proportion = static_cast<float> (tick) / static_cast<float> (tickCount - 1);
        const auto x = plot.getX() + proportion * static_cast<float> (plotWidth - 1);
        g.setColour (borderColour);
        g.drawVerticalLine (juce::roundToInt (x), static_cast<float> (plot.getY()),
                            static_cast<float> (plot.getBottom()));
        const auto seconds = data.durationSeconds * proportion;
        juce::String label = seconds < 1.0 ? juce::String (seconds * 1000.0, 0) + " ms"
                                           : juce::String (seconds, seconds < 10.0 ? 1 : 0) + " s";
        auto labelArea = juce::Rectangle<int> (juce::roundToInt (x - 30.0f), plot.getBottom() + 2, 60, labelHeight);
        if (tick == 0) labelArea.setX (plot.getX());
        if (tick == tickCount - 1) labelArea.setX (plot.getRight() - 60);
        g.setColour (secondaryTextColour);
        g.drawText (label, labelArea, tick == 0 ? juce::Justification::centredLeft
                                                : tick == tickCount - 1 ? juce::Justification::centredRight
                                                                        : juce::Justification::centred);
    }

    for (int channel = 0; channel < laneCount; ++channel)
    {
        auto lane = juce::Rectangle<float> (static_cast<float> (plot.getX()),
                                            static_cast<float> (plot.getY() + channel * laneHeight),
                                            static_cast<float> (plotWidth),
                                            static_cast<float> (laneHeight));
        const auto centreY = lane.getCentreY();
        g.setColour (borderColour.withAlpha (0.7f));
        g.drawHorizontalLine (juce::roundToInt (centreY), lane.getX(), lane.getRight());
        if (data.channelCount == 2)
        {
            g.setColour (secondaryTextColour);
            g.setFont (uiFont (12.0f));
            g.drawText (channel == 0 ? "L" : "R", juce::Rectangle<int> (plot.getX() + 2,
                juce::roundToInt (lane.getY()), 14, 16), juce::Justification::centredLeft);
        }
        const auto& wave = data.waveform[static_cast<size_t> (channel)];
        if (wave.minimum.empty() || wave.maximum.empty())
            continue;
        g.setColour (accentColour);
        for (size_t point = 0; point < wave.minimum.size(); ++point)
        {
            const auto x = lane.getX() + static_cast<float> (point)
                * (lane.getWidth() - 1.0f) / static_cast<float> (wave.minimum.size() - 1);
            const auto minY = centreY - wave.minimum[point] * (lane.getHeight() * 0.43f);
            const auto maxY = centreY - wave.maximum[point] * (lane.getHeight() * 0.43f);
            g.drawVerticalLine (juce::roundToInt (x), juce::jmin (minY, maxY), juce::jmax (minY, maxY));
        }
    }
}

PkConvAudioProcessorEditor::PkConvAudioProcessorEditor (PkConvAudioProcessor& processorIn)
    : AudioProcessorEditor (&processorIn), audioProcessor (processorIn),
      pluginOnAttachment (audioProcessor.parameters, "pluginOn", pluginOnToggle),
      wetDryAttachment (audioProcessor.parameters, "wetDry", wetDrySlider)
{
    setLookAndFeel (&lookAndFeel);
    setOpaque (true);
    configureLabel (titleLabel, "pkConv", 42.0f, primaryTextColour, true);
    configureLabel (descriptionLabel, "Twin Convolver", 24.0f, secondaryTextColour);
    configureLabel (buildTimestampLabel, "pkConv " PKCONV_VERSION " · Build: " PKCONV_BUILD_TIMESTAMP,
                    16.0f, secondaryTextColour);
    configureLabel (wetDryLabel, "Wet/Dry", 20.0f);
    configureLabel (wetDryValue, "100%", 20.0f, primaryTextColour, true);
    configureLabel (dspLoadLabel, "DSP Load: 0.0%", 20.0f, secondaryTextColour);
    const std::array<juce::Component*, 7> headerComponents {
        &titleLabel, &descriptionLabel, &buildTimestampLabel, &pluginOnToggle,
        &wetDryLabel, &wetDryValue, &dspLoadLabel
    };
    for (auto* component : headerComponents)
        addAndMakeVisible (*component);

    pluginOnToggle.setName ("pluginOn");
    wetDrySlider.setName ("wetDry");
    wetDrySlider.setSliderStyle (juce::Slider::LinearHorizontal);
    wetDrySlider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    wetDrySlider.setRange (0.0, 1.0, 0.001);
    wetDrySlider.setColour (juce::Slider::trackColourId, accentColour);
    wetDrySlider.setColour (juce::Slider::backgroundColourId, inactiveTrackColour);
    addAndMakeVisible (wetDrySlider);

    for (int stage = 0; stage < 2; ++stage)
    {
        auto i = static_cast<size_t> (stage);
        stageGroups[i].setText ("Convolution " + juce::String (stage + 1));
        addAndMakeVisible (stageGroups[i]);
        loadButtons[i].setName ("loadKernel" + juce::String (stage + 1));
        clearButtons[i].setName ("clearKernel" + juce::String (stage + 1));
        loadButtons[i].onClick = [this, stage] { showKernelChooser (stage); };
        clearButtons[i].onClick = [this, stage] { audioProcessor.clearKernel (stage); };
        addAndMakeVisible (loadButtons[i]);
        addAndMakeVisible (clearButtons[i]);
        configureLabel (filenameLabels[i], "", 18.0f, secondaryTextColour);
        filenameLabels[i].setName ("kernelFilename" + juce::String (stage + 1));
        addAndMakeVisible (filenameLabels[i]);
        waveforms[i] = std::make_unique<KernelWaveform> ("Kernel " + juce::String (stage + 1), stage);
        addAndMakeVisible (*waveforms[i]);
    }
    setResizable (true, true);
    setResizeLimits (1080, 624, 1440, 840);
    setSize (1248, 660);
    startTimerHz (20);
}

PkConvAudioProcessorEditor::~PkConvAudioProcessorEditor()
{
    stopTimer();
    setLookAndFeel (nullptr);
}

void PkConvAudioProcessorEditor::paint (juce::Graphics& g)
{
    g.fillAll (backgroundColour);
}

void PkConvAudioProcessorEditor::resized()
{
    auto bounds = getLocalBounds().reduced (20, 10);
    auto header = bounds.removeFromTop (58);
    titleLabel.setBounds (header.removeFromLeft (150));
    auto titleCopy = header.removeFromLeft (350);
    descriptionLabel.setBounds (titleCopy.removeFromTop (30));
    buildTimestampLabel.setBounds (titleCopy);
    pluginOnToggle.setBounds (header.removeFromRight (170).withHeight (34).withY (10));

    bounds.removeFromTop (8);
    auto global = bounds.removeFromTop (45);
    wetDryLabel.setBounds (global.removeFromLeft (85));
    wetDryValue.setBounds (global.removeFromRight (58));
    wetDrySlider.setBounds (global.removeFromLeft (230).reduced (4, 10));
    dspLoadLabel.setBounds (global.removeFromRight (155));
    bounds.removeFromTop (12);

    const auto gap = 10;
    const auto stageWidth = (bounds.getWidth() - gap) / 2;
    for (int stage = 0; stage < 2; ++stage)
    {
        auto stageBounds = bounds.removeFromLeft (stageWidth);
        if (stage == 0)
            bounds.removeFromLeft (gap);
        stageGroups[static_cast<size_t> (stage)].setBounds (stageBounds);
        auto inner = stageBounds.reduced (14, 28);
        auto buttonRow = inner.removeFromTop (34);
        loadButtons[static_cast<size_t> (stage)].setBounds (buttonRow.removeFromLeft (180));
        buttonRow.removeFromLeft (8);
        clearButtons[static_cast<size_t> (stage)].setBounds (buttonRow.removeFromLeft (120));
        inner.removeFromTop (5);
        filenameLabels[static_cast<size_t> (stage)].setBounds (inner.removeFromTop (24));
        inner.removeFromTop (8);
        waveforms[static_cast<size_t> (stage)]->setBounds (inner);
    }
}

juce::ApplicationProperties& PkConvAudioProcessorEditor::getApplicationProperties()
{
    static juce::ApplicationProperties properties;
    static const auto initialized = [] (juce::ApplicationProperties& app)
    {
        juce::PropertiesFile::Options options;
        options.applicationName = "pkConv";
        options.folderName = "pkConv";
        options.filenameSuffix = "settings";
        options.osxLibrarySubFolder = "Preferences";
        options.storageFormat = juce::PropertiesFile::storeAsXML;
        options.commonToAllUsers = false;
        app.setStorageParameters (options);
        return true;
    } (properties);
    juce::ignoreUnused (initialized);
    return properties;
}

juce::File PkConvAudioProcessorEditor::getRememberedKernelFolder()
{
    auto* settings = getApplicationProperties().getUserSettings();
    return juce::File (settings->getValue ("lastKernelFolder"));
}

void PkConvAudioProcessorEditor::rememberKernelFolder (const juce::File& folder)
{
    auto* settings = getApplicationProperties().getUserSettings();
    settings->setValue ("lastKernelFolder", folder.getFullPathName());
    settings->saveIfNeeded();
}

void PkConvAudioProcessorEditor::showKernelChooser (int stage)
{
    const auto safeThis = juce::Component::SafePointer<PkConvAudioProcessorEditor> (this);
    fileChoosers[static_cast<size_t> (stage)] = std::make_unique<juce::FileChooser> (
        "Load Kernel " + juce::String (stage + 1), getRememberedKernelFolder(),
        "*.wav;*.aif;*.aiff", true);
    fileChoosers[static_cast<size_t> (stage)]->launchAsync (
        juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safeThis, stage] (const juce::FileChooser& chooser)
        {
            if (safeThis == nullptr)
                return;
            const auto file = chooser.getResult();
            if (file.existsAsFile())
            {
                rememberKernelFolder (file.getParentDirectory());
                safeThis->audioProcessor.loadKernelFile (stage, file);
            }
        });
}

void PkConvAudioProcessorEditor::updateStageDisplay (int stage)
{
    const auto data = audioProcessor.getKernelDisplayData (stage);
    const auto index = static_cast<size_t> (stage);
    const auto font = filenameLabels[index].getFont();
    filenameLabels[index].setText (fitFilename (data.filename, font,
        static_cast<float> (filenameLabels[index].getWidth())), juce::dontSendNotification);
    filenameLabels[index].setTooltip (data.filename);
    waveforms[index]->setData (data);
}

void PkConvAudioProcessorEditor::timerCallback()
{
    const auto wet = audioProcessor.parameters.getRawParameterValue ("wetDry")->load (std::memory_order_relaxed);
    wetDryValue.setText (juce::String (juce::roundToInt (wet * 100.0f)) + "%", juce::dontSendNotification);
    dspLoadLabel.setText ("DSP Load: " + juce::String (audioProcessor.getDspLoad(), 1) + "%",
                          juce::dontSendNotification);
    updateStageDisplay (0);
    updateStageDisplay (1);
    const auto error = audioProcessor.getLastLoadError();
    if (error.isEmpty())
        lastShownError.clear();
    if (error.isNotEmpty() && error != lastShownError)
    {
        lastShownError = error;
        juce::AlertWindow::showMessageBoxAsync (juce::AlertWindow::WarningIcon,
            "Kernel load failed", error);
    }
}

