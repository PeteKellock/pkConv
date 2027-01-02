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

std::vector<juce::String> wrapTextAtWidth (const juce::String& text,
                                           const juce::Font& font, float width)
{
    std::vector<juce::String> lines;
    juce::String line;
    for (int i = 0; i < text.length(); ++i)
    {
        const auto next = line + text[i];
        if (line.isNotEmpty() && juce::GlyphArrangement::getStringWidth (font, next) > width)
        {
            lines.push_back (line);
            line = text.substring (i, i + 1);
        }
        else
        {
            line = next;
        }
    }
    if (line.isNotEmpty())
        lines.push_back (line);
    return lines;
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

juce::Font PkConvLookAndFeel::getComboBoxFont (juce::ComboBox&)
{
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

void PkConvLookAndFeel::drawComboBox (juce::Graphics& g, int width, int height,
                                      bool isButtonDown, int buttonX, int buttonY,
                                      int buttonW, int buttonH, juce::ComboBox& box)
{
    juce::ignoreUnused (buttonX, buttonY, buttonW, buttonH);
    auto colour = box.findColour (juce::ComboBox::backgroundColourId);
    if (isButtonDown)
        colour = colour.brighter (0.12f);
    if (! box.isEnabled())
        colour = colour.withMultipliedAlpha (0.55f);
    const auto bounds = juce::Rectangle<float> (0.0f, 0.0f, (float) width, (float) height)
                            .reduced (ui (1.0f));
    g.setColour (colour);
    g.fillRoundedRectangle (bounds, ui (7.0f));
    g.setColour (box.findColour (juce::ComboBox::outlineColourId)
                     .withMultipliedAlpha (box.isEnabled() ? 1.0f : 0.5f));
    g.drawRoundedRectangle (bounds, ui (7.0f), ui (1.0f));
    g.setColour (box.findColour (juce::ComboBox::arrowColourId)
                     .withMultipliedAlpha (box.isEnabled() ? 1.0f : 0.5f));
    const auto arrowCentreX = (float) width - ui (12.0f);
    const auto arrowCentreY = (float) height * 0.5f;
    juce::Path arrow;
    arrow.startNewSubPath (arrowCentreX - ui (4.0f), arrowCentreY - ui (2.0f));
    arrow.lineTo (arrowCentreX + ui (4.0f), arrowCentreY - ui (2.0f));
    arrow.lineTo (arrowCentreX, arrowCentreY + ui (2.5f));
    arrow.closeSubPath();
    g.fillPath (arrow);
}

bool KernelDropGroup::isInterestedInFileDrag (const juce::StringArray& files)
{
    return files.size() == 1;
}

void KernelDropGroup::fileDragEnter (const juce::StringArray& files, int x, int y)
{
    juce::ignoreUnused (x, y);
    const auto validFile = files.size() == 1 ? juce::File (files[0]) : juce::File();
    fileDropHighlighted = validFile.existsAsFile()
        && PkConvAudioProcessor::isSupportedKernelFileExtension (validFile);
    repaint();
}

void KernelDropGroup::fileDragExit (const juce::StringArray& files)
{
    juce::ignoreUnused (files);
    fileDropHighlighted = false;
    repaint();
}

void KernelDropGroup::filesDropped (const juce::StringArray& files, int x, int y)
{
    juce::ignoreUnused (x, y);
    fileDropHighlighted = false;
    repaint();
    if (files.size() != 1)
        return;
    const juce::File file (files[0]);
    if (file.existsAsFile() && onFileDropped != nullptr)
        onFileDropped (file);
}

void KernelDropGroup::paint (juce::Graphics& g)
{
    juce::GroupComponent::paint (g);
    if (fileDropHighlighted)
    {
        g.setColour (accentColour.withAlpha (0.68f));
        g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (ui (2.0f)),
                                ui (8.0f), ui (2.0f));
    }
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

void KernelAuditionButton::setPlaying (bool playingIn)
{
    if (playing == playingIn) return;
    playing = playingIn;
    repaint();
}

void KernelAuditionButton::paint (juce::Graphics& g)
{
    const auto diameter = static_cast<float> (juce::jmin (getWidth(), getHeight()));
    auto circle = juce::Rectangle<float> (0.0f, 0.0f, diameter, diameter);
    g.setColour (accentColour.withMultipliedAlpha (isEnabled() ? 1.0f : 0.45f));
    g.fillEllipse (circle);
    g.setColour (juce::Colours::white.withMultipliedAlpha (isEnabled() ? 1.0f : 0.6f));
    if (playing)
    {
        const auto barWidth = diameter * 0.16f;
        const auto barHeight = diameter * 0.46f;
        const auto gap = diameter * 0.12f;
        const auto x = (diameter - (barWidth * 2.0f + gap)) * 0.5f;
        const auto y = (diameter - barHeight) * 0.5f;
        g.fillRect (x, y, barWidth, barHeight);
        g.fillRect (x + barWidth + gap, y, barWidth, barHeight);
    }
    else
    {
        juce::Path triangle;
        triangle.startNewSubPath (diameter * 0.38f, diameter * 0.27f);
        triangle.lineTo (diameter * 0.70f, diameter * 0.50f);
        triangle.lineTo (diameter * 0.38f, diameter * 0.73f);
        triangle.closeSubPath();
        g.fillPath (triangle);
    }
}

void KernelAuditionButton::mouseUp (const juce::MouseEvent& event)
{
    if (isEnabled() && event.mouseWasClicked() && getLocalBounds().contains (event.getPosition())
        && onClick != nullptr)
        onClick();
}

KernelWaveform::KernelWaveform (juce::String titleIn, int stageIn, PkConvAudioProcessor& processorIn)
    : title (std::move (titleIn)), stage (stageIn), processor (processorIn)
{
    auditionButton.setName ("kernelAudition" + juce::String (stage + 1));
    auditionButton.onClick = [this]
    {
        if (processor.isAuditionPlaying (stage)) processor.pauseAudition (stage);
        else processor.playAudition (stage);
        repaint();
    };
    addAndMakeVisible (auditionButton);
}

void KernelWaveform::resized()
{
    auto area = getLocalBounds().reduced (ui (12), ui (9));
    area.removeFromTop (ui (22));
    const auto labelHeight = ui (20);
    const auto plotBottom = area.getBottom() - labelHeight - ui (6);
    const auto previousDiameter = ui (21);
    const auto diameter = juce::roundToInt (static_cast<float> (previousDiameter) * 1.5f);
    const auto previousX = getWidth() - ui (12) - previousDiameter;
    const auto previousY = plotBottom - ui (2) - previousDiameter;
    const auto diameterF = static_cast<float> (diameter);
    const auto previousDiameterF = static_cast<float> (previousDiameter);
    const auto centreX = static_cast<float> (previousX) + previousDiameterF * 0.5f - 8.0f;
    const auto centreY = static_cast<float> (previousY) + previousDiameterF * 0.5f;
    auditionButton.setBounds (juce::roundToInt (centreX - diameterF * 0.5f),
                              juce::roundToInt (centreY - diameterF * 0.5f), diameter, diameter);
    auditionButton.setEnabled (data.channelCount > 0 && data.waveform != nullptr);
}

void KernelWaveform::mouseDown (const juce::MouseEvent& event)
{
    if (data.durationSeconds <= 0.0) return;
    auto area = getLocalBounds().reduced (ui (12), ui (9));
    area.removeFromTop (ui (22));
    area.removeFromBottom (ui (18) + ui (6));
    const auto left = area.getX();
    const auto width = juce::jmax (1, area.getWidth());
    const auto seconds = event.x < left ? 0.0
        : data.durationSeconds * juce::jlimit (0.0, 1.0,
            static_cast<double> (event.x - left) / juce::jmax (1, width - 1));
    processor.setAuditionHome (stage, seconds);
    repaint();
}

void KernelWaveform::setData (PkConvAudioProcessor::KernelDisplayData dataIn,
                              juce::String loadErrorIn)
{
    const auto loadErrorChanged = loadError != loadErrorIn;
    loadError = std::move (loadErrorIn);
    if (data.waveform == dataIn.waveform
        && std::abs (data.durationSeconds - dataIn.durationSeconds) < 1.0e-12
        && data.channelCount == dataIn.channelCount)
    {
        data = std::move (dataIn);
        auditionButton.setEnabled (data.channelCount > 0 && data.waveform != nullptr);
        if (loadErrorChanged) repaint();
        return;
    }

    data = std::move (dataIn);
    auditionButton.setEnabled (data.channelCount > 0 && data.waveform != nullptr);
    repaint();
}

void KernelWaveform::setDecay (float decayValue)
{
    const auto next = juce::jlimit (0.0f, 1.0f, decayValue);
    if (std::abs (decay - next) > 1.0e-6f)
    {
        decay = next;
        repaint();
    }
}

void KernelWaveform::setBandEq (float centreFrequency, float gainDb)
{
    centreFrequency = juce::jlimit (50.0f, 12800.0f, centreFrequency);
    gainDb = juce::jlimit (-30.0f, 30.0f, gainDb);
    if (std::abs (bandCentreFrequency - centreFrequency) > 0.005f
        || std::abs (bandGainDb - gainDb) > 0.0005f)
    {
        bandCentreFrequency = centreFrequency;
        bandGainDb = gainDb;
        repaint();
    }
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
        if (loadError.isEmpty())
        {
            g.setFont (uiFont (16.0f));
            g.drawText ("No kernel loaded", area, juce::Justification::centred);
        }
        else if (loadError.startsWithIgnoreCase ("Missing kernel: "))
        {
            const auto headingFont = uiFont (28.0f, true);
            const auto pathFont = uiFont (28.0f);
            auto messageArea = area.reduced (ui (10), ui (6));
            const auto headingHeight = juce::roundToInt (headingFont.getHeight());
            auto pathLayoutArea = messageArea;
            pathLayoutArea.removeFromTop (headingHeight);

            const auto path = loadError.fromFirstOccurrenceOf (": ", false, false);
            const auto pathLines = wrapTextAtWidth (path, pathFont,
                                                     static_cast<float> (pathLayoutArea.getWidth()));
            const auto lineHeight = juce::roundToInt (pathFont.getHeight());
            const auto textHeight = lineHeight * static_cast<int> (pathLines.size());
            auto pathArea = pathLayoutArea.withSizeKeepingCentre (pathLayoutArea.getWidth(), textHeight);
            auto headingArea = messageArea.withY (pathArea.getY() - headingHeight)
                                           .withHeight (headingHeight);
            g.setFont (headingFont);
            g.drawText ("Missing Kernel", headingArea, juce::Justification::centred);
            g.setFont (pathFont);
            for (const auto& line : pathLines)
            {
                g.drawText (line, pathArea.removeFromTop (lineHeight), juce::Justification::centred);
            }
        }
        else
        {
            g.setFont (uiFont (14.0f));
            g.drawFittedText (loadError, area.reduced (ui (10), ui (6)),
                              juce::Justification::centred, 8, 0.85f);
        }
        return;
    }

    const auto labelHeight = ui (20);
    auto plot = area;
    plot.removeFromBottom (labelHeight + ui (6));
    const auto laneCount = data.channelCount == 2 ? 2 : 1;
    const auto laneHeight = plot.getHeight() / laneCount;
    const auto plotWidth = juce::jmax (1, plot.getWidth());
    auto labelFont = uiFont (10.0f);
    labelFont.setHeight (labelFont.getHeight() * 1.4f);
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

    if (data.waveform != nullptr && data.channelCount > 0
        && ! data.waveform->channels[0].samples.empty())
    {
        const auto sampleCount = juce::jmax (1, data.waveform->sourceSampleCount > 0
            ? data.waveform->sourceSampleCount
            : juce::roundToInt (data.durationSeconds * data.sampleRate));
        const auto top = static_cast<float> (plot.getY()) + ui (3.0f);
        const auto bottom = static_cast<float> (plot.getBottom()) - ui (1.0f);
        juce::Path decayTrace;
        for (int column = 0; column < plotWidth; ++column)
        {
            const auto sample = plotWidth <= 1 || sampleCount <= 1 ? 0
                : juce::roundToInt (static_cast<double> (column) * (sampleCount - 1)
                    / static_cast<double> (plotWidth - 1));
            const auto gain = PkConvAudioProcessor::decayEnvelopeGain (
                decay, sampleCount, data.sampleRate, sample);
            const auto y = bottom - (bottom - top) * gain;
            const auto x = static_cast<float> (plot.getX() + column);
            if (column == 0)
                decayTrace.startNewSubPath (x, y);
            else
                decayTrace.lineTo (x, y);
        }
        g.setColour (juce::Colour (0xffbd9498).withAlpha (0.9f));
        g.strokePath (decayTrace, juce::PathStrokeType (ui (1.0f)));

        if (std::abs (bandGainDb) > 0.0001f && data.sampleRate > 0.0)
        {
            constexpr auto minimumFrequency = 50.0f;
            const auto maximumFrequency = PkConvAudioProcessor::effectiveBandFrequency (
                12800.0f, data.sampleRate);
            const auto centre = PkConvAudioProcessor::effectiveBandFrequency (
                bandCentreFrequency, data.sampleRate);
            const auto frequencySpan = std::log (maximumFrequency / minimumFrequency);
            juce::Path eqTrace;
            for (int column = 0; column < plotWidth; ++column)
            {
                const auto proportion = plotWidth <= 1 ? 0.0f
                    : static_cast<float> (column) / static_cast<float> (plotWidth - 1);
                const auto frequency = minimumFrequency * std::exp (
                    frequencySpan * static_cast<double> (proportion));
                const auto response = juce::jlimit (-30.0f, 30.0f,
                    PkConvAudioProcessor::bandEqResponseDb (static_cast<float> (frequency),
                        centre, bandGainDb, data.sampleRate));
                const auto y = bottom - (bottom - top) * (response + 30.0f) / 60.0f;
                const auto x = static_cast<float> (plot.getX() + column);
                if (column == 0)
                    eqTrace.startNewSubPath (x, y);
                else
                    eqTrace.lineTo (x, y);
            }
            g.setColour (juce::Colour (0xff91ae9b).withAlpha (0.9f));
            g.strokePath (eqTrace, juce::PathStrokeType (ui (1.0f)));

            juce::String frequencyLabel;
            if (centre >= 1000.0f)
            {
                const auto kiloHertz = centre / 1000.0f;
                frequencyLabel = juce::String (kiloHertz,
                    std::abs (kiloHertz - std::round (kiloHertz)) < 0.05f ? 0 : 1) + "kHz";
            }
            else
                frequencyLabel = juce::String (juce::roundToInt (centre)) + "Hz";
            const auto font = uiFont (27.0f * 0.85f, false);
            const auto frequencyLabelHeight = font.getHeight() + ui (2.0f);
            const auto labelWidth = juce::GlyphArrangement::getStringWidth (font, frequencyLabel)
                + ui (4.0f);
            const auto centreX = static_cast<float> (plot.getX())
                + (plotWidth <= 1 ? 0.0f : static_cast<float> (plotWidth - 1)
                    * std::log (centre / minimumFrequency) / frequencySpan);
            const auto responseAtCentre = PkConvAudioProcessor::bandEqResponseDb (
                centre, centre, bandGainDb, data.sampleRate);
            const auto responseY = bottom - (bottom - top)
                * (juce::jlimit (-30.0f, 30.0f, responseAtCentre) + 30.0f) / 60.0f;
            auto labelY = bandGainDb > 0.0f ? responseY - frequencyLabelHeight - ui (3.0f)
                : responseY + ui (3.0f);
            labelY = juce::jlimit (top + ui (18.0f),
                bottom - frequencyLabelHeight - ui (3.0f), labelY);
            auto labelX = centreX < static_cast<float> (plot.getCentreX())
                ? centreX + ui (4.0f) : centreX - labelWidth - ui (4.0f);
            labelX = juce::jlimit (static_cast<float> (plot.getX()) + ui (3.0f),
                static_cast<float> (plot.getRight()) - labelWidth - ui (3.0f), labelX);
            g.setFont (font);
            g.setColour (juce::Colour (0xffffffff));
            g.drawFittedText (frequencyLabel,
                juce::Rectangle<int> (juce::roundToInt (labelX), juce::roundToInt (labelY),
                    juce::roundToInt (labelWidth), juce::roundToInt (frequencyLabelHeight)),
                juce::Justification::centred, 1);
        }
    }

    const auto markerX = [&] (double seconds)
    {
        return plot.getX() + juce::roundToInt (juce::jlimit (0.0, 1.0, seconds / data.durationSeconds)
            * static_cast<double> (plotWidth - 1));
    };
    g.setColour (juce::Colours::white.withAlpha (0.38f));
    g.drawVerticalLine (markerX (processor.getAuditionHead (stage)), (float) plot.getY(), (float) plot.getBottom());
    g.setColour (juce::Colours::white.withAlpha (0.9f));
    g.drawVerticalLine (markerX (processor.getAuditionHome (stage)), (float) plot.getY(), (float) plot.getBottom());
    auditionButton.setPlaying (processor.isAuditionPlaying (stage));
}

void SliderTouchListener::mouseDown (const juce::MouseEvent& event)
{
    auto* source = event.eventComponent;
    if (auto* slider = dynamic_cast<juce::Slider*> (source); slider != nullptr && slider->isEnabled()
        && onSliderTouched)
        onSliderTouched (slider);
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
    wetDryValue.setName ("wetDryValue");
    wetDryValue.setJustificationType (juce::Justification::centredRight);
    configureLabel (dspLoadLabel, "DSP Load: 0.0%", 20.0f);
    dspLoadLabel.setName ("dspLoadLabel");
    configureLabel (configurationLabel, "Configuration", 20.0f);
    configurationLabel.setName ("configurationLabel");
    configurationLabel.setJustificationType (juce::Justification::centredRight);
    configureLabel (blockProcessingLabel, "Block Processing", 20.0f);
    blockProcessingLabel.setName ("blockProcessingLabel");
    blockProcessingLabel.setJustificationType (juce::Justification::centredRight);
    const std::array<juce::Component*, 9> headerComponents {
        &titleLabel, &descriptionLabel, &buildTimestampLabel, &pluginOnToggle,
        &wetDryLabel, &wetDryValue, &dspLoadLabel, &configurationLabel, &blockProcessingLabel
    };
    for (auto* component : headerComponents)
        addAndMakeVisible (*component);
    for (int option = 0; option < 2; ++option)
    {
        auto& button = staticProcessingButtons[static_cast<size_t> (option)];
        button.setName (option == 0 ? "staticProcessingUniform" : "staticProcessingNonUniform");
        button.setClickingTogglesState (true);
        button.setRadioGroupId (6);
        button.onClick = [this, option]
        {
            if (auto* parameter = audioProcessor.parameters.getParameter ("staticProcessing"))
                parameter->setValueNotifyingHost (parameter->convertTo0to1 (static_cast<float> (option)));
            updateStaticProcessingControls();
        };
        addAndMakeVisible (button);
    }
    updateStaticProcessingControls();
    const auto* routing = audioProcessor.parameters.getRawParameterValue ("routing");
    for (int option = 0; option < 2; ++option)
    {
        auto& button = routingButtons[static_cast<size_t> (option)];
        button.setName (option == 0 ? "routingSerial" : "routingParallel");
        button.setClickingTogglesState (true);
        button.setRadioGroupId (5);
        button.setToggleState (routing != nullptr && juce::roundToInt (routing->load()) == option,
                               juce::dontSendNotification);
        button.onClick = [this, option]
        {
            if (auto* parameter = audioProcessor.parameters.getParameter ("routing"))
                parameter->setValueNotifyingHost (parameter->convertTo0to1 (static_cast<float> (option)));
            updateRoutingControls();
        };
        addAndMakeVisible (button);
    }

    pluginOnToggle.setName ("pluginOn");
    wetDrySlider.setName ("wetDry");
    wetDrySlider.setSliderStyle (juce::Slider::LinearHorizontal);
    wetDrySlider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    wetDrySlider.setRange (0.0, 1.0, 0.001);
    wetDrySlider.setDoubleClickReturnValue (true, 1.0);
    wetDrySlider.setColour (juce::Slider::trackColourId, accentColour);
    wetDrySlider.setColour (juce::Slider::backgroundColourId, inactiveTrackColour);
    addAndMakeVisible (wetDrySlider);

    constexpr auto blockSizeTooltip =
        "Uniform partition block size for both Static convolution stages. Dynamic convolution is unaffected.";
    configureLabel (blockSizeLabel, "Block Size", 18.0f);
    blockSizeLabel.setName ("blockSizeLabel");
    blockSizeLabel.setTooltip (blockSizeTooltip);
    blockSizeSelector.setName ("blockSize");
    blockSizeSelector.addItemList (
        juce::StringArray { "64", "128", "256", "512", "1K", "2K", "4K", "8K", "16K" }, 1);
    blockSizeSelector.setTooltip (blockSizeTooltip);
    blockSizeSelector.setColour (juce::ComboBox::backgroundColourId, juce::Colour (0xff51555a));
    blockSizeSelector.setColour (juce::ComboBox::outlineColourId, juce::Colour (0xff686c71));
    blockSizeSelector.setColour (juce::ComboBox::textColourId, primaryTextColour);
    blockSizeSelector.setColour (juce::ComboBox::arrowColourId, primaryTextColour);
    addAndMakeVisible (blockSizeLabel);
    addAndMakeVisible (blockSizeSelector);
    blockSizeAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment> (
        audioProcessor.parameters, "blockSize", blockSizeSelector);
    updateBlockSizeEnabledState();

    for (int stage = 0; stage < 2; ++stage)
    {
        auto i = static_cast<size_t> (stage);
        stageGroups[i].setText ("Convolution " + juce::String (stage + 1));
        stageGroups[i].setName ("stageGroup" + juce::String (stage + 1));
        stageGroups[i].onFileDropped = [this, stage] (const juce::File& file)
        {
            loadKernelFile (stage, file);
        };
        addAndMakeVisible (stageGroups[i]);
        loadButtons[i].setName ("loadKernel" + juce::String (stage + 1));
        clearButtons[i].setName ("clearKernel" + juce::String (stage + 1));
        loadButtons[i].onClick = [this, stage] { showKernelChooser (stage); };
        clearButtons[i].onClick = [this, stage] { audioProcessor.clearKernel (stage); };
        stageGroups[i].addAndMakeVisible (loadButtons[i]);
        stageGroups[i].addAndMakeVisible (clearButtons[i]);
        configureLabel (filenameLabels[i], "", 18.0f, secondaryTextColour);
        filenameLabels[i].setName ("kernelFilename" + juce::String (stage + 1));
        stageGroups[i].addAndMakeVisible (filenameLabels[i]);
        waveforms[i] = std::make_unique<KernelWaveform> ("Kernel " + juce::String (stage + 1), stage, audioProcessor);
        waveforms[i]->setName ("kernelWaveform" + juce::String (stage + 1));
        stageGroups[i].addAndMakeVisible (*waveforms[i]);

        configureLabel (convolutionTypeLabels[i], "Convolution Mode", 20.0f);
        stageGroups[i].addAndMakeVisible (convolutionTypeLabels[i]);

        const std::array<juce::String, 2> modeNames { "Static", "Dynamic" };
        const auto modeId = PkConvAudioProcessor::dynamicParameterId (stage, "Mode");
        const auto* modeValue = audioProcessor.parameters.getRawParameterValue (modeId);
        const auto initialMode = modeValue != nullptr ? juce::roundToInt (modeValue->load()) : 0;
        for (int option = 0; option < 2; ++option)
        {
            auto& modeButton = convolutionTypeButtons[i][static_cast<size_t> (option)];
            modeButton.setButtonText (modeNames[static_cast<size_t> (option)]);
            modeButton.setName ("convolutionType" + juce::String (stage + 1)
                                + modeNames[static_cast<size_t> (option)]);
            modeButton.setClickingTogglesState (true);
            modeButton.setRadioGroupId (1 + stage);
            modeButton.setToggleState (option == initialMode, juce::dontSendNotification);
            modeButton.onClick = [this, stage, option]
            {
                const auto id = PkConvAudioProcessor::dynamicParameterId (stage, "Mode");
                if (auto* parameter = audioProcessor.parameters.getParameter (id))
                    parameter->setValueNotifyingHost (parameter->convertTo0to1 (static_cast<float> (option)));
                updateDynamicControls (stage);
            };
            stageGroups[i].addAndMakeVisible (modeButton);

        }
        const std::array<juce::String, 5> leftNames { "Decay", "Band Freq", "Band Gain", "Pitch", "Comp Ratio" };
        const std::array<juce::String, 4> rightNames { "Window Size", "Progress", "Scatter", "Overlap" };
        const std::array<juce::String, 5> leftIds { "Decay", "BandFreq", "BandGain", "Pitch", "CompRatio" };
        const std::array<juce::String, 4> rightIds { "Window", "Speed", "Movement", "Overlap" };
        for (int control = 0; control < 5; ++control)
        {
            for (int side = 0; side < 2; ++side)
            {
                if (side == 1 && control == 4)
                    continue;
                const auto labelText = side == 0 ? leftNames[static_cast<size_t> (control)]
                                                 : rightNames[static_cast<size_t> (control)];
                const auto actualIndex = static_cast<size_t> (control + side * 5);
                auto& label = controlSliderLabels[i][actualIndex];
                configureLabel (label, labelText, 17.0f);
                label.setName (labelText + juce::String (stage + 1));
                stageGroups[i].addAndMakeVisible (label);
                auto& value = controlValueLabels[i][actualIndex];
                configureLabel (value, "", 16.0f);
                value.setName ((side == 0 ? "sharedValue" : "dynamicValue")
                    + juce::String (stage + 1) + juce::String (control + 1));
                value.setJustificationType (juce::Justification::centredRight);
                stageGroups[i].addAndMakeVisible (value);
                auto& slider = controlSliders[i][actualIndex];
                slider.setSliderStyle (juce::Slider::LinearHorizontal);
                slider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
                slider.setColour (juce::Slider::trackColourId, accentColour);
                slider.setColour (juce::Slider::backgroundColourId, inactiveTrackColour);
                slider.setColour (juce::Slider::thumbColourId, juce::Colour (0xffe1e4e8));
                const auto id = PkConvAudioProcessor::dynamicParameterId (stage,
                    side == 0 ? leftIds[static_cast<size_t> (control)] : rightIds[static_cast<size_t> (control)]);
                slider.setName (side == 0 ? "sharedControl" + juce::String (stage + 1)
                                                + juce::String (control + 1)
                                          : "dynamicControl" + juce::String (stage + 1)
                                                + juce::String (control + 1));
                if (side == 0 || control < 4)
                {
                    if (side == 0)
                    {
                        if (control == 0) slider.setRange (0.0, 1.0, 0.001);
                        else if (control == 1)
                            slider.setNormalisableRange ({ 50.0, 12800.0,
                                [] (double start, double end, double proportion)
                                {
                                    return start * std::pow (end / start,
                                        juce::jlimit (0.0, 1.0, proportion));
                                },
                                [] (double start, double end, double inputValue)
                                {
                                    return std::log (juce::jlimit (start, end, inputValue) / start)
                                        / std::log (end / start);
                                },
                                [] (double start, double end, double inputValue)
                                {
                                    return juce::jlimit (start, end,
                                        std::round (inputValue * 100.0) / 100.0);
                                } });
                        else if (control == 2) slider.setRange (-30.0, 30.0, 0.01);
                        else if (control == 3) slider.setRange (-24.0, 24.0, 1.0);
                        else slider.setNormalisableRange ({ 1.0, 100.0,
                            [] (double start, double end, double proportion)
                            {
                                return start * std::pow (end / start,
                                    juce::jlimit (0.0, 1.0, proportion));
                            },
                            [] (double start, double end, double inputValue)
                            {
                                return std::log (juce::jlimit (start, end, inputValue) / start)
                                    / std::log (end / start);
                            },
                            [] (double start, double end, double inputValue)
                            {
                                return juce::jlimit (start, end,
                                    std::round (inputValue * 10.0) / 10.0);
                            } });
                    }
                    else if (control == 0)
                        slider.setRange (1.0, static_cast<double> (maximumWindowCount()), 1.0);
                    else if (control == 1) slider.setRange (-4.0, 4.0, 0.01);
                    else if (control == 2) slider.setRange (0.0, 1.0, 0.001);
                    else slider.setRange (0.0, 50.0, 1.0);
                    const std::array<double, 5> sharedDefaults { 1.0, 1000.0, 0.0, 0.0, 1.0 };
                    const std::array<double, 4> dynamicDefaults {
                        static_cast<double> (defaultWindowCount()), 1.0, 0.0, 25.0 };
                    const auto resetValue = side == 0 ? sharedDefaults[static_cast<size_t> (control)]
                        : dynamicDefaults[static_cast<size_t> (control)];
                    slider.setDoubleClickReturnValue (true, resetValue);
                    if (side == 0 && control == 2)
                        slider.setSkewFactorFromMidPoint (0.0);
                    if (side == 0 || control < 4)
                    {
                        slider.setValue (audioProcessor.parameters.getRawParameterValue (id)->load(),
                                         juce::dontSendNotification);
                        slider.onValueChange = [this, stage, control, side, actualIndex, id]
                        {
                            if (! syncingDynamicControls)
                            {
                                if (auto* parameter = audioProcessor.parameters.getParameter (id))
                                    parameter->setValueNotifyingHost (parameter->convertTo0to1 (
                                        static_cast<float> (controlSliders[static_cast<size_t> (stage)]
                                            [actualIndex].getValue())));
                                if (side == 0 && control == 0)
                                    waveforms[static_cast<size_t> (stage)]->setDecay (
                                        static_cast<float> (controlSliders[static_cast<size_t> (stage)]
                                            [actualIndex].getValue()));
                                if (side == 0 && (control == 1 || control == 2))
                                    waveforms[static_cast<size_t> (stage)]->setBandEq (
                                        static_cast<float> (controlSliders[static_cast<size_t> (stage)][1].getValue()),
                                        static_cast<float> (controlSliders[static_cast<size_t> (stage)][2].getValue()));
                            }
                        updateControlValueDisplay (stage, control + side * 5);
                        };
                        stageGroups[i].addAndMakeVisible (slider);
                    }
                }
                updateControlValueDisplay (stage, control + side * 5);
            }
        }
        auto& keep = keepTailsButtons[i];
        auto& keepLabel = keepTailsLabels[i];
        configureLabel (keepLabel, "Keep Tails", 17.0f);
        keepLabel.setName ("keepTailsLabel" + juce::String (stage + 1));
        keepLabel.setJustificationType (juce::Justification::centredLeft);
        stageGroups[i].addAndMakeVisible (keepLabel);
        keep.setName ("keepTails" + juce::String (stage + 1));
        keep.setButtonText ({});
        keep.setToggleState (audioProcessor.parameters.getRawParameterValue (
            PkConvAudioProcessor::dynamicParameterId (stage, "KeepTails"))->load() >= 0.5f,
            juce::dontSendNotification);
        keep.onClick = [this, stage]
        {
            const auto id = PkConvAudioProcessor::dynamicParameterId (stage, "KeepTails");
            if (auto* parameter = audioProcessor.parameters.getParameter (id))
                parameter->setValueNotifyingHost (parameter->convertTo0to1 (
                    keepTailsButtons[static_cast<size_t> (stage)].getToggleState() ? 1.0f : 0.0f));
        };
        stageGroups[i].addAndMakeVisible (keep);
        updateDynamicControls (stage);
    }
    setResizable (true, true);
    setResizeLimits (1080, 624, 1440, 840);
    setSize (1248, 660);
    setWantsKeyboardFocus (true);
    sliderTouchListener.onSliderTouched = [this] (juce::Slider* slider)
    {
        lastTouchedSlider = slider;
        grabKeyboardFocus();
    };
    addMouseListener (&sliderTouchListener, true);
    updateStageDisplay (0);
    updateStageDisplay (1);
    startTimerHz (20);
}

PkConvAudioProcessorEditor::~PkConvAudioProcessorEditor()
{
    stopTimer();
    setLookAndFeel (nullptr);
}

bool PkConvAudioProcessorEditor::keyPressed (const juce::KeyPress& key)
{
    if (lastTouchedSlider == nullptr || ! lastTouchedSlider->isEnabled())
        return false;

    const auto keyCode = key.getKeyCode();
    if (keyCode != juce::KeyPress::leftKey && keyCode != juce::KeyPress::rightKey)
        return false;

    auto step = 0.01;
    const auto name = lastTouchedSlider->getName();
    if (name == "wetDry")
        step = 0.01;
    else if (name.contains ("sharedControl"))
    {
        if (name.endsWith ("2"))
            step = lastTouchedSlider->getValue() < 1000.0 ? 1.0 : 100.0;
        else if (name.endsWith ("3")) step = 0.01;
        else if (name.endsWith ("4")) step = 1.0;
        else if (name.endsWith ("5")) step = 0.1;
    }
    else if (name.contains ("dynamicControl"))
    {
        if (name.endsWith ("1")) step = 1.0;
        else if (name.endsWith ("2")) step = 0.01;
        else if (name.endsWith ("3")) step = 0.01;
        else if (name.endsWith ("4")) step = 1.0;
    }

    const auto direction = keyCode == juce::KeyPress::rightKey ? 1.0 : -1.0;
    const auto current = std::round (lastTouchedSlider->getValue() / step) * step;
    const auto target = juce::jlimit (lastTouchedSlider->getMinimum(),
        lastTouchedSlider->getMaximum(), current + direction * step);
    lastTouchedSlider->setValue (target, juce::sendNotificationSync);
    return true;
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
    g.setColour (juce::Colour (0xff56595d));
    for (size_t stage = 0; stage < stageGroups.size(); ++stage)
    {
        const auto& group = stageGroups[stage];
        const auto& top = controlSliderLabels[stage][0];
        const auto& bottom = controlSliderLabels[stage][9 - 1];
        const auto x = group.getX() + controlValueLabels[stage][4].getRight() + ui (10);
        const auto y1 = group.getY() + top.getY() + ui (3);
        const auto y2 = group.getY() + controlSliderLabels[stage][8].getBottom() - ui (3);
        juce::ignoreUnused (bottom);
        g.drawVerticalLine (x, static_cast<float> (y1), static_cast<float> (y2));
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
    auto dspRow = bounds.removeFromTop (ui (22));
    bounds.removeFromTop (ui (8));

    const auto gap = ui (16);
    const auto stageWidth = (bounds.getWidth() - gap) / 2;
    for (int stage = 0; stage < 2; ++stage)
    {
        auto stageBounds = bounds.removeFromLeft (stageWidth);
        if (stage == 0)
            bounds.removeFromLeft (gap);
        const auto index = static_cast<size_t> (stage);
        auto& stageGroup = stageGroups[index];
        stageGroup.setBounds (stageBounds);
        auto inner = stageGroup.getLocalBounds().reduced (ui (14), ui (28));
        auto buttonRow = inner.removeFromTop (ui (34));
        loadButtons[index].setBounds (buttonRow.removeFromLeft (ui (130)));
        buttonRow.removeFromLeft (ui (8));
        clearButtons[index].setBounds (buttonRow.removeFromRight (ui (120)));
        buttonRow.removeFromRight (ui (8));
        filenameLabels[index].setBounds (buttonRow.reduced (0, ui (5)));

        inner.removeFromTop (ui (6));
        auto controls = inner.removeFromBottom (ui (182));
        controls.setHeight (ui (198));
        inner.removeFromBottom (ui (6));
        waveforms[index]->setBounds (inner);

        auto selectorRow = controls.removeFromTop (ui (36));
        constexpr int selectorLabelGap = 9;
        const auto selectorRightInset = ui (12);
        auto& convolutionLabel = convolutionTypeLabels[index];
        const auto convolutionLabelWidth = juce::roundToInt (
            juce::GlyphArrangement::getStringWidth (convolutionLabel.getFont(),
                                                     convolutionLabel.getText()));
        const auto availableButtonWidth = juce::jmax (0, selectorRow.getWidth() - selectorRightInset
            - convolutionLabelWidth - selectorLabelGap);
        const auto modeWidth = juce::jmin (ui (250), availableButtonWidth / 2);
        const auto convolutionGroupX = selectorRow.getX() + ui (12);
        convolutionLabel.setBounds (convolutionGroupX, selectorRow.getY(),
                                    convolutionLabelWidth, selectorRow.getHeight());
        const auto modeX = convolutionGroupX + convolutionLabelWidth + selectorLabelGap;
        const auto modeSegmentWidth = modeWidth / 2;
        for (int option = 0; option < 2; ++option)
            convolutionTypeButtons[static_cast<size_t> (stage)][static_cast<size_t> (option)].setBounds (
                modeX + option * modeSegmentWidth, selectorRow.getY(), modeSegmentWidth,
                selectorRow.getHeight());

        controls.removeFromTop (ui (4));
        const auto sliderRowHeight = ui (28);
        const auto sliderGap = ui (1);
        const auto sliderStackHeight = sliderRowHeight * 5 + sliderGap * 4;
        controls.removeFromTop (juce::jmax (0, controls.getHeight() - sliderStackHeight));
        const auto centreGap = ui (22);
        auto left = controls.removeFromLeft ((controls.getWidth() - centreGap) / 2);
        controls.removeFromLeft (centreGap);
        auto right = controls;
        const auto positionColumn = [&] (juce::Rectangle<int> column, int side)
        {
            const auto labelWidth = juce::jmin (ui (82), column.getWidth() / 3);
            const auto valueWidth = ui (52);
            for (int rowIndex = 0; rowIndex < 5; ++rowIndex)
            {
                auto row = column.removeFromTop (sliderRowHeight);
                auto& label = controlSliderLabels[index][static_cast<size_t> (side * 5 + rowIndex)];
                auto& value = controlValueLabels[index][static_cast<size_t> (side * 5 + rowIndex)];
                label.setBounds (row.removeFromLeft (labelWidth));
                value.setBounds (row.removeFromRight (valueWidth));
                row.removeFromLeft (ui (3));
                if (side == 1 && rowIndex == 4)
                {
                    const auto rowBounds = row;
                    auto& tailsLabel = keepTailsLabels[index];
                    auto& tailsSwitch = keepTailsButtons[index];
                    const auto tailsTextWidth = juce::jmin (rowBounds.getWidth(), juce::roundToInt (
                        juce::GlyphArrangement::getStringWidth (uiFont (17.0f), "Keep Tails")) + ui (4));
                    tailsLabel.setBounds (rowBounds.withX (rowBounds.getX() - ui (3) - labelWidth)
                        .withWidth (tailsTextWidth));
                    const auto switchHeight = rowBounds.getHeight();
                    const auto switchWidth = juce::jmax (32, ui (48));
                    const auto switchHeightForLook = juce::jmax (18, ui (26));
                    const auto buttonWidth = switchWidth + ui (4);
                    const auto trackLeftInButton = static_cast<float> (buttonWidth)
                        - ui (2.0f) - static_cast<float> (switchWidth);
                    const auto offThumbCentreInButton = trackLeftInButton + ui (3.0f)
                        + (static_cast<float> (switchHeightForLook) - ui (6.0f)) * 0.5f;
                    const auto& scatterSlider = controlSliders[index][7];
                    const auto scatterThumbX = static_cast<float> (scatterSlider.getX())
                        + scatterSlider.getPositionOfValue (scatterSlider.getMinimum());
                    const auto switchX = juce::roundToInt (
                        scatterThumbX - offThumbCentreInButton) + 8;
                    tailsSwitch.setBounds (switchX, rowBounds.getY(), switchWidth + ui (4), switchHeight);
                    continue;
                }
                controlSliders[index][static_cast<size_t> (side * 5 + rowIndex)].setBounds (
                    row.reduced (ui (1), ui (2)));
                if (rowIndex < 4)
                    column.removeFromTop (sliderGap);
            }
        };
        positionColumn (left, 0);
        positionColumn (right, 1);
    }

    const auto routeButtonWidth = juce::jmax (ui (1), convolutionTypeButtons[0][0].getWidth());
    const auto routeButtonHeight = juce::jmax (ui (1), convolutionTypeButtons[0][0].getHeight());
    const auto controlY = dspRow.getCentreY() - 4 - routeButtonHeight / 2;
    const auto dspTextWidth = juce::roundToInt (juce::GlyphArrangement::getStringWidth (
        dspLoadLabel.getFont(), "DSP Load: 100.0%"));
    const auto dspWidth = juce::jmax (ui (150), dspTextWidth + ui (8));
    const auto configurationWidth = juce::roundToInt (juce::GlyphArrangement::getStringWidth (
        configurationLabel.getFont(), configurationLabel.getText()));
    const auto blockProcessingWidth = juce::roundToInt (juce::GlyphArrangement::getStringWidth (
        blockProcessingLabel.getFont(), blockProcessingLabel.getText()));
    const auto blockSizeLabelWidth = juce::roundToInt (juce::GlyphArrangement::getStringWidth (
        blockSizeLabel.getFont(), blockSizeLabel.getText()));
    const auto blockSizeComboWidth = ui (100);
    const auto buttonTextPadding = ui (18);
    const auto nonUniformWidth = juce::roundToInt (juce::GlyphArrangement::getStringWidth (
        uiFont (19.0f), staticProcessingButtons[1].getButtonText()));
    const auto staticButtonWidth = juce::jmax (routeButtonWidth, nonUniformWidth + buttonTextPadding);
    const auto staticButtonsWidth = staticButtonWidth * 2;
    constexpr int labelButtonGap = 6;
    constexpr int desiredGroupGap = 32;
    constexpr int desiredBlockSizeGroupGap = 16;
    const auto fixedWidth = dspWidth + configurationWidth + labelButtonGap + routeButtonWidth * 2
        + blockProcessingWidth + labelButtonGap + staticButtonsWidth + blockSizeLabelWidth
        + labelButtonGap + blockSizeComboWidth;
    const auto availableGapWidth = juce::jmax (0, dspRow.getWidth() - fixedWidth);
    const auto gapScale = juce::jmin (1.0f, static_cast<float> (availableGapWidth)
        / static_cast<float> (2 * desiredGroupGap + desiredBlockSizeGroupGap));
    const auto groupGap = juce::roundToInt (static_cast<float> (desiredGroupGap) * gapScale);
    const auto blockSizeGroupGap = juce::roundToInt (
        static_cast<float> (desiredBlockSizeGroupGap) * gapScale);
    dspLoadLabel.setBounds (dspRow.getX(), controlY, dspWidth, routeButtonHeight);
    configurationLabel.setBounds (dspLoadLabel.getRight() + groupGap, controlY,
                                  configurationWidth, routeButtonHeight);
    const auto routingX = configurationLabel.getRight() + labelButtonGap;
    for (int option = 0; option < 2; ++option)
        routingButtons[static_cast<size_t> (option)].setBounds (
            routingX + option * routeButtonWidth, controlY, routeButtonWidth, routeButtonHeight);
    blockProcessingLabel.setBounds (routingButtons[1].getRight() + groupGap, controlY,
                                    blockProcessingWidth, routeButtonHeight);
    for (int option = 0; option < 2; ++option)
        staticProcessingButtons[static_cast<size_t> (option)].setBounds (
            blockProcessingLabel.getRight() + labelButtonGap + option * staticButtonWidth,
            controlY, staticButtonWidth, routeButtonHeight);
    blockSizeLabel.setBounds (staticProcessingButtons[1].getRight() + blockSizeGroupGap,
                              controlY, blockSizeLabelWidth, routeButtonHeight);
    blockSizeSelector.setBounds (blockSizeLabel.getRight() + labelButtonGap,
                                 controlY, blockSizeComboWidth, routeButtonHeight);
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
        "*.wav;*.aif;*.aiff;*.mp3;*.m4a;*.mp4", true);
    fileChoosers[static_cast<size_t> (stage)]->launchAsync (
        juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safeThis, stage] (const juce::FileChooser& chooser)
        {
            if (safeThis == nullptr)
                return;
            const auto file = chooser.getResult();
            if (file.existsAsFile())
                safeThis->loadKernelFile (stage, file);
        });
}

