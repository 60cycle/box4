#pragma once

#include <array>
#include <atomic>
#include <memory>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

#include <juce_audio_processors/juce_audio_processors.h>

#include "MidiMap.h"
#include "Resampler.h"
#include "machine.h"

class Fw4Processor : public juce::AudioProcessor, private juce::AsyncUpdater, private juce::Timer
{
public:
	static constexpr int NumKnobs = 5;
	// ADC channel of each knob, in panel order (see dumps/NOTES.md, step 3)
	static constexpr std::array<int, NumKnobs> KnobAdc{0, 4, 1, 5, 2};
	static constexpr const char* KnobIds[NumKnobs] = {"knob1", "knob2", "knob3", "knob4", "knob5"};
	// Input: Auto gives an input side that stays silent the other side's signal (feedEmptySide); Stereo passes both
	// sides as they come
	static constexpr const char* InputId = "input";
	enum Input { InputAuto = 0, InputStereo = 1 };
	// the expression pedal: whether one is plugged in (off: an empty jack), and where it stands, 0 heel down to 1 toe
	// down. One pedal for whichever unit runs
	static constexpr const char* PedalId = "pedal";
	static constexpr const char* ExpressionId = "expression";

	// the fourth switch is TAP on the DL4 only: the MM4 and FM4 firmware has a fourth preset on it
	enum Footswitch { FsA = 1, FsB = 2, FsC = 3, FsTap = 4, FsD = FsTap };
	static bool hasPresetD(dl4::Product _p) { return _p != dl4::Product::DL4; }

	Fw4Processor();
	~Fw4Processor() override;

	// ROMs (message thread only). Images go into the RomLibrary; the plugin runs one unit at a time
	juce::String addRoms(const juce::Array<juce::File>& _items);			// returns a summary for the UI
	juce::String addRomData(const std::vector<juce::MemoryBlock>& _files);	// the contents of files dropped on the page
	// starts the unit in the background: the one that plays goes on until the new one has booted and settled on
	// the panel's settings, then the audio thread crossfades to it. False when that unit's image is not installed.
	// Every unit has a panel of its own: the controls move to where they stood when that unit last ran
	bool selectUnit(dl4::Product _p) { return startUnit(_p, true); }
	// the pedal that runs gets its factory presets back, as with the pedal's own factory reset: it starts again with
	// a blank EEPROM, into which the firmware writes them, and with the effect off. The panel stays as it is, and the
	// other pedals keep their presets. False with no pedal running
	bool restoreFactoryPresets() { return hasRom() && startUnit(product(), true, true); }
	// waits until the unit asked for last has started (an offline render does, before its first block)
	bool waitForUnit(int _timeoutMs) const { return m_bootDone.wait(_timeoutMs); }
	static uint32_t installedUnits();										// bit per dl4::Product
	juce::String romStatus() const { return m_romStatus; }
	bool hasRom() const { return m_product.load() >= 0; }
	dl4::Product product() const { return static_cast<dl4::Product>(std::max(0, m_product.load())); }

	// footswitch from the UI: down, then up. The audio thread holds each press at least ~0.1 s so that the
	// firmware's ladder filter sees it, even when down and up arrive in the same block
	void footswitch(int _state, bool _down)
	{
		if (_down) { m_pressState.store(_state); m_downState.store(_state); m_pressCount.fetch_add(1); }
		else if (m_downState.load() == _state) m_downState.store(0);
	}

