#include "PluginEditor.h"
#include "BuildTimestamp.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace
{
const juce::Colour windowColour { 0xff292929 };
const juce::Colour backgroundColour { 0xff2d2f30 };
const juce::Colour panelColour { 0xff303234 };
const juce::Colour borderColour { 0xff4a4d50 };
const juce::Colour outerBorderColour { 0xff3e4143 };
const juce::Colour accentColour { 0xff438fee };
const juce::Colour primaryTextColour { 0xfff2f2f2 };
const juce::Colour secondaryTextColour { 0xffb4b7ba };
const juce::Colour inactiveTrackColour { 0xff50545a };

constexpr float uiScale = 0.6f;
int ui (int value) { return juce::roundToInt (static_cast<float> (value) * uiScale); }
float ui (float value) { return value * uiScale; }

juce::Font uiFont (float referenceHeight, bool bold = false)
{
    return juce::Font (juce::FontOptions (juce::jmax (8.0f, ui (referenceHeight)))
                           .withStyle (bold ? "Bold" : "Regular"));
}

int pluginOnToggleWidth()
{
    const juce::Font font = uiFont (20.0f);
    const auto labelWidth = juce::roundToInt (
        juce::GlyphArrangement::getStringWidth (font, "Plugin On"));
    const auto switchWidth = std::max (32, ui (48));
    return labelWidth + 7 + switchWidth + 2 * ui (2);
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

std::int64_t chooseTimeTickInterval (double durationUnits, int plotWidth,
                                     const juce::Font& font, const juce::String& unitSuffix)
{
    const auto maxLabelValue = static_cast<std::int64_t> (std::floor (durationUnits));
    const auto widestLabel = juce::String (maxLabelValue) + unitSuffix;
    const auto labelWidth = static_cast<int> (std::ceil (
        juce::GlyphArrangement::getStringWidth (font, widestLabel)));
    const auto minTickSpacing = labelWidth + ui (8);
    const auto intervalsThatFit = juce::jmax (1, (plotWidth - 1) / juce::jmax (1, minTickSpacing));
    const auto desiredIntervals = juce::jmax (1, juce::jmin (5, intervalsThatFit));
    const auto desiredInterval = durationUnits / static_cast<double> (desiredIntervals);

    constexpr std::array<std::int64_t, 9> niceSteps { 1, 2, 5, 10, 15, 20, 30, 50, 60 };
    std::vector<std::int64_t> candidates;
    for (std::int64_t scale = 1; scale <= 1000000000000000LL; scale *= 10)
        for (const auto step : niceSteps)
            candidates.push_back (step * scale);
    std::sort (candidates.begin(), candidates.end());

    for (const auto candidate : candidates)
    {
        if (static_cast<double> (candidate) < desiredInterval)
            continue;

        const auto spacing = static_cast<double> (candidate) / durationUnits
            * static_cast<double> (plotWidth - 1);
        if (spacing >= static_cast<double> (minTickSpacing))
            return candidate;
    }

    return candidates.back();
}
}

std::vector<PkConvEditorUI::WaveformTimeTick> PkConvEditorUI::makeWaveformTimeTicks (
    double durationSeconds, int plotX, int plotWidth, const juce::Font& labelFont)
{
    if (durationSeconds <= 0.0 || plotWidth <= 0)
        return {};

    const auto useMilliseconds = durationSeconds < 1.0;
    const auto unitScale = useMilliseconds ? 1000.0 : 1.0;
    const auto durationUnits = durationSeconds * unitScale;
    const auto unitSuffix = useMilliseconds ? juce::String (" ms") : juce::String (" s");
    const auto tickInterval = chooseTimeTickInterval (durationUnits, plotWidth,
                                                       labelFont, unitSuffix);
    const auto lastWholeTick = static_cast<std::int64_t> (std::floor (durationUnits));

    std::vector<WaveformTimeTick> ticks;
    for (std::int64_t tick = 0; tick <= lastWholeTick; tick += tickInterval)
    {
        const auto normalizedPosition = static_cast<double> (tick) / durationUnits;
        const auto label = juce::String (tick) + unitSuffix;
        const auto labelWidth = static_cast<int> (std::ceil (
            juce::GlyphArrangement::getStringWidth (labelFont, label))) + 2;
        const auto pixelX = static_cast<float> (plotX)
            + static_cast<float> (normalizedPosition * static_cast<double> (plotWidth - 1));
        const auto centeredLabelX = juce::roundToInt (
            pixelX - static_cast<float> (labelWidth) * 0.5f);
        const auto labelX = juce::jlimit (plotX, plotX + plotWidth - labelWidth,
                                          centeredLabelX);
        const auto justification = labelX == plotX ? juce::Justification::centredLeft
            : labelX + labelWidth == plotX + plotWidth ? juce::Justification::centredRight
                                                       : juce::Justification::centred;
        ticks.push_back ({ tick, label, normalizedPosition, labelX, labelWidth, justification });
    }
    return ticks;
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
    const auto bounds = button.getLocalBounds().toFloat().reduced (ui (1.0f));
    g.setColour (colour);
    g.fillRoundedRectangle (bounds, ui (7.0f));
    g.setColour (juce::Colour (0xff686c71).withMultipliedAlpha (
        button.isEnabled() ? 1.0f : 0.45f));
    g.drawRoundedRectangle (bounds, ui (7.0f), ui (1.0f));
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
    auto bounds = button.getLocalBounds().toFloat().reduced (ui (2.0f), ui (3.0f));
    const auto switchWidth = std::max (32.0f, ui (48.0f));
    const auto switchHeight = std::max (18.0f, ui (26.0f));
    const auto switchX = bounds.getRight() - switchWidth;
    const auto switchY = bounds.getCentreY() - switchHeight * 0.5f;
    const auto track = juce::Rectangle<float> (switchX, switchY, switchWidth, switchHeight);
    auto trackColour = button.getToggleState() ? accentColour : juce::Colour (0xff55595e);
    if (down) trackColour = trackColour.darker (0.12f);
    else if (highlighted) trackColour = trackColour.brighter (0.08f);
    g.setColour (trackColour);
    g.fillRoundedRectangle (track, switchHeight * 0.5f);
    const auto thumbDiameter = switchHeight - ui (6.0f);
    const auto thumbX = button.getToggleState() ? track.getRight() - thumbDiameter - ui (3.0f)
                                                : track.getX() + ui (3.0f);
    g.setColour (juce::Colour (0xfff2f3f4));
    g.fillEllipse (thumbX, track.getCentreY() - thumbDiameter * 0.5f,
                   thumbDiameter, thumbDiameter);
    const auto textArea = bounds.withRight (switchX - 7.0f);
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
    const auto thumbDiameter = std::max (10.0f, ui (17.0f));
    const auto left = static_cast<float> (x) + 2.0f;
    const auto right = static_cast<float> (x + width) - 2.0f;
    const auto thumbX = juce::jlimit (left, right, sliderPosition);
    const auto trackHeight = std::max (4.0f, ui (6.0f));
    const auto enabledAlpha = slider.isEnabled() ? 1.0f : 0.38f;
    g.setColour (slider.findColour (juce::Slider::backgroundColourId).withMultipliedAlpha (enabledAlpha));
    g.fillRoundedRectangle (left, centreY - trackHeight * 0.5f, right - left,
                            trackHeight, trackHeight * 0.5f);
    g.setColour (slider.findColour (juce::Slider::trackColourId).withMultipliedAlpha (enabledAlpha));
    g.fillRoundedRectangle (left, centreY - trackHeight * 0.5f,
                            juce::jmax (0.0f, thumbX - left), trackHeight, trackHeight * 0.5f);
    g.setColour (juce::Colour (0xffbfc4ca).withMultipliedAlpha (enabledAlpha));
    g.fillEllipse (thumbX - thumbDiameter * 0.5f + ui (0.7f),
                   centreY - thumbDiameter * 0.5f + ui (1.0f),
                   thumbDiameter, thumbDiameter);
    g.setColour (slider.findColour (juce::Slider::thumbColourId).withMultipliedAlpha (enabledAlpha));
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
    if (data.waveform == dataIn.waveform
        && std::abs (data.durationSeconds - dataIn.durationSeconds) < 1.0e-12
        && data.channelCount == dataIn.channelCount)
    {
        data = std::move (dataIn);
        return;
    }

    data = std::move (dataIn);
    repaint();
}

void KernelWaveform::paint (juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat();
    g.setColour (panelColour);
    g.fillRoundedRectangle (bounds, ui (8.0f));
    g.setColour (borderColour);
    g.drawRoundedRectangle (bounds, ui (8.0f), ui (1.0f));

    auto area = getLocalBounds().reduced (ui (12), ui (9));
    auto heading = area.removeFromTop (ui (22));
    g.setColour (primaryTextColour);
    g.setFont (uiFont (17.0f, true));
    g.drawText (title, heading, juce::Justification::centredLeft);
    if (data.channelCount == 0 || data.durationSeconds <= 0.0)
    {
        g.setColour (secondaryTextColour);
        g.setFont (uiFont (16.0f));
        g.drawText ("No kernel loaded", area, juce::Justification::centred);
        return;
    }

    const auto labelHeight = ui (18);
    auto plot = area;
    plot.removeFromBottom (labelHeight + ui (6));
    const auto laneCount = data.channelCount == 2 ? 2 : 1;
    const auto laneHeight = plot.getHeight() / laneCount;
    const auto plotWidth = juce::jmax (1, plot.getWidth());
    const auto labelFont = uiFont (10.0f);
    g.setFont (labelFont);
    const auto ticks = PkConvEditorUI::makeWaveformTimeTicks (
        data.durationSeconds, plot.getX(), plotWidth, labelFont);
    for (const auto& tick : ticks)
    {
        const auto x = static_cast<float> (plot.getX())
            + static_cast<float> (tick.normalizedPosition * static_cast<double> (plotWidth - 1));
        g.setColour (borderColour);
        g.drawVerticalLine (juce::roundToInt (x), static_cast<float> (plot.getY()),
                            static_cast<float> (plot.getBottom()));
        auto labelArea = juce::Rectangle<int> (tick.labelX, plot.getBottom() + ui (2),
                                                tick.labelWidth, labelHeight);
        g.setColour (secondaryTextColour);
        g.drawText (tick.label, labelArea, tick.justification);
    }

    const juce::Graphics::ScopedSaveState savedState (g);
    g.reduceClipRegion (plot);

    for (int channel = 0; channel < laneCount; ++channel)
    {
        const auto laneY = plot.getY() + channel * laneHeight;
        auto lane = juce::Rectangle<float> (static_cast<float> (plot.getX()),
                                            static_cast<float> (laneY),
                                            static_cast<float> (plotWidth),
                                            static_cast<float> (channel == laneCount - 1
                                                ? plot.getBottom() - laneY : laneHeight));
        const auto centreY = lane.getCentreY();
        g.setColour (borderColour.withAlpha (0.7f));
        g.drawHorizontalLine (juce::roundToInt (centreY), lane.getX(), lane.getRight());
        if (data.waveform == nullptr)
            continue;

        const auto& samples = data.waveform->channels[static_cast<size_t> (channel)].samples;
        if (samples.empty())
            continue;

        g.setColour (accentColour);
        const auto sampleCount = samples.size();
        const auto sampleY = [&] (float sample)
        {
            return centreY - juce::jlimit (-1.0f, 1.0f, sample) * (lane.getHeight() * 0.5f);
        };

        if (sampleCount <= static_cast<size_t> (plotWidth))
        {
            const auto xForSample = [&] (size_t sample)
            {
                const auto position = sampleCount <= 1 || plotWidth <= 1 ? 0.0
                    : static_cast<double> (sample) * static_cast<double> (plotWidth - 1)
                        / static_cast<double> (sampleCount - 1);
                return lane.getX() + static_cast<float> (position);
            };

            if (sampleCount == 1)
            {
                const auto x = xForSample (0);
                g.drawLine (x, sampleY (samples.front()), x + 1.0f, sampleY (samples.front()), ui (1.2f));
            }
            else
            {
                juce::Path trace;
                trace.startNewSubPath (xForSample (0), sampleY (samples.front()));
                for (size_t sample = 1; sample < sampleCount; ++sample)
                    trace.lineTo (xForSample (sample), sampleY (samples[sample]));
                g.strokePath (trace, juce::PathStrokeType (ui (1.2f)));
            }
            continue;
        }

        juce::Path envelope;
        std::vector<float> minimumForColumn;
        minimumForColumn.reserve (static_cast<size_t> (plotWidth));
        for (int column = 0; column < plotWidth; ++column)
        {
            const auto begin = static_cast<size_t> (column) * sampleCount
                / static_cast<size_t> (plotWidth);
            const auto end = juce::jmin (sampleCount, juce::jmax (begin + 1,
                static_cast<size_t> (column + 1) * sampleCount / static_cast<size_t> (plotWidth)));
            auto minimum = std::numeric_limits<float>::max();
            auto maximum = std::numeric_limits<float>::lowest();
            for (auto sample = begin; sample < end; ++sample)
            {
                minimum = std::min (minimum, samples[sample]);
                maximum = std::max (maximum, samples[sample]);
            }
            minimumForColumn.push_back (minimum);

            const auto x = lane.getX() + static_cast<float> (column);
            if (column == 0)
                envelope.startNewSubPath (x, sampleY (maximum));
            else
                envelope.lineTo (x, sampleY (maximum));
        }

        for (int column = plotWidth - 1; column >= 0; --column)
        {
            const auto x = lane.getX() + static_cast<float> (column);
            envelope.lineTo (x, sampleY (minimumForColumn[static_cast<size_t> (column)]));
        }

        envelope.closeSubPath();
        g.fillPath (envelope);
    }
}

PkConvAudioProcessorEditor::PkConvAudioProcessorEditor (PkConvAudioProcessor& processorIn)
    : AudioProcessorEditor (&processorIn), audioProcessor (processorIn),
      pluginOnAttachment (audioProcessor.parameters, "pluginOn", pluginOnToggle),
      wetDryAttachment (audioProcessor.parameters, "wetDry", wetDrySlider)
{
    setLookAndFeel (&lookAndFeel);
    setOpaque (true);
    configureLabel (titleLabel, "pkConv", 42.0f, juce::Colour (0xfff5f5f5), true);
    configureLabel (descriptionLabel, "Twin Convolver", 24.0f);
    configureLabel (buildTimestampLabel, "Build: " PKCONV_BUILD_TIMESTAMP,
                    16.0f, primaryTextColour);
    configureLabel (wetDryLabel, "Dry/Wet", 20.0f, primaryTextColour, true);
    configureLabel (wetDryValue, "100%", 17.0f);
    wetDryValue.setJustificationType (juce::Justification::centredRight);
    configureLabel (dspLoadLabel, "DSP Load: 0.0%", 20.0f);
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

        configureLabel (convolutionTypeLabels[i], "Convolution Type", 20.0f);
        convolutionTypeLabels[i].setJustificationType (juce::Justification::centred);
        addAndMakeVisible (convolutionTypeLabels[i]);

        const std::array<juce::String, 2> modeNames { "Static", "Dynamic" };
        const std::array<juce::String, 2> movementNames { "Linear", "Random" };
        for (int option = 0; option < 2; ++option)
        {
            auto& modeButton = convolutionTypeButtons[i][static_cast<size_t> (option)];
            modeButton.setButtonText (modeNames[static_cast<size_t> (option)]);
            modeButton.setName ("convolutionType" + juce::String (stage + 1)
                                + modeNames[static_cast<size_t> (option)]);
            modeButton.setClickingTogglesState (true);
            modeButton.setRadioGroupId (1 + stage);
            modeButton.setToggleState (option == 1, juce::dontSendNotification);
            modeButton.onClick = [this, stage] { updateDynamicControls (stage); };
            addAndMakeVisible (modeButton);

            auto& movementButton = movementButtons[i][static_cast<size_t> (option)];
            movementButton.setButtonText (movementNames[static_cast<size_t> (option)]);
            movementButton.setName ("movement" + juce::String (stage + 1)
                                    + movementNames[static_cast<size_t> (option)]);
            movementButton.setClickingTogglesState (true);
            movementButton.setRadioGroupId (3 + stage);
            movementButton.setToggleState (option == 0, juce::dontSendNotification);
            addAndMakeVisible (movementButton);
        }

        configureLabel (movementLabels[i], "Movement", 18.0f, primaryTextColour, true);
        movementLabels[i].setJustificationType (juce::Justification::centred);
        addAndMakeVisible (movementLabels[i]);

        const std::array<juce::String, 3> sliderNames { "Window size", "Speed", "Pitch" };
        for (int control = 0; control < 3; ++control)
        {
            auto& label = dynamicSliderLabels[i][static_cast<size_t> (control)];
            configureLabel (label, sliderNames[static_cast<size_t> (control)], 18.0f);
            label.setName (sliderNames[static_cast<size_t> (control)] + juce::String (stage + 1));
            addAndMakeVisible (label);

            auto& value = dynamicValueLabels[i][static_cast<size_t> (control)];
            configureLabel (value, "", 17.0f);
            value.setName ("dynamicValue" + juce::String (stage + 1)
                           + juce::String (control + 1));
            value.setJustificationType (juce::Justification::centredRight);
            addAndMakeVisible (value);

            auto& slider = dynamicSliders[i][static_cast<size_t> (control)];
            slider.setSliderStyle (juce::Slider::LinearHorizontal);
            slider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
            slider.setColour (juce::Slider::trackColourId, accentColour);
            slider.setColour (juce::Slider::backgroundColourId, inactiveTrackColour);
            slider.setColour (juce::Slider::thumbColourId, juce::Colour (0xffe1e4e8));
            slider.setName ("dynamicControl" + juce::String (stage + 1)
                            + juce::String (control + 1));
            if (control == 0)
                slider.setRange (10.0, 400.0, 1.0);
            else if (control == 1)
                slider.setRange (-4.0, 4.0, 0.01);
            else
                slider.setRange (-24.0, 24.0, 1.0);
            const std::array<double, 3> initialValues { 120.0, 1.0, 0.0 };
            slider.setValue (initialValues[static_cast<size_t> (control)], juce::dontSendNotification);
            slider.onValueChange = [this, stage, control]
            {
                updateDynamicValueDisplay (stage, control);
            };
            addAndMakeVisible (slider);
            updateDynamicValueDisplay (stage, control);
        }
        updateDynamicControls (stage);
    }
    setResizable (true, true);
    setResizeLimits (1080, 624, 1440, 840);
    setSize (1248, 660);
    updateStageDisplay (0);
    updateStageDisplay (1);
    startTimerHz (20);
}