void PkConvAudioProcessorEditor::loadKernelFile (int stage, const juce::File& file)
{
    if (stage < 0 || stage >= 2 || ! file.existsAsFile())
        return;
    rememberKernelFolder (file.getParentDirectory());
    audioProcessor.loadKernelFile (stage, file);
}

void PkConvAudioProcessorEditor::updateStageDisplay (int stage)
{
    const auto data = audioProcessor.getKernelDisplayData (stage);
    const auto index = static_cast<size_t> (stage);
    if (const auto* decay = audioProcessor.parameters.getRawParameterValue (
            PkConvAudioProcessor::dynamicParameterId (stage, "Decay")))
        waveforms[index]->setDecay (decay->load (std::memory_order_acquire));
    const auto* bandFreq = audioProcessor.parameters.getRawParameterValue (
        PkConvAudioProcessor::dynamicParameterId (stage, "BandFreq"));
    const auto* bandGain = audioProcessor.parameters.getRawParameterValue (
        PkConvAudioProcessor::dynamicParameterId (stage, "BandGain"));
    if (bandFreq != nullptr && bandGain != nullptr)
        waveforms[index]->setBandEq (bandFreq->load (std::memory_order_acquire),
                                     bandGain->load (std::memory_order_acquire));
    const auto font = filenameLabels[index].getFont();
    filenameLabels[index].setText (fitFilename (data.filename, font,
        static_cast<float> (filenameLabels[index].getWidth())), juce::dontSendNotification);
    filenameLabels[index].setTooltip (data.filename);
    waveforms[index]->setData (data, audioProcessor.getKernelLoadError (stage));
}

