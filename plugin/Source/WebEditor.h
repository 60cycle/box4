#pragma once
// The editor as the HTML page in ui/index.html, shown in a JUCE 8 WebView. The bridge contract is in the
// page's script: UI → host events "box4" {type: param|gesture|model|input|switch|pedal|expression|exprGesture|learn|
// forget|latching|invert|fullRange|learnDone|midiDefaults|unit|addRoms|romData|romDone|openUpdate|skipUpdate|openLink|noSupport},
// host → UI events "box4" {fn, args} calling window.box4.<fn>(...args).

#include <array>
#include <memory>
#include <vector>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_extra/juce_gui_extra.h>

#include "PluginProcessor.h"
#include "SupportNote.h"
#include "UpdateCheck.h"

class Fw4WebEditor : public juce::AudioProcessorEditor, public juce::FileDragAndDropTarget, private juce::Timer
{
public:
	explicit Fw4WebEditor(Fw4Processor& _p);
	~Fw4WebEditor() override;

	void resized() override;

	// Files dragged from the desktop. On Linux the page runs in WebKitGTK in another process, embedded with XEmbed:
	// the drag goes to the plugin window, never to the page, so the editor takes the drop and tells the page to
	// show it. Elsewhere the WebView takes drops itself and these are never called
	bool isInterestedInFileDrag(const juce::StringArray& _files) override;
	void fileDragEnter(const juce::StringArray& _files, int _x, int _y) override;
	void fileDragExit(const juce::StringArray& _files) override;
	void filesDropped(const juce::StringArray& _files, int _x, int _y) override;

	// false when this platform has no usable WebView: the processor falls back to the native editor
	static bool isSupported();

private:
	struct Browser;

	static juce::WebBrowserComponent::Options options(Fw4WebEditor& _self);
	void onUiEvent(const juce::var& _msg);
	void call(const juce::String& _fn, const juce::Array<juce::var>& _args);
	void pushAll();
	void timerCallback() override;
	void updateLeds();
	void sendLeds(uint32_t _leds, double _delayMs);
	void chooseRom();
	void pollLearn();
	void endLearn(const MidiMap::Binding* _learned);
	void finishRange();
	// what a knob shows: with a pedal plugged in, what plays between its heel and toe settings (0..1), else its parameter
	float shownKnob(int _i) const;
	void pedalToEnd();		// a knob taken hold of: the pedal goes to the end whose setting it sets

	juce::RangedAudioParameter* knobParam(int _i) const;
	juce::RangedAudioParameter* modelParam() const;
	juce::RangedAudioParameter* inputParam() const;
	juce::RangedAudioParameter* param(const char* _id) const { return m_proc.state().getParameter(_id); }

	Fw4Processor& m_proc;
	std::unique_ptr<Browser> m_browser;
	bool m_loaded = false;

	// what the page shows, to send only changes
	std::array<float, Fw4Processor::NumKnobs> m_sentKnobs{};
	int m_sentModel = -1, m_sentProduct = -2, m_sentInput = -1, m_sentNames = -1;
	uint32_t m_sentLeds = 0xffffffff, m_sentInstalled = 0xffffffff;	// LEDs: the state once every change sent is due
	double m_ledsDueMs = 0.0;				// when the last change sent is due
	juce::String m_sentStatus;
	std::array<bool, Fw4Processor::NumKnobs> m_dragging{};
	int m_sentPedal = -1;
	float m_sentExpression = -1.0f;
	bool m_exprDragging = false;
	juce::String m_sentMidi;
	uint32_t m_sentMidiCount = 0;				// MIDI messages seen so far: the page's light blinks for more
	int m_sentMidiTip = -1;				// the MIDI map as the page has it (JSON)

	// MIDI learn: the first message that came in, and when. A switch's controller is momentary when a value under 64
	// follows it within a moment; one message alone is a latching switch (see pollLearn)
	bool m_learnHave = false;
	Fw4Processor::MidiEvent m_learnFirst{};
	double m_learnAt = 0.0;
	int m_learnLo = 0, m_learnHi = 0;		// the expression pedal: the range of values seen

	std::unique_ptr<juce::FileChooser> m_chooser;
	std::vector<juce::MemoryBlock> m_dropped;	// files dropped on the page, until the last of them is here

	juce::SharedResourcePointer<UpdateCheck> m_updates;	// one for all windows of this process
	uint32_t m_updateSerial = ~0u;				// the update state the page shows
	SupportNote m_support;

	JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Fw4WebEditor)
};