	uint32_t leds() const { return m_starting.load() ? 0 : m_leds.load(); }
	// The LEDs as the firmware moves them, for an editor that shows them on time: the audio thread runs the pedal a
	// host block at a time, faster than real time, so what leds() says jumps by whole blocks. Every change carries the
	// machine frame it happened at, on a clock that runs on through changes of unit. One reader; changes made while a
	// unit starts are dropped (leds() says 0 then)
	struct LedChange { uint64_t frame; uint32_t leds; };
	int takeLedChanges(LedChange* _out, int _max);
	// that clock at the end of the last host block, the time then (Time::getMillisecondCounterHiRes) and the block's
	// length in ms
	struct LedClock { uint64_t frame = 0; double ms = 0.0, blockMs = 0.0; };
	LedClock ledClock() const;
	static constexpr double MachineRate = dl4::Machine::SampleRate;
	bool engaged() const { return m_engaged.load(); }
	// the preset that plays (a Footswitch), 0 = none or the effect off. Edited: a control moved away from it since it
	// loaded, which the firmware shows by blinking its LED off every 2 s
	int presetOn() const { return m_presetOn.load(); }
	bool presetEdited() const { return m_presetEdited.load(); }
	bool booted() const { return !m_starting.load() && m_booted.load(); }
	// what the firmware plays: the model and the five knobs as it keeps them (0..63)
	std::array<int, NumKnobs + 1> playing() const { return unpack(m_playing.load()); }
	// the same, toe down: what an expression pedal blends them into (with no pedal plugged in, a knob sets both)
	std::array<int, NumKnobs + 1> playingToe() const { return unpack(m_playingToe.load()); }

	juce::AudioProcessorValueTreeState& state() { return m_state; }

	// AudioProcessor
	void prepareToPlay(double _sampleRate, int _blockSize) override;
	void releaseResources() override {}
	bool isBusesLayoutSupported(const BusesLayout& _layouts) const override;
	void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

	juce::AudioProcessorEditor* createEditor() override;
	bool hasEditor() const override { return true; }

	const juce::String getName() const override { return JucePlugin_Name; }
	bool acceptsMidi() const override { return true; }
	bool producesMidi() const override { return false; }
	bool isMidiEffect() const override { return false; }
	double getTailLengthSeconds() const override { return 3.0; }

	int getNumPrograms() override { return 1; }
	int getCurrentProgram() override { return 0; }
	void setCurrentProgram(int) override {}
	const juce::String getProgramName(int) override { return {}; }
	void changeProgramName(int, const juce::String&) override {}

	void getStateInformation(juce::MemoryBlock& _dest) override;
	void setStateInformation(const void* _data, int _size) override;

	static juce::StringArray modelNames(dl4::Product _p);
	static juce::StringArray knobNames(dl4::Product _p);

	// the editor names the knobs for what they do in the selected model (true, the default) or as the pedal's panel
	// does. One setting for every instance, kept in the settings file
	static bool modelKnobNames();
	static void setModelKnobNames(bool _on);
	// whether the editor's pointer to MIDI has been answered (it shows until then). Kept in the settings file
	static bool midiTipSeen();
	static void setMidiTipSeen();

	// MIDI in (see MidiMap): one map for every instance, kept in the settings file. Message thread
	static const MidiMap& midiMap();
	static void setMidiBinding(int _target, const MidiMap::Binding& _b);
	static void resetMidiMap();
	// MIDI learn: while a target is being learned (-1 none), MIDI works nothing here and the controller and program
	// changes that come in are kept for the editor, which takes them
	struct MidiEvent { bool program; int channel, number, value; };
	void setLearning(int _target) { m_learnTarget.store(_target); }
	int learning() const { return m_learnTarget.load(); }
	int takeMidiEvents(MidiEvent* _out, int _max);
	// how many MIDI messages have come in, for the editor's MIDI light: it blinks when this changes
	uint32_t midiCount() const { return m_midiCount.load(std::memory_order_relaxed); }