PkConvAudioProcessorEditor::~PkConvAudioProcessorEditor()
{
    stopTimer();
    setLookAndFeel (nullptr);
}

void PkConvAudioProcessorEditor::paint (juce::Graphics& g)
{
    g.fillAll (windowColour);
    auto outerBounds = getLocalBounds().reduced (ui (4)).toFloat();
    g.setColour (backgroundColour);
    g.fillRoundedRectangle (outerBounds, ui (9.0f));
    g.setColour (outerBorderColour);
    g.drawRoundedRectangle (outerBounds, ui (9.0f), ui (1.0f));

    for (const auto& group : stageGroups)
    {
        const auto bounds = group.getBounds().toFloat();
        g.setColour (panelColour);
        g.fillRoundedRectangle (bounds, ui (8.0f));
        g.setColour (borderColour);
        g.drawRoundedRectangle (bounds, ui (8.0f), ui (1.0f));
    }

    for (size_t stage = 0; stage < stageGroups.size(); ++stage)
    {
        const auto heading = convolutionTypeLabels[stage].getBounds();
        const auto textWidth = juce::GlyphArrangement::getStringWidth (
            convolutionTypeLabels[stage].getFont(), convolutionTypeLabels[stage].getText());
        const auto gap = static_cast<float> (ui (10));
        const auto centreX = static_cast<float> (heading.getCentreX());
        const auto halfText = textWidth * 0.5f;
        const auto left = static_cast<float> (waveforms[stage]->getX());
        const auto right = static_cast<float> (waveforms[stage]->getRight());
        g.setColour (borderColour);
        g.drawHorizontalLine (heading.getCentreY(), left, centreX - halfText - gap);
        g.drawHorizontalLine (heading.getCentreY(), centreX + halfText + gap, right);
    }

    const auto header = getLocalBounds().reduced (ui (28), ui (8)).removeFromTop (ui (62));
    const auto dividerX = titleLabel.getRight() + ui (4);
    g.setColour (juce::Colour (0xff777b7e));
    g.drawVerticalLine (dividerX, static_cast<float> (header.getY() + ui (9)),
                        static_cast<float> (header.getBottom() - ui (9)));
}

