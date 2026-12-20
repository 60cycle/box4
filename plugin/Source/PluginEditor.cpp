#include "PluginEditor.h"

namespace
{
	const juce::Colour g_panel{0xff2b2d31};
	const juce::Colour g_face{0xff1e1f22};
	const juce::Colour g_accent{0xffe08a2c};
	const juce::Colour g_text{0xffd8d8d8};

	// footswitch → latch output of its LED (A, B, C, Tap)
	constexpr std::array<uint32_t, 4> g_ledBits{8, 4, 2, 1};
	constexpr std::array<int, 4> g_switchStates{Fw4Processor::FsA, Fw4Processor::FsB, Fw4Processor::FsC, Fw4Processor::FsTap};
	const char* g_switchNames[4] = {"A", "B", "C", "TAP"};
}

Fw4Editor::Fw4Editor(Fw4Processor& _p) : AudioProcessorEditor(_p), m_proc(_p)
{
	m_laf.setColour(juce::Slider::rotarySliderFillColourId, g_accent);
	m_laf.setColour(juce::Slider::rotarySliderOutlineColourId, g_face);
	m_laf.setColour(juce::Slider::thumbColourId, g_text);
	m_laf.setColour(juce::ComboBox::backgroundColourId, g_face);
	m_laf.setColour(juce::TextButton::buttonColourId, g_face);
	setLookAndFeel(&m_laf);

	addAndMakeVisible(m_loadRom);
	m_loadRom.onClick = [this] { chooseRom(); };

	m_status.setColour(juce::Label::textColourId, g_text);
	m_status.setFont(juce::Font(13.0f));
	addAndMakeVisible(m_status);

	addAndMakeVisible(m_model);
	addAndMakeVisible(m_unit);

	m_inputLabel.setColour(juce::Label::textColourId, g_text);
	m_inputLabel.setJustificationType(juce::Justification::centredRight);
	addAndMakeVisible(m_inputLabel);
	m_input.addItemList({"Auto", "Stereo"}, 1);
	m_input.setTooltip("Auto: a signal on one input side only, like a guitar on one channel, plays on both sides. Stereo: left and right stay apart");
	addAndMakeVisible(m_input);
	m_inputAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(m_proc.state(), Fw4Processor::InputId, m_input);
	m_unit.onChange = [this]
	{
		const int id = m_unit.getSelectedId();
		if (id > 0 && (!m_proc.hasRom() || id - 1 != static_cast<int>(m_proc.product())))
		{
			m_proc.selectUnit(static_cast<dl4::Product>(id - 1));
			m_shownProduct = -2;
			refreshLabels();
		}
	};
	for (int k = 0; k < Fw4Processor::NumKnobs; ++k)
	{
		auto& s = m_knobs[static_cast<size_t>(k)];
		s.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
		s.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
		s.setPopupDisplayEnabled(true, false, this);
		addAndMakeVisible(s);
		m_knobAttachments[static_cast<size_t>(k)] = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(m_proc.state(), Fw4Processor::KnobIds[k], s);

		auto& l = m_knobLabels[static_cast<size_t>(k)];
		l.setJustificationType(juce::Justification::centred);
		l.setColour(juce::Label::textColourId, g_text);
		addAndMakeVisible(l);
	}
	for (size_t i = 0; i < m_switches.size(); ++i)
	{
		auto& b = m_switches[i];
		b.setButtonText(g_switchNames[i]);
		const int state = g_switchStates[i];
		b.onStateChange = [this, state, &b] { m_proc.footswitch(state, b.isDown()); };
		addAndMakeVisible(b);
	}

	m_pedal.setColour(juce::ToggleButton::textColourId, g_text);
	m_pedal.setTooltip("Plugged in: the slider rocks the pedal from heel to toe. Out: a knob sets heel and toe alike");
	addAndMakeVisible(m_pedal);
	m_pedalAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(m_proc.state(), Fw4Processor::PedalId, m_pedal);
	m_expression.setSliderStyle(juce::Slider::LinearHorizontal);
	m_expression.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
	m_expression.setPopupDisplayEnabled(true, false, this);
	addAndMakeVisible(m_expression);
	m_expressionAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(m_proc.state(), Fw4Processor::ExpressionId, m_expression);

	refreshLabels();
	setSize(640, 420);
	startTimerHz(30);
}

Fw4Editor::~Fw4Editor()
{
	setLookAndFeel(nullptr);
}

void Fw4Editor::refreshLabels()
{
	const int product = m_proc.hasRom() ? static_cast<int>(m_proc.product()) : -1;
	if (product == m_shownProduct)
		return;
	m_shownProduct = product;

	const auto p = m_proc.hasRom() ? m_proc.product() : dl4::Product::DL4;
	m_switches[3].setButtonText(Fw4Processor::hasPresetD(p) ? "D" : "TAP");
	m_modelAttachment.reset();
	m_model.clear(juce::dontSendNotification);
	m_unit.clear(juce::dontSendNotification);
	const auto installed = Fw4Processor::installedUnits();
	const char* unitLabels[3] = {"DL4", "MM4", "FM4"};
	for (int u = 0; u < 3; ++u)
	{
		m_unit.addItem(unitLabels[u], u + 1);
		m_unit.setItemEnabled(u + 1, (installed >> u & 1) != 0);
	}
	if (m_proc.hasRom())
		m_unit.setSelectedId(static_cast<int>(m_proc.product()) + 1, juce::dontSendNotification);
	const auto names = Fw4Processor::modelNames(p);
	for (int i = 0; i < names.size(); ++i)
		m_model.addItem(names[i], i + 1);
	m_modelAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(m_proc.state(), "model", m_model);

	const auto knobs = Fw4Processor::knobNames(p);
	for (size_t k = 0; k < m_knobLabels.size(); ++k)
		m_knobLabels[k].setText(knobs[static_cast<int>(k)], juce::dontSendNotification);
	m_status.setText(m_proc.romStatus(), juce::dontSendNotification);
}