	// tests: the file that keeps the units' memories from one run to the next, in place of the user's own. To be
	// called before the first instance exists
	static void setSettingsFile(const juce::File& _file);

private:
	static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();
	static std::array<int, NumKnobs + 1> unpack(uint64_t _v)
	{
		std::array<int, NumKnobs + 1> r{};
		for (size_t i = r.size(); i-- > 0; _v >>= 8) r[i] = static_cast<int>(_v & 0xff);
		return r;
	}
	// The settings file: one for every instance in this process, open as long as one of them lives (with none, a call
	// opens and closes it). It must not be a static. The file is a juce::Timer, and a static is destroyed only while
	// the process ends, when Windows has already ended JUCE's timer thread: JUCE then waits for that thread without
	// limit, and a host that ends with the plugin still loaded never ends
	struct Settings final : juce::PropertiesFile { Settings(); };
	static juce::SharedResourcePointer<Settings> settings() { return {}; }

	using Eeprom = std::array<uint16_t, 64>;
	using Toe = std::array<int, NumKnobs>;		// the toe-down settings of the knobs, 0..63

	// the selector and the knobs, as the parameters have them
	struct Panel
	{
		int model = 7;
		std::array<float, NumKnobs> knobs{0.5f, 0.5f, 0.5f, 0.5f, 0.5f};
		// the expression pedal: the same for every unit, so not part of what a unit remembers
		bool pedal = false;
		float expression = 0.0f;
	};

	// a pedal and the panel as it was last applied to it. The boot thread owns it while it starts, then the audio
	// thread does
	struct Unit
	{
		std::unique_ptr<dl4::Machine> machine;
		int product = -1;
		uint32_t id = 0;						// see m_memoryWriter
		uint64_t frame = 0;						// machine frames since boot
		uint64_t memoryCopyAt = 0;				// frame of the next copy into m_eeproms and m_presets
		int preset = 0;							// the preset that is on (a Footswitch), 0 = effect off. Pressed at startup
		uint64_t darkAt = 0;					// frame its LED last went dark with the effect on (edited), 0 = not since a press
		std::array<int, NumKnobs> appliedAdc{};	// what the pedal's knobs read
		std::array<int, NumKnobs> panelAdc{};	// the panel's knobs as ADC values, when last applied
		// ADC value of a knob that followed a preset, -1 = none. The pedal's own knob stays where it is then: the
		// firmware takes any move after a load for an edit, even onto the preset's own value
		std::array<int, NumKnobs> followedAdc{-1, -1, -1, -1, -1};
		std::array<uint64_t, NumKnobs> nudgeBackAt{};	// frame to put a knob moved off back, 0 = none
		// the firmware plays another value than the pedal's knob reads (a preset or tap tempo the panel followed),
		// until the knob moves again
		std::array<bool, NumKnobs> detached{};
		// frame the panel last moved a knob or the selector at (not a control that followed a preset), see m_followFrom
		std::array<uint64_t, NumKnobs> knobMovedAt{};
		uint64_t modelMovedAt = 0;
		int appliedModel = -1;
		int selectorModel = -1;					// where the pedal's selector stands, see applyControls
		int presetModel = -1;					// model of the preset the panel is about to follow
		uint64_t selectorBackAt = 0;			// frame to turn the selector back onto appliedModel, 0 = none
		uint64_t duckUntil = 0;					// frame up to which the input plays in place of the output, over a model load
		int currentSwitch = 0;					// ladder state applied to the machine
		int heldFrames = 0;
		bool autoRelease = false;				// startup presses release on their own
		// startup steps, all done before the audio thread gets the unit: 0 press preset, 1 nudge knobs, 2 set knobs,
		// 3 set model; a plugged-in expression pedal: 4 to toe, 5 nudge knobs, 6 knobs to toeAdc, 7 to where it stands
		struct Action { uint64_t frame; int kind; };
		std::vector<Action> actions;
		// the expression input: what it reads (ADC, ExpressionNone: no pedal), and a pedal that has just been plugged in
		// on its way to heel and toe (see applyExpression): 1 at heel, 2 at toe, 0 done
		int exprAdc = -1;
		std::array<int, NumKnobs> toeAdc{};		// the toe-down settings it had, as ADC values (haveToe)
		bool haveToe = false;
		int exprSweep = 0;
		uint64_t exprSweepAt = 0;				// frame of its next step
	};