void PkConvAudioProcessorEditor::resized()
{
    auto header = getLocalBounds().reduced (ui (28), ui (8)).removeFromTop (ui (62));
    titleLabel.setBounds (header.removeFromLeft (ui (184)));
    auto titleCopy = header;
    titleCopy.removeFromLeft (ui (24));
    titleCopy.removeFromRight (pluginOnToggleWidth() + ui (12));
    descriptionLabel.setBounds (titleCopy);

    auto headerTitleArea = getLocalBounds().reduced (ui (28), ui (8)).removeFromTop (ui (62));
    headerTitleArea.removeFromLeft (ui (184) + ui (20));
    headerTitleArea.removeFromRight (pluginOnToggleWidth() + ui (12));
    buildTimestampLabel.setBounds (headerTitleArea.withY (
        header.getY() + ui (54)).withHeight (ui (25)));

    auto headerControls = header.removeFromRight (pluginOnToggleWidth());
    pluginOnToggle.setBounds (headerControls.withY (
        headerControls.getY() + (ui (62) - ui (34)) / 2).withHeight (ui (34)));

    auto bounds = getLocalBounds().reduced (ui (20));
    bounds.removeFromTop (ui (62));
    auto global = bounds.removeFromTop (ui (72));
    wetDryLabel.setBounds (global.removeFromLeft (ui (142)));
    wetDryValue.setBounds (global.removeFromRight (ui (72)));
    wetDrySlider.setBounds (global.reduced (ui (4), ui (4)));

    bounds.removeFromTop (ui (3));
    dspLoadLabel.setBounds (bounds.removeFromTop (ui (22)));
    bounds.removeFromTop (ui (8));

    const auto gap = ui (16);
    const auto stageWidth = (bounds.getWidth() - gap) / 2;
    for (int stage = 0; stage < 2; ++stage)
    {
        auto stageBounds = bounds.removeFromLeft (stageWidth);
        if (stage == 0)
            bounds.removeFromLeft (gap);
        stageGroups[static_cast<size_t> (stage)].setBounds (stageBounds);
        auto inner = stageBounds.reduced (ui (14), ui (28));
        auto buttonRow = inner.removeFromTop (ui (34));
        loadButtons[static_cast<size_t> (stage)].setBounds (buttonRow.removeFromLeft (ui (130)));
        buttonRow.removeFromLeft (ui (8));
        clearButtons[static_cast<size_t> (stage)].setBounds (buttonRow.removeFromRight (ui (120)));
        buttonRow.removeFromRight (ui (8));
        filenameLabels[static_cast<size_t> (stage)].setBounds (buttonRow.reduced (0, ui (5)));

        inner.removeFromTop (ui (6));
        auto controls = inner.removeFromBottom (ui (204));
        inner.removeFromBottom (ui (6));
        waveforms[static_cast<size_t> (stage)]->setBounds (inner);

        auto heading = controls.removeFromTop (ui (32));
        convolutionTypeLabels[static_cast<size_t> (stage)].setBounds (heading);
        controls.removeFromTop (ui (2));
        auto selectorRow = controls.removeFromTop (ui (36));
        const auto modeWidth = juce::jmin (ui (250), selectorRow.getWidth() / 2);
        auto modeArea = selectorRow.withX (selectorRow.getX() + ui (48)).withWidth (modeWidth);
        const auto modeSegmentWidth = modeArea.getWidth() / 2;
        for (int option = 0; option < 2; ++option)
            convolutionTypeButtons[static_cast<size_t> (stage)][static_cast<size_t> (option)].setBounds (
                modeArea.getX() + option * modeSegmentWidth, modeArea.getY(), modeSegmentWidth,
                modeArea.getHeight());

        const auto movementButtonWidth = juce::jmin (ui (260), selectorRow.getWidth() / 2);
        const auto movementLabelWidth = ui (110);
        const auto movementGap = ui (8);
        const auto movementTotalWidth = movementLabelWidth + movementGap + movementButtonWidth;
        const auto movementX = selectorRow.getRight() - ui (56) - movementTotalWidth;
        movementLabels[static_cast<size_t> (stage)].setBounds (
            movementX, selectorRow.getY(), movementLabelWidth, selectorRow.getHeight());
        const auto movementSegmentWidth = movementButtonWidth / 2;
        for (int option = 0; option < 2; ++option)
            movementButtons[static_cast<size_t> (stage)][static_cast<size_t> (option)].setBounds (
                movementX + movementLabelWidth + movementGap + option * movementSegmentWidth,
                selectorRow.getY(), movementSegmentWidth, selectorRow.getHeight());

        controls.removeFromTop (ui (4));
        const auto sliderRowHeight = ui (34);
        const auto sliderGap = ui (4);
        const auto sliderStackHeight = sliderRowHeight * 3 + sliderGap * 2;
        controls.removeFromTop (juce::jmax (0, (controls.getHeight() - sliderStackHeight) / 2));
        for (int control = 0; control < 3; ++control)
        {
            auto row = controls.removeFromTop (sliderRowHeight);
            const auto index = static_cast<size_t> (stage);
            const auto controlIndex = static_cast<size_t> (control);
            const auto labelX = row.getX() + ui (28);
            const auto labelWidth = ui (160);
            const auto valueWidth = ui (72);
            const auto valueRightInset = ui (12);
            const auto valueX = row.getRight() - valueRightInset - valueWidth;
            dynamicSliderLabels[index][controlIndex].setBounds (
                labelX, row.getY(), labelWidth, row.getHeight());
            dynamicValueLabels[index][controlIndex].setBounds (
                valueX, row.getY(), valueWidth, row.getHeight());
            const auto trackX = labelX + labelWidth + ui (6);
            const auto trackRight = valueX - ui (8);
            dynamicSliders[index][controlIndex].setBounds (
                trackX, row.getY(), juce::jmax (1, trackRight - trackX), row.getHeight());
            if (control < 2)
                controls.removeFromTop (sliderGap);
        }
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

void PkConvAudioProcessorEditor::updateDynamicControls (int stage)
{
    const auto index = static_cast<size_t> (stage);
    const auto isDynamic = convolutionTypeButtons[index][1].getToggleState();
    const auto textAlpha = isDynamic ? 1.0f : 0.42f;
    const auto buttonTextAlpha = isDynamic ? 1.0f : 0.84f;

    movementLabels[index].setColour (juce::Label::textColourId,
        primaryTextColour.withMultipliedAlpha (textAlpha));

    for (auto& button : movementButtons[index])
    {
        button.setEnabled (isDynamic);
        button.setColour (juce::TextButton::buttonColourId,
            juce::Colour (0xff51555a).withMultipliedAlpha (isDynamic ? 1.0f : 0.45f));
        button.setColour (juce::TextButton::buttonOnColourId,
            accentColour.withMultipliedAlpha (isDynamic ? 1.0f : 0.45f));
        button.setColour (juce::TextButton::textColourOffId,
            primaryTextColour.withMultipliedAlpha (buttonTextAlpha));
        button.setColour (juce::TextButton::textColourOnId,
            primaryTextColour.withMultipliedAlpha (buttonTextAlpha));
    }

    for (size_t control = 0; control < dynamicSliders[index].size(); ++control)
    {
        dynamicSliders[index][control].setEnabled (isDynamic);
        dynamicSliderLabels[index][control].setColour (juce::Label::textColourId,
            primaryTextColour.withMultipliedAlpha (textAlpha));
        dynamicValueLabels[index][control].setColour (juce::Label::textColourId,
            primaryTextColour.withMultipliedAlpha (textAlpha));
    }
}

void PkConvAudioProcessorEditor::updateDynamicValueDisplay (int stage, int control)
{
    const auto index = static_cast<size_t> (stage);
    const auto value = dynamicSliders[index][static_cast<size_t> (control)].getValue();
    juce::String text;
    if (control == 0)
        text = juce::String (juce::roundToInt (value)) + " ms";
    else if (control == 1)
        text = juce::String (value, 2) + "x";
    else
    {
        const auto pitch = juce::roundToInt (value);
        text = juce::String (pitch >= 0 ? "+" : "") + juce::String (pitch) + " st";
    }
    dynamicValueLabels[index][static_cast<size_t> (control)].setText (
        text, juce::dontSendNotification);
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

