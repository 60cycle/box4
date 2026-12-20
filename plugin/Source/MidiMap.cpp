#include "MidiMap.h"

namespace
{
	// names in the settings file
	const char* g_names[MidiMap::NumTargets] = {"switch1", "switch2", "switch3", "switch4", "expression", "knob1", "knob2", "knob3", "knob4", "knob5"};

	bool overlap(const int _a, const int _b) { return _a == 0 || _b == 0 || _a == _b; }
}

MidiMap::Binding MidiMap::defaults(const int _target)
{
	Binding b;
	if (isSwitch(_target))
	{
		b.cc = 80 + (_target - Switch1);
		b.pc = _target - Switch1;
	}
	else if (_target == Expression)
	{
		b.cc = 11;
	}
	return b;
}

MidiMap::MidiMap()
{
	reset();
}

void MidiMap::reset()
{
	for (int t = 0; t < NumTargets; ++t)
		m_bindings[static_cast<size_t>(t)] = defaults(t);
	rebuild();
}

void MidiMap::set(const int _target, const Binding& _b)
{
	if (_target < 0 || _target >= NumTargets)
		return;
	Binding b = _b;
	b.cc = juce::jlimit(-1, 127, b.cc);
	b.pc = isSwitch(_target) ? juce::jlimit(-1, 127, b.pc) : -1;
	b.channel = juce::jlimit(0, 16, b.channel);
	b.latching = isSwitch(_target) && b.latching;
	b.lo = juce::jlimit(0, 127, b.lo);
	b.hi = juce::jlimit(0, 127, b.hi);
	if (b.lo > b.hi) std::swap(b.lo, b.hi);
	if (!isContinuous(_target) || b.hi == b.lo) { b.lo = 0; b.hi = 127; }
	b.invert = isContinuous(_target) && b.invert;
	for (int t = 0; t < NumTargets; ++t)
	{
		auto& o = m_bindings[static_cast<size_t>(t)];
		if (t == _target || !overlap(o.channel, b.channel))
			continue;
		if (b.cc >= 0 && o.cc == b.cc) o.cc = -1;
		if (b.pc >= 0 && o.pc == b.pc) o.pc = -1;
	}
	m_bindings[static_cast<size_t>(_target)] = b;
	rebuild();
}

void MidiMap::rebuild()
{
	// a binding on one channel goes over one for any channel
	std::array<int8_t, 16 * 128> cc, pc;
	cc.fill(-1);
	pc.fill(-1);
	for (const bool any : {true, false})
		for (int t = 0; t < NumTargets; ++t)
		{
			const auto& b = m_bindings[static_cast<size_t>(t)];
			if ((b.channel == 0) != any)
				continue;
			const auto code = static_cast<int8_t>(t | (b.latching ? 16 : 0));
			for (int ch = 0; ch < 16; ++ch)
			{
				if (b.channel != 0 && b.channel != ch + 1)
					continue;
				if (b.cc >= 0) cc[static_cast<size_t>(ch * 128 + b.cc)] = code;
				if (b.pc >= 0) pc[static_cast<size_t>(ch * 128 + b.pc)] = code;
			}
		}
	for (size_t i = 0; i < cc.size(); ++i)
	{
		m_cc[i].store(cc[i], std::memory_order_relaxed);
		m_pc[i].store(pc[i], std::memory_order_relaxed);
	}
	for (size_t t = 0; t < NumTargets; ++t)
	{
		m_lo[t].store(m_bindings[t].lo, std::memory_order_relaxed);
		m_hi[t].store(m_bindings[t].hi, std::memory_order_relaxed);
		m_invert[t].store(m_bindings[t].invert, std::memory_order_relaxed);
	}
}

float MidiMap::scale(const int _target, const int _value) const
{
	if (_target < 0 || _target >= NumTargets)
		return 0.0f;
	const auto t = static_cast<size_t>(_target);
	const int lo = m_lo[t].load(std::memory_order_relaxed), hi = m_hi[t].load(std::memory_order_relaxed);
	const float v = hi > lo ? juce::jlimit(0.0f, 1.0f, static_cast<float>(_value - lo) / static_cast<float>(hi - lo)) : static_cast<float>(_value) / 127.0f;
	return m_invert[t].load(std::memory_order_relaxed) ? 1.0f - v : v;
}

MidiMap::Hit MidiMap::hit(const Table& _t, const int _channel, const int _number)
{
	Hit h;
	if (_channel < 1 || _channel > 16 || _number < 0 || _number > 127)
		return h;
	const int code = _t[static_cast<size_t>((_channel - 1) * 128 + _number)].load(std::memory_order_relaxed);
	if (code >= 0)
	{
		h.target = code & 15;
		h.latching = (code & 16) != 0;
	}
	return h;
}

juce::String MidiMap::toJson() const
{
	auto* o = new juce::DynamicObject();
	for (int t = 0; t < NumTargets; ++t)
	{
		const auto& b = m_bindings[static_cast<size_t>(t)];
		auto* e = new juce::DynamicObject();
		e->setProperty("cc", b.cc);
		if (isSwitch(t))
		{
			e->setProperty("pc", b.pc);
			e->setProperty("latching", b.latching);
		}
		e->setProperty("channel", b.channel);
		if (isContinuous(t))
		{
			e->setProperty("lo", b.lo);
			e->setProperty("hi", b.hi);
			e->setProperty("invert", b.invert);
		}
		o->setProperty(g_names[t], juce::var(e));
	}
	return juce::JSON::toString(juce::var(o), true);
}

void MidiMap::fromJson(const juce::String& _json)
{
	const auto v = juce::JSON::parse(_json);
	if (!v.isObject())
		return;
	for (int t = 0; t < NumTargets; ++t)
	{
		const auto e = v[g_names[t]];
		if (!e.isObject())
			continue;
		Binding b;
		b.cc = e.getProperty("cc", -1);
		b.pc = e.getProperty("pc", -1);
		b.channel = e.getProperty("channel", 0);
		b.latching = e.getProperty("latching", false);
		b.lo = e.getProperty("lo", 0);
		b.hi = e.getProperty("hi", 127);
		b.invert = e.getProperty("invert", false);
		m_bindings[static_cast<size_t>(t)] = b;
	}
	// through set(), so that what the file has is kept in range and every message works one control
	const auto all = m_bindings;
	for (int t = 0; t < NumTargets; ++t)
		set(t, all[static_cast<size_t>(t)]);
}

juce::String MidiMap::describe(const Binding& _b)
{
	juce::StringArray parts;
	if (_b.cc >= 0) parts.add("CC " + juce::String(_b.cc));
	if (_b.pc >= 0) parts.add("PC " + juce::String(_b.pc));
	auto s = parts.joinIntoString(" or ");
	if (s.isEmpty())
		return s;
	if (_b.channel != 0)
		s << " on channel " << _b.channel;
	if (_b.cc >= 0 && !_b.fullRange())
		s << ", " << _b.lo << " to " << _b.hi;
	if (_b.cc >= 0 && _b.invert)
		s << ", inverted";
	return s;
}