	bool startUnit(dl4::Product _p, bool _gesture, bool _factory = false);
	void bootUnit(const dl4::Image& _image, const std::optional<Eeprom>& _eeprom, const std::optional<Toe>& _toe, int _preset, uint32_t _id);	// boot thread
	void adoptUnit(Unit* _u);				// audio thread
	void retireOldUnit();					// audio thread
	void collectRetired();
	void runMachine(size_t _frames);
	void applyControls(Unit& _u, const Panel& _panel, bool _force);
	void applyExpression(Unit& _u, const Panel& _panel, bool _force);
	void handleMidi(const juce::MidiBuffer& _midi);		// audio thread
	static MidiMap& midiMapToChange();
	Panel panelNow() const;
	void setPanel(const Panel& _panel, bool _gesture);
	static void turnSelector(Unit& _u, int _model);
	static int nextTo(int _model) { return _model > 0 ? _model - 1 : 1; }	// never the DL4's Loop Sampler
	void startupSteps(Unit& _u);
	void releaseSwitch(Unit& _u, size_t _frames);
	void copyMemory(Unit& _u);
	void handleAsyncUpdate() override;		// moves the controls to the settings a preset loaded, frees a retired unit

	// The units' memories as text, under the names they have in the state and in the settings file: panel_<unit>,
	// preset_<unit>, eeprom_<unit>, toe_<unit>
	using Memory = std::vector<std::pair<juce::String, juce::String>>;
	Memory memory() const;
	void setMemory(const std::function<juce::String(const juce::String&)>& _get);	// what is missing stays as it is
	void keepMemory();						// into the settings file, when this instance changed it
	void timerCallback() override { keepMemory(); }

	juce::SharedResourcePointer<Settings> m_settings;	// keeps the settings file open, see Settings
	juce::AudioProcessorValueTreeState m_state;

	// the unit that plays and everything the audio thread does with it
	juce::SpinLock m_lock;
	std::unique_ptr<Unit> m_unit;
	std::unique_ptr<Unit> m_old;			// the unit before it, while the crossfade lasts
	int m_fadeLeft = 0;						// machine frames of crossfade to go
	uint32_t m_seenPresses = 0;
	// a preset switch pressed from the UI: once the firmware has loaded the preset, the controls follow it
	uint64_t m_followAt = 0;				// machine frame to stop watching for loaded settings at, 0 = none
	uint64_t m_followFrom = 0;				// machine frame of the press: a control the panel moved since is not followed
	uint64_t m_followStill = 0;				// machine frame the settings last changed at
	dl4::Machine::Settings m_followSeen{};	// the settings as last seen while watching
	bool m_followOnRelease = false;			// read them once more after the switch comes up
	dl4::Machine::Settings m_beforePress{};

	StreamResampler m_toMachine, m_fromMachine;
	std::vector<float> m_inL, m_inR, m_mIn, m_mOut, m_mOld, m_outL, m_outR;
	double m_hostRate = 48000.0;
	float m_wetGain = 0.0f;
	float m_duck = 0.0f;					// share of the unit's input in its output while a model loads, see duckUntil
	std::vector<float> m_dryL, m_dryR;		// the input, delayed by the reported latency (a ring)
	size_t m_dryPos = 0;
	// one cable in the Left/Mono jack: the pedal plays it on both sides. An input side that stays silent while the
	// other plays is taken for an empty jack, and gets the other's signal (feedEmptySide)
	std::vector<float> m_srcL, m_srcR;		// the input as the pedal gets it
	size_t m_silentL = 0, m_silentR = 0;	// host samples each side has been silent for
	int m_emptySide = 0;					// 0 none, 1 left, 2 right: the side that takes the other's signal
	float m_fillL = 0.0f, m_fillR = 0.0f;	// share of the other side's signal in each side, ramped
	void feedEmptySide(const float* _l, const float* _r, int _n, bool _auto);