void PkConvAudioProcessorEditor::updateDynamicControls (int stage)
{
    const auto index = static_cast<size_t> (stage);
    const auto isDynamic = convolutionTypeButtons[index][1].getToggleState();
    if (isDynamic)
    {
        const auto* staticProcessing = audioProcessor.parameters.getRawParameterValue ("staticProcessing");
        if (staticProcessing != nullptr && juce::roundToInt (staticProcessing->load()) != 0)
            if (auto* parameter = audioProcessor.parameters.getParameter ("staticProcessing"))
                parameter->setValueNotifyingHost (parameter->convertTo0to1 (0.0f));
        updateStaticProcessingControls();
    }
    const auto textAlpha = isDynamic ? 1.0f : 0.42f;
    for (size_t control = 5; control < 9; ++control)
    {
        controlSliders[index][control].setEnabled (isDynamic);
        controlSliderLabels[index][control].setColour (juce::Label::textColourId,
            primaryTextColour.withMultipliedAlpha (textAlpha));
        controlValueLabels[index][control].setColour (juce::Label::textColourId,
            primaryTextColour.withMultipliedAlpha (textAlpha));
    }
    keepTailsButtons[index].setEnabled (isDynamic);
    keepTailsButtons[index].setAlpha (textAlpha);
    keepTailsLabels[index].setEnabled (isDynamic);
    keepTailsLabels[index].setColour (juce::Label::textColourId,
        primaryTextColour.withMultipliedAlpha (textAlpha));
}

