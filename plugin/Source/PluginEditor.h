#pragma once

#include <array>
#include <memory>

#include <juce_audio_processors/juce_audio_processors.h>

#include "PluginProcessor.h"

class Fw4Editor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
	explicit Fw4Editor(Fw4Processor& _p);
	~Fw4Editor() override;

	void paint(juce::Graphics& _g) override;
	void resized() override;

private:
	void timerCallback() override;
	void refreshLabels();
	void chooseRom();

	Fw4Processor& m_proc;
	int m_shownProduct = -2;

	juce::TextButton m_loadRom{"Add ROMs..."};
	juce::ComboBox m_unit;
	juce::Label m_status;
	juce::ComboBox m_model;
	std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> m_modelAttachment;
	juce::Label m_inputLabel{{}, "Input"};
	juce::ComboBox m_input;
	std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> m_inputAttachment;

	std::array<juce::Slider, Fw4Processor::NumKnobs> m_knobs;
	std::array<juce::Label, Fw4Processor::NumKnobs> m_knobLabels;
	std::array<std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>, Fw4Processor::NumKnobs> m_knobAttachments;

	// the expression pedal: plugged in, and where it stands
	juce::ToggleButton m_pedal{"Expression pedal"};
	juce::Slider m_expression;
	std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> m_pedalAttachment;
	std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> m_expressionAttachment;

	std::array<juce::TextButton, 4> m_switches;
	std::array<juce::Rectangle<float>, 4> m_ledAreas;
	uint32_t m_shownLeds = 0xffffffff;
	bool m_shownEngaged = false, m_shownBooted = false;

	std::unique_ptr<juce::FileChooser> m_chooser;
	juce::LookAndFeel_V4 m_laf;

	JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Fw4Editor)
};
