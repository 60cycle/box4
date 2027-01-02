// When the page may ask for support on Ko-fi. The same file in redbean, echodock and box4: change it in one, copy it to
// the others. Only people who keep using the plugins are asked: on 7 different days, for a minute or more with firmware
// loaded. Then at most once in 30 days and 3 times in all, and never again after "No thanks" or a visit to Ko-fi.
// The three share one count and one answer, in "60 Cycle/support.json" in the user's application data folder;
// "ask": false there turns it off. Nothing is sent anywhere.
#pragma once

#include <juce_core/juce_core.h>

class SupportNote
{
public:
	explicit SupportNote(juce::File _file = defaultFile()) : m_file(std::move(_file)) {}

	// each window calls it from its timer. _inUse: the window shows and has firmware. _quiet: another notice is up, so
	// the day counts but nothing is asked. True once at most in a window's life: show the note now
	bool due(const bool _inUse, const bool _quiet)
	{
		if (m_looked) return false;
		const auto tick = juce::Time::getMillisecondCounter();
		if (!_inUse) { m_since = 0; return false; }
		if (m_since == 0) m_since = juce::jmax(1u, tick);
		if (tick - m_since < kUseMs) return false;
		m_looked = true;
		return visit(juce::Time::getCurrentTime(), _quiet);
	}

	// counts the day; true if it is time to ask, which is then on record as asked
	bool visit(const juce::Time _now, const bool _quiet)
	{
		auto state = load();
		auto* o = state.getDynamicObject();
		if (!static_cast<bool>(state.getProperty("ask", true))) return false;

		int days = state.getProperty("days", 0);
		const auto today = _now.formatted("%Y-%m-%d");
		const bool newDay = state["day"].toString() != today;
		if (newDay)
		{
			o->setProperty("day", today);
			o->setProperty("days", ++days);
		}
		const int asked = state.getProperty("asked", 0);
		const auto next = static_cast<juce::int64>(state.getProperty("next", 0));
		const bool ask = !_quiet && days >= kDays && asked < kTimes && _now.toMilliseconds() >= next;
		if (ask)
		{
			o->setProperty("asked", asked + 1);
			o->setProperty("next", _now.toMilliseconds() + kAgainMs);
		}
		// where nothing can be kept, nothing is asked: it would ask every time
		return (!newDay && !ask) || store(state) ? ask : false;
	}

	// "No thanks", or the user went to Ko-fi: never ask again
	void done()
	{
		auto state = load();
		state.getDynamicObject()->setProperty("ask", false);
		store(state);
	}

private:
	static constexpr juce::uint32 kUseMs = 60 * 1000;
	static constexpr int kDays = 7, kTimes = 3;
	static constexpr juce::int64 kAgainMs = juce::int64{30} * 24 * 60 * 60 * 1000;

	static juce::File defaultFile()
	{
		return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("60 Cycle").getChildFile("support.json");
	}

	juce::var load() const
	{
		auto v = juce::JSON::parse(m_file);
		return v.isObject() ? v : juce::var(new juce::DynamicObject());
	}

	bool store(const juce::var& _state) const
	{
		return m_file.getParentDirectory().createDirectory().wasOk() && m_file.replaceWithText(juce::JSON::toString(_state));
	}

	juce::File m_file;
	juce::uint32 m_since = 0;	// when this window's use began, 0 = not in use
	bool m_looked = false;
};