void PkConvAudioProcessorEditor::updateRoutingControls()
{
    const auto* value = audioProcessor.parameters.getRawParameterValue ("routing");
    const auto selected = value != nullptr ? juce::jlimit (0, 1, juce::roundToInt (value->load())) : 0;
    for (int option = 0; option < 2; ++option)
        routingButtons[static_cast<size_t> (option)].setToggleState (
            option == selected, juce::dontSendNotification);
}

void PkConvAudioProcessorEditor::updateStaticProcessingControls()
{
    const auto* value = audioProcessor.parameters.getRawParameterValue ("staticProcessing");
    const auto selected = value != nullptr ? juce::jlimit (0, 1, juce::roundToInt (value->load())) : 0;
    for (int option = 0; option < 2; ++option)
        staticProcessingButtons[static_cast<size_t> (option)].setToggleState (
            option == selected, juce::dontSendNotification);
    updateBlockSizeEnabledState();
}

void PkConvAudioProcessorEditor::updateBlockSizeEnabledState()
{
    const auto* value = audioProcessor.parameters.getRawParameterValue ("staticProcessing");
    auto enabled = value == nullptr || juce::roundToInt (value->load()) == 0;
    for (int stage = 0; stage < 2; ++stage)
        if (const auto* mode = audioProcessor.parameters.getRawParameterValue (
                PkConvAudioProcessor::dynamicParameterId (stage, "Mode")))
            enabled = enabled || juce::roundToInt (mode->load()) == 1;
    const auto alpha = enabled ? 1.0f : 0.48f;
    blockSizeSelector.setEnabled (enabled);
    blockSizeSelector.setColour (juce::ComboBox::backgroundColourId,
                                 juce::Colour (0xff51555a).withMultipliedAlpha (alpha));
    blockSizeSelector.setColour (juce::ComboBox::outlineColourId,
                                 juce::Colour (0xff686c71).withMultipliedAlpha (alpha));
    blockSizeSelector.setColour (juce::ComboBox::textColourId,
                                 primaryTextColour.withMultipliedAlpha (alpha));
    blockSizeSelector.setColour (juce::ComboBox::arrowColourId,
                                 primaryTextColour.withMultipliedAlpha (alpha));
    blockSizeLabel.setColour (juce::Label::textColourId,
                              primaryTextColour.withMultipliedAlpha (alpha));
}