	// starting a unit: one boot at a time on its own thread, a newer request ends an older one. Units change hands
	// through these two slots, so that the audio thread never waits and never frees one
	juce::ThreadPool m_bootPool{1};
	juce::CriticalSection m_bootLock;		// asking for a unit and handing one over, never the audio thread
	std::atomic<uint32_t> m_bootId{0};		// id of the unit asked for last
	std::atomic<Unit*> m_ready{nullptr};	// booted, for the audio thread to take
	std::atomic<Unit*> m_retired{nullptr};	// faded out, to be freed off the audio thread
	std::atomic<bool> m_starting{false};
	juce::WaitableEvent m_bootDone{true};

	// shared with the UI and the state
	std::atomic<int> m_product{-1};
	std::atomic<int> m_pressState{0}, m_downState{0};
	std::atomic<uint32_t> m_pressCount{0};
	std::atomic<uint32_t> m_leds{0};
	// LED changes for the editor: written by the audio thread, a full ring drops the newest
	static constexpr int LedRing = 256;
	std::array<LedChange, LedRing> m_ledRing{};
	juce::AbstractFifo m_ledFifo{LedRing};
	uint32_t m_ringLeds = 0;				// audio thread: the state last put into the ring
	uint64_t m_clockFrames = 0;				// audio thread: machine frames run, all units together
	std::atomic<uint32_t> m_clockSeq{0};	// odd while the audio thread writes the three below
	std::atomic<uint64_t> m_clockFrame{0};
	std::atomic<double> m_clockMs{0.0}, m_clockBlockMs{0.0};
	std::atomic<uint64_t> m_playing{0}, m_playingToe{0};
	std::atomic<bool> m_engaged{false}, m_booted{false};
	std::atomic<int> m_presetOn{0};
	std::atomic<bool> m_presetEdited{false};
	std::atomic<bool> m_followPending{false};
	std::atomic<uint32_t> m_followUnit{0};	// id of the unit the controls are to follow
	std::atomic<int> m_followModel{0};		// -1: the selector stays as it is
	std::array<std::atomic<int>, NumKnobs> m_followKnobs{};	// 0..63, -1: the knob stays as it is
	// What each unit remembers while another one runs, in the state and (for new instances) in the settings file:
	// its EEPROM (the presets stored on the pedal), the preset that was on, its panel as it stood, stored in a
	// preset or not, and the toe-down settings that went with it. The running unit's EEPROM and preset are copied by the audio thread
	mutable juce::SpinLock m_memoryLock;
	std::array<Eeprom, 3> m_eeproms{};
	std::array<bool, 3> m_haveEeprom{};
	std::array<int, 3> m_presets{FsA, FsA, FsA};
	std::array<Toe, 3> m_toes{};
	std::array<bool, 3> m_haveToe{};
	// the unit that may write these copies: a unit that is on its way out must not overwrite what its successor
	// started from (0: none, a restored state waits for the unit that will load it)
	std::array<uint32_t, 3> m_memoryWriter{};
	std::array<Panel, 3> m_panels{};
	std::array<bool, 3> m_havePanel{};
	// the unit whose panel the parameters are; its entry in m_panels is not up to date. -1: none, all are in m_panels
	std::atomic<int> m_panelUnit{-1};
	juce::CriticalSection m_keptLock;
	Memory m_keptMemory;					// as this instance last wrote or found it in the settings file
	juce::String m_romStatus{"No ROM installed"};
	// MIDI learn: the target (-1 none) and what came in meanwhile, written by the audio thread (a full ring drops the newest)
	std::atomic<int> m_learnTarget{-1};
	std::atomic<uint32_t> m_midiCount{0};
	static constexpr int MidiRing = 64;
	std::array<MidiEvent, MidiRing> m_midiRing{};
	juce::AbstractFifo m_midiFifo{MidiRing};
	juce::String afterImport(const juce::String& _summary);

	JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Fw4Processor)
};