void Fw4Editor::chooseRom()
{
	m_chooser = std::make_unique<juce::FileChooser>("Add EPROM images (64 KB .bin, or .zip)", juce::File::getSpecialLocation(juce::File::userHomeDirectory), "*");
	m_chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
		| juce::FileBrowserComponent::canSelectMultipleItems, [this](const juce::FileChooser& _fc)
	{
		const auto files = _fc.getResults();
		if (files.isEmpty())
			return;
		const auto summary = m_proc.addRoms(files);
		m_shownProduct = -2;
		refreshLabels();
		m_status.setText(summary, juce::dontSendNotification);
	});
}

void Fw4Editor::timerCallback()
{
	refreshLabels();
	const auto leds = m_proc.leds();
	const bool engaged = m_proc.engaged(), booted = m_proc.booted();
	if (leds != m_shownLeds || engaged != m_shownEngaged || booted != m_shownBooted)
	{
		m_shownLeds = leds;
		m_shownEngaged = engaged;
		m_shownBooted = booted;
		repaint();
	}
}

void Fw4Editor::paint(juce::Graphics& _g)
{
	_g.fillAll(g_panel);
	_g.setColour(g_text);
	_g.setFont(juce::Font(22.0f, juce::Font::bold));
	_g.drawText("Box4", 16, 10, 110, 30, juce::Justification::centredLeft);
	_g.setFont(juce::Font(12.0f));
	_g.setColour(g_text.withAlpha(0.6f));
	const juce::String state = !m_proc.hasRom() ? "load an EPROM image to start"
		: !m_shownBooted ? "booting..." : m_shownEngaged ? "effect on" : "effect off (dry)";
	_g.drawText(state, getWidth() - 220, 14, 204, 20, juce::Justification::centredRight);

	// the legal notices an interactive program has to show (the WebView editor has them under "About")
	_g.drawFittedText("Box4 (c) 2026 Patrick Demichiel. Free software under the GNU AGPL, version 3, with NO WARRANTY.\n"
		"DL4, MM4 and FM4 are trademarks of Yamaha Guitar Group, Inc. (Line 6). Not affiliated or endorsed.",
		16, getHeight() - 46, getWidth() - 32, 34, juce::Justification::centredLeft, 2);

	for (size_t i = 0; i < m_ledAreas.size(); ++i)
	{
		const bool on = (m_shownLeds & g_ledBits[i]) != 0;
		_g.setColour(on ? (i == 3 ? juce::Colour(0xffff3b30) : juce::Colour(0xff4cd964)) : g_face);
		_g.fillEllipse(m_ledAreas[i]);
		_g.setColour(juce::Colours::black.withAlpha(0.5f));
		_g.drawEllipse(m_ledAreas[i], 1.0f);
	}
}

void Fw4Editor::resized()
{
	auto r = getLocalBounds().reduced(16);
	auto top = r.removeFromTop(30);
	top.removeFromLeft(120);
	m_loadRom.setBounds(top.removeFromLeft(110).reduced(0, 2));
	top.removeFromLeft(10);
	m_status.setBounds(top.removeFromLeft(260));

	r.removeFromTop(14);
	auto row = r.removeFromTop(28);
	m_unit.setBounds(row.removeFromLeft(90));
	row.removeFromLeft(10);
	m_model.setBounds(row.removeFromLeft(220));
	m_input.setBounds(row.removeFromRight(90));
	m_inputLabel.setBounds(row.removeFromRight(60));

	r.removeFromTop(14);
	auto knobs = r.removeFromTop(130);
	const int w = knobs.getWidth() / Fw4Processor::NumKnobs;
	for (size_t k = 0; k < m_knobs.size(); ++k)
	{
		auto cell = knobs.removeFromLeft(w);
		m_knobLabels[k].setBounds(cell.removeFromBottom(20));
		m_knobs[k].setBounds(cell.reduced(8));
	}

	r.removeFromTop(16);
	auto sw = r.removeFromTop(64);
	const int sw4 = sw.getWidth() / 4;
	for (size_t i = 0; i < m_switches.size(); ++i)
	{
		auto cell = sw.removeFromLeft(sw4).reduced(14, 0);
		auto led = cell.removeFromTop(16);
		m_ledAreas[i] = led.withSizeKeepingCentre(12, 12).toFloat();
		m_switches[i].setBounds(cell.reduced(0, 4));
	}

	r.removeFromTop(12);
	auto ex = r.removeFromTop(26);
	m_pedal.setBounds(ex.removeFromLeft(160));
	m_expression.setBounds(ex.reduced(0, 2));
}