int PkConvAudioProcessorEditor::maximumWindowCount() const noexcept
{
    const std::array<int, 9> blocks { 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384 };
    const auto* choiceParameter = audioProcessor.parameters.getRawParameterValue ("blockSize");
    const auto blockChoice = juce::jlimit (0, 8, juce::roundToInt (
        choiceParameter != nullptr ? choiceParameter->load() : 2.0f));
    const auto rate = juce::jmax (1.0, audioProcessor.getActiveSampleRateForUI());
    const auto budget = static_cast<std::uint64_t> (std::floor (rate * 2.0));
    std::uint64_t capacity = 1;
    while (capacity * 2u <= budget) capacity *= 2u;
    const auto maximum = juce::jlimit (1, 999, static_cast<int> (
        capacity / static_cast<std::uint64_t> (blocks[static_cast<size_t> (blockChoice)])));
    return maximum;
}

int PkConvAudioProcessorEditor::defaultWindowCount() const noexcept
{
    const std::array<int, 9> blocks { 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384 };
    const auto* choiceParameter = audioProcessor.parameters.getRawParameterValue ("blockSize");
    const auto blockChoice = juce::jlimit (0, 8, juce::roundToInt (
        choiceParameter != nullptr ? choiceParameter->load() : 2.0f));
    const auto block = blocks[static_cast<size_t> (blockChoice)];
    const auto rate = juce::jmax (1.0, audioProcessor.getActiveSampleRateForUI());
    return juce::jlimit (1, maximumWindowCount(), juce::roundToInt (0.1 * rate / block));
}

