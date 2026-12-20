#pragma once
// MIDI in: which message works which control of the pedal. A MIDI pedal belongs to the rig, not to a song, so there is
// one map for every instance, kept in the settings file (Fw4Processor::midiMap). The message thread changes it; the
// audio thread looks messages up in tables it reads without waiting.

#include <array>
#include <atomic>
#include <cstdint>

#include <juce_core/juce_core.h>

class MidiMap
{
public:
	// the four footswitches (A, B, C and TAP or D), the expression pedal and the five knobs
	enum Target { Switch1, Switch2, Switch3, Switch4, Expression, Knob1, Knob2, Knob3, Knob4, Knob5, NumTargets };
	static bool isSwitch(const int _t) { return _t >= Switch1 && _t <= Switch4; }
	static bool isKnob(const int _t) { return _t >= Knob1 && _t <= Knob5; }
	static bool isContinuous(const int _t) { return _t == Expression || isKnob(_t); }

	struct Binding
	{
		int cc = -1;			// controller number, -1 none
		int pc = -1;			// program number, -1 none. Switches only: a program change is one press
		int channel = 0;		// 1..16, 0 any
		// switches: every controller message is one press. For a pedal whose switch sends one message per press, or on
		// and off on alternate presses. Otherwise a value of 64 and up holds the switch down and a lower one lets go,
		// as a foot on the pedal's own switch does (held 3 s, it stores the sound in that preset)
		bool latching = false;
		// the expression pedal and the knobs: the controller values that are heel and toe (or the knob's ends). Not
		// every pedal sends all of 0-127, and some send them the other way round (invert)
		int lo = 0, hi = 127;
		bool invert = false;

		bool none() const { return cc < 0 && pc < 0; }
		bool fullRange() const { return lo == 0 && hi == 127; }
		bool operator==(const Binding& _b) const
		{
			return cc == _b.cc && pc == _b.pc && channel == _b.channel && latching == _b.latching && lo == _b.lo && hi == _b.hi && invert == _b.invert;
		}
		bool operator!=(const Binding& _b) const { return !(*this == _b); }
	};

	// switches 1-4: controllers 80-83 and programs 0-3; expression: controller 11; knobs: nothing. Any channel
	static Binding defaults(int _target);

	MidiMap();

	// message thread
	Binding get(int _target) const { return m_bindings[static_cast<size_t>(juce::jlimit(0, NumTargets - 1, _target))]; }
	// a message that another target has is taken from it: one message works one control
	void set(int _target, const Binding& _b);
	void reset();
	juce::String toJson() const;
	void fromJson(const juce::String& _json);	// what it lacks keeps the defaults
	// "CC 80", "CC 20 on channel 2", "PC 3", "CC 80 or PC 1", "CC 11, 5 to 120, inverted", "" for none
	static juce::String describe(const Binding& _b);

	// audio thread: the target a message works (-1 none), and whether that switch is latching. Channel 1..16
	struct Hit { int target = -1; bool latching = false; };
	Hit controller(int _channel, int _number) const { return hit(m_cc, _channel, _number); }
	Hit program(int _channel, int _number) const { return hit(m_pc, _channel, _number); }
	// a controller value for the expression pedal or a knob, 0..1 through its range
	float scale(int _target, int _value) const;

private:
	using Table = std::array<std::atomic<int8_t>, 16 * 128>;	// target | latching << 4, -1 none
	static Hit hit(const Table& _t, int _channel, int _number);
	void rebuild();

	std::array<Binding, NumTargets> m_bindings;
	Table m_cc, m_pc;
	std::array<std::atomic<int>, NumTargets> m_lo{}, m_hi{};
	std::array<std::atomic<bool>, NumTargets> m_invert{};
};