void PkConvAudioProcessorEditor::updateControlValueDisplay (int stage, int control)
{
    const auto index = static_cast<size_t> (stage);
    const auto value = controlSliders[index][static_cast<size_t> (control)].getValue();
    juce::String text;
    if (control == 0) text = juce::String (value, 2);
    else if (control == 1) text = value >= 1000.0 ? juce::String (value / 1000.0, 1) + " kHz"
                                                  : juce::String (juce::roundToInt (value)) + " Hz";
    else if (control == 2 || control == 7)
    {
        const auto displayValue = control == 2 && std::abs (value) < 0.005 ? 0.0 : value;
        text = juce::String (displayValue, 2) + (control == 2 ? " dB" : "");
    }
    else if (control == 3)
    {
        const auto pitch = juce::roundToInt (value);
        text = juce::String (pitch >= 0 ? "+" : "") + juce::String (pitch) + " st";
    }
    else if (control == 4) text = juce::String (value, 1) + ":1";
    else if (control == 5)
    {
        const auto blockChoice = juce::roundToInt (audioProcessor.parameters.getRawParameterValue ("blockSize")->load());
        const std::array<int, 9> blocks { 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384 };
        const auto seconds = value * blocks[static_cast<size_t> (juce::jlimit (0, 8, blockChoice))]
            / juce::jmax (1.0, audioProcessor.getActiveSampleRateForUI());
        text = juce::String (juce::roundToInt (value)) + " (" +
            (seconds < 0.01 || seconds > 9.99 ? juce::String ("---") : juce::String (seconds, 2) + "s") + ")";
    }
    else if (control == 6) text = juce::String (value, 2) + "×";
    else if (control == 8) text = juce::String (juce::roundToInt (value)) + "%";
    controlValueLabels[index][static_cast<size_t> (control)].setText (text, juce::dontSendNotification);
}

void PkConvAudioProcessorEditor::timerCallback()
{
    syncingDynamicControls = true;
    if (const auto* blockSize = audioProcessor.parameters.getRawParameterValue ("blockSize"))
        blockSizeSelector.setSelectedItemIndex (juce::jlimit (0, 8,
            juce::roundToInt (blockSize->load())), juce::dontSendNotification);
    for (int stage = 0; stage < 2; ++stage)
    {
        const auto index = static_cast<size_t> (stage);
        waveforms[index]->repaint();
        const auto* mode = audioProcessor.parameters.getRawParameterValue (
            PkConvAudioProcessor::dynamicParameterId (stage, "Mode"));
        const auto modeIndex = mode != nullptr ? juce::jlimit (0, 1, juce::roundToInt (mode->load())) : 0;
        auto modeChanged = false;
        for (int option = 0; option < 2; ++option)
        {
            const auto desiredMode = option == modeIndex;
            modeChanged = modeChanged
                || convolutionTypeButtons[index][static_cast<size_t> (option)].getToggleState() != desiredMode;
            convolutionTypeButtons[index][static_cast<size_t> (option)].setToggleState (
                desiredMode, juce::dontSendNotification);
        }
        const std::array<juce::String, 5> leftNames { "Decay", "BandFreq", "BandGain", "Pitch", "CompRatio" };
        const std::array<juce::String, 4> rightNames { "Window", "Speed", "Movement", "Overlap" };
        for (int control = 0; control < 9; ++control)
        {
            const auto side = control / 5;
            const auto columnControl = control % 5;
            if (side == 1 && columnControl == 4)
                continue;
            const auto name = side == 0 ? leftNames[static_cast<size_t> (columnControl)]
                                        : rightNames[static_cast<size_t> (columnControl)];
            if (const auto* raw = audioProcessor.parameters.getRawParameterValue (
                    PkConvAudioProcessor::dynamicParameterId (stage, name)))
            {
                auto& slider = controlSliders[index][static_cast<size_t> (control)];
                if (control == 5)
                {
                    const std::array<int, 9> blocks { 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384 };
                    const auto blockChoice = juce::jlimit (0, 8, juce::roundToInt (
                        audioProcessor.parameters.getRawParameterValue ("blockSize")->load()));
                    const auto rate = juce::jmax (1.0, audioProcessor.getActiveSampleRateForUI());
                    const auto budget = static_cast<std::uint64_t> (std::floor (rate * 2.0));
                    std::uint64_t capacity = 1;
                    while (capacity * 2u <= budget) capacity *= 2u;
                    const auto maximum = juce::jlimit (1, 999, static_cast<int> (
                        capacity / static_cast<std::uint64_t> (blocks[static_cast<size_t> (blockChoice)])));
                    if (std::abs (slider.getMaximum() - maximum) > 0.001)
                        slider.setRange (1.0, static_cast<double> (maximum), 1.0);
                    slider.setDoubleClickReturnValue (true, static_cast<double> (defaultWindowCount()));
                }
                if (std::abs (slider.getValue() - raw->load()) > 0.0001)
                    slider.setValue (raw->load(), juce::dontSendNotification);
                updateControlValueDisplay (stage, control);
            }
        }
        const auto* keep = audioProcessor.parameters.getRawParameterValue (
            PkConvAudioProcessor::dynamicParameterId (stage, "KeepTails"));
        keepTailsButtons[index].setToggleState (keep != nullptr && keep->load() >= 0.5f, juce::dontSendNotification);
        if (const auto* decay = audioProcessor.parameters.getRawParameterValue (
                PkConvAudioProcessor::dynamicParameterId (stage, "Decay")))
            waveforms[index]->setDecay (decay->load());
        const auto* bandFreq = audioProcessor.parameters.getRawParameterValue (
            PkConvAudioProcessor::dynamicParameterId (stage, "BandFreq"));
        const auto* bandGain = audioProcessor.parameters.getRawParameterValue (
            PkConvAudioProcessor::dynamicParameterId (stage, "BandGain"));
        if (bandFreq != nullptr && bandGain != nullptr)
            waveforms[index]->setBandEq (bandFreq->load(), bandGain->load());
        if (modeChanged)
            updateDynamicControls (stage);
    }
    syncingDynamicControls = false;
    const auto wet = audioProcessor.parameters.getRawParameterValue ("wetDry")->load (std::memory_order_relaxed);
    wetDryValue.setText (juce::String (juce::roundToInt (wet * 100.0f)) + "%", juce::dontSendNotification);
    dspLoadLabel.setText ("DSP Load: " + juce::String (audioProcessor.getDspLoad(), 1) + "%",
                          juce::dontSendNotification);
    updateRoutingControls();
    updateStaticProcessingControls();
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

