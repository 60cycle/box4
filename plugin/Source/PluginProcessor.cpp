#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "WebEditor.h"
#include "RomLibrary.h"

namespace
{
	constexpr double g_machineRate = dl4::Machine::SampleRate;
	constexpr int g_chunk = 64;									// machine frames per step
	// machine frames of output kept ahead. The two rate conversions already leave a spare output after every host
	// block, whatever its size (each starts one output ahead, see StreamResampler::Delay), so this is only a margin;
	// it is latency, so it is kept small
	constexpr int g_prime = 4;
	constexpr uint64_t secondsToFrames(double _s) { return static_cast<uint64_t>(_s * dl4::Machine::SampleRate); }
	// a unit starts on silence, away from the audio thread, until the firmware runs the effect with the panel's
	// settings (~1.15 s) and the DSP has had a moment to take them. The limit is for a firmware that never gets there
	constexpr uint64_t g_bootSettle = secondsToFrames(0.15);
	constexpr uint64_t g_bootLimit = secondsToFrames(1.8);
	constexpr int g_fadeFrames = 1408;							// crossfade from the unit before it, 30 ms
	// a selector move makes the DSP load the new model: its output drops to zero for a millisecond or two, 17-40 ms
	// after the move and on the MM4 sometimes again ~110 ms after it. Those gaps click, so the input plays dry meanwhile
	constexpr uint64_t g_duckFrames = secondsToFrames(0.14);
	constexpr float g_duckStep = 1.0f / 234.0f;					// into the dry input and back in 5 ms
	// an expression pedal that is plugged in goes to heel and toe for this long each: the firmware reads the input
	// every ~20 ms
	constexpr uint64_t g_sweepStep = secondsToFrames(0.04);
	juce::File g_settingsFile;									// see setSettingsFile

	// The settings file, next to the ROM library. On Windows it is not Box4.settings: JUCE's standalone app keeps its
	// own settings there in that very file (window, audio device, the plugin's state). Each of the two wrote only
	// what it held itself, so what the plugin kept was gone from the file once the app had closed
	juce::File settingsFile()
	{
		if (g_settingsFile != juce::File())
			return g_settingsFile;
#if JUCE_WINDOWS
		return RomLibrary::folder().getSiblingFile("Box4.plugin.settings");
#else
		return RomLibrary::folder().getSiblingFile("Box4.settings");
#endif
	}

	// What the plugin kept in a file it shared with the standalone app (Windows, up to 0.5.1), without the app's own
	[[maybe_unused]] void takeOverSettings(juce::PropertiesFile& _into, const juce::File& _shared)
	{
		if (!_shared.existsAsFile())
			return;
		juce::PropertiesFile shared(_shared, juce::PropertiesFile::Options{});
		const auto& all = shared.getAllProperties();
		for (const auto& key : all.getAllKeys())
			if (key == "unit" || key == "midi" || key == "midiTipSeen" || key == "modelKnobNames" || key.startsWith("panel_")
				|| key.startsWith("preset_") || key.startsWith("eeprom_") || key.startsWith("toe_"))
				_into.setValue(key, all[key]);
	}
}

Fw4Processor::Fw4Processor()
	: AudioProcessor(BusesProperties()
		.withInput("Input", juce::AudioChannelSet::stereo(), true)
		.withOutput("Output", juce::AudioChannelSet::stereo(), true))
	, m_state(*this, nullptr, "FW4", createLayout())
{
	m_bootDone.signal();
	midiMap();	// read from the settings file here, never by the audio thread
	// a new instance starts with the unit used last, or the first one installed, and with every unit as it was
	// left, by whichever instance changed it last. A state the host restores then takes the place of all this
	setMemory([](const juce::String& _key) { return settings()->getValue(_key); });
	const int last = settings()->getIntValue("unit", -1);
	if (!(last >= 0 && last < 3 && startUnit(static_cast<dl4::Product>(last), false)))
		for (int u = 0; u < 3; ++u)
			if (startUnit(static_cast<dl4::Product>(u), false))
				break;
	m_keptMemory = memory();
	startTimer(1000);
}

Fw4Processor::~Fw4Processor()
{
	stopTimer();
	cancelPendingUpdate();
	{
		const juce::ScopedLock sl(m_bootLock);
		++m_bootId;		// ends a boot that is under way
	}
	m_bootPool.removeAllJobs(true, 10000);
	const juce::SpinLock::ScopedLockType sl(m_lock);
	if (m_unit)
		copyMemory(*m_unit);
	keepMemory();
	settings()->saveIfNeeded();
	m_unit.reset();
	m_old.reset();
	delete m_ready.exchange(nullptr);
	collectRetired();
}

// Changes are written a few seconds after the last one
Fw4Processor::Settings::Settings()
	: juce::PropertiesFile(settingsFile(), juce::PropertiesFile::Options{})
{
#if JUCE_WINDOWS
	// the first time, start from what an earlier version kept in the shared file
	if (g_settingsFile == juce::File() && !getFile().existsAsFile())
	{
		takeOverSettings(*this, RomLibrary::folder().getSiblingFile("Box4.settings"));
		save();
	}
#endif
}

bool Fw4Processor::modelKnobNames()
{
	return settings()->getBoolValue("modelKnobNames", true);
}

void Fw4Processor::setModelKnobNames(const bool _on)
{
	settings()->setValue("modelKnobNames", _on);
	settings()->saveIfNeeded();
}

bool Fw4Processor::midiTipSeen()
{
	return settings()->getBoolValue("midiTipSeen", false);
}

void Fw4Processor::setMidiTipSeen()
{
	settings()->setValue("midiTipSeen", true);
	settings()->saveIfNeeded();
}

MidiMap& Fw4Processor::midiMapToChange()
{
	static MidiMap map;
	static const bool read = [] { map.fromJson(settings()->getValue("midi")); return true; }();
	juce::ignoreUnused(read);
	return map;
}

const MidiMap& Fw4Processor::midiMap()
{
	return midiMapToChange();
}

void Fw4Processor::setMidiBinding(const int _target, const MidiMap::Binding& _b)
{
	midiMapToChange().set(_target, _b);
	settings()->setValue("midi", midiMapToChange().toJson());
	settings()->saveIfNeeded();
}

void Fw4Processor::resetMidiMap()
{
	midiMapToChange().reset();
	settings()->removeValue("midi");
	settings()->saveIfNeeded();
}

int Fw4Processor::takeMidiEvents(MidiEvent* _out, const int _max)
{
	const auto r = m_midiFifo.read(_max);
	int n = 0;
	for (int i = 0; i < r.blockSize1; ++i) _out[n++] = m_midiRing[static_cast<size_t>(r.startIndex1 + i)];
	for (int i = 0; i < r.blockSize2; ++i) _out[n++] = m_midiRing[static_cast<size_t>(r.startIndex2 + i)];
	return n;
}

void Fw4Processor::setSettingsFile(const juce::File& _file)
{
	g_settingsFile = _file;
}

juce::AudioProcessorValueTreeState::ParameterLayout Fw4Processor::createLayout()
{
	juce::AudioProcessorValueTreeState::ParameterLayout l;
	juce::StringArray models;
	for (int i = 1; i <= 16; ++i) models.add(juce::String(i));
	l.add(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID{"model", 1}, "Model", models, 7));
	const char* names[NumKnobs] = {"Knob 1", "Knob 2", "Knob 3", "Knob 4", "Mix"};
	for (int k = 0; k < NumKnobs; ++k)
		l.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID{KnobIds[k], 1}, names[k], juce::NormalisableRange<float>(0.0f, 1.0f), 0.5f));
	l.add(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID{InputId, 1}, "Input", juce::StringArray{"Auto", "Stereo"}, InputAuto));
	l.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID{PedalId, 1}, "Expression Pedal", false));
	l.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID{ExpressionId, 1}, "Expression", juce::NormalisableRange<float>(0.0f, 1.0f), 0.0f));
	return l;
}

// Names and order as in ui/index.html. Plain descriptions of an effect ("Tape Echo", "Ping Pong") are used as they
// are; where the vendor's own name or label is a coined one, a neutral name stands in its place.
// DL4 order = dial order (dumps/NOTES.md, fingerprints); MM4/FM4 orders are not verified against the firmware yet.
juce::StringArray Fw4Processor::modelNames(const dl4::Product _p)
{
	switch (_p)
	{
	case dl4::Product::DL4:
		return {"Tube Echo", "Tape Echo", "Multi-Head", "Sweep Echo", "Analog Echo", "Analog w/ Mod", "Lo-Res Delay",
			"Digital Delay", "Digital w/ Mod", "Rhythmic Delay", "Stereo Delays", "Ping Pong", "Reverse",
			"Dynamic Delay", "Auto-Volume Echo", "Loop Sampler"};
	case dl4::Product::MM4:
		return {"Opto Tremolo", "Bias Tremolo", "Phaser", "Dual Phaser", "Panned Phaser", "Photocell Vibe",
			"Rotary Drum", "Rotary Drum + Horn", "Analog Flanger", "Jet Flanger", "Analog Chorus",
			"Dimension Chorus", "Tri Chorus", "Pitch Vibrato", "Ring Modulator", "Auto Pan"};
	default:
		return {"Env Filter Down", "Env Filter Up", "Step Filter", "Random Filter", "Vowel Filter",
			"Vowel Envelope", "Pulse Filter", "Spinning Wah", "Trail Filter", "Slow Filter",
			"Octave Synth", "Square Synth", "Attack Synth", "String Synth", "Growl Synth", "Q Filter"};
	}
}

juce::StringArray Fw4Processor::knobNames(const dl4::Product _p)
{
	switch (_p)
	{
	case dl4::Product::DL4: return {"Time", "Repeats", "Tweak A", "Tweak B", "Mix"};
	case dl4::Product::MM4: return {"Speed", "Depth", "Tweak A", "Tweak B", "Mix"};
	default: return {"Freq", "Q", "Speed", "Mode", "Mix"};
	}
}

uint32_t Fw4Processor::installedUnits()
{
	uint32_t r = 0;
	for (int u = 0; u < 3; ++u)
		if (RomLibrary::has(static_cast<dl4::Product>(u)))
			r |= 1u << u;
	return r;
}

juce::String Fw4Processor::addRoms(const juce::Array<juce::File>& _items)
{
	return afterImport(RomLibrary::import(_items));
}

juce::String Fw4Processor::addRomData(const std::vector<juce::MemoryBlock>& _files)
{
	return afterImport(RomLibrary::importData(_files));
}

juce::String Fw4Processor::afterImport(const juce::String& _summary)
{
	// first image installed: start it
	if (!hasRom())
		for (int u = 0; u < 3; ++u)
			if (selectUnit(static_cast<dl4::Product>(u)))
				break;
	return _summary;
}

bool Fw4Processor::startUnit(const dl4::Product _p, const bool _gesture, const bool _factory)
{
	// the status keeps naming the unit that runs when this one's image is missing or not what it should be
	dl4::Image image;
	if (!RomLibrary::load(_p, image))
		return false;

	const auto u = static_cast<size_t>(image.product);
	uint32_t id;
	{
		const juce::ScopedLock sl(m_bootLock);
		id = ++m_bootId;		// ends a boot that is under way
		m_bootDone.reset();
		m_starting.store(true);
	}

	// The unit that plays keeps its settings from here on (m_starting, see runMachine), and the parameters become
	// the new unit's panel: they go where they stood when that unit last ran. A unit that never ran starts with
	// the panel as it is
	if (const int had = m_panelUnit.load(); had != static_cast<int>(u))
	{
		std::optional<Panel> own;
		{
			const juce::SpinLock::ScopedLockType sl(m_memoryLock);
			if (had >= 0)
			{
				m_panels[static_cast<size_t>(had)] = panelNow();
				m_havePanel[static_cast<size_t>(had)] = true;
			}
			if (m_havePanel[u])
				own = m_panels[u];
		}
		m_panelUnit.store(-1);
		if (own)
			setPanel(*own, _gesture);
		m_panelUnit.store(static_cast<int>(u));
	}

	// the running unit's EEPROM and preset are in the memory already: the audio thread copies them every ~0.35 s.
	// A factory reset forgets them here, under the same lock that makes the new unit the one to copy from: the unit
	// that plays until then cannot write its EEPROM back
	std::optional<Eeprom> eeprom;
	std::optional<Toe> toe;
	int preset;
	{
		const juce::SpinLock::ScopedLockType sl(m_memoryLock);
		if (_factory)
		{
			m_haveEeprom[u] = false;
			m_presets[u] = 0;
		}
		if (m_haveEeprom[u])
			eeprom = m_eeproms[u];
		if (m_haveToe[u])
			toe = m_toes[u];
		preset = m_presets[u];
		m_memoryWriter[u] = id;
	}
	m_product.store(static_cast<int>(image.product));
	m_romStatus = juce::String(image.name);
	settings()->setValue("unit", static_cast<int>(image.product));
	settings()->saveIfNeeded();
	m_bootPool.addJob([this, image = std::move(image), eeprom, toe, preset, id] { bootUnit(image, eeprom, toe, preset, id); });
	return true;
}

void Fw4Processor::bootUnit(const dl4::Image& _image, const std::optional<Eeprom>& _eeprom, const std::optional<Toe>& _toe, const int _preset, const uint32_t _id)
{
	collectRetired();
	if (m_bootId.load() != _id)
		return;

	auto u = std::make_unique<Unit>();
	u->machine = std::make_unique<dl4::Machine>(_image);
	if (_eeprom)
		u->machine->eeprom() = *_eeprom;
	u->product = static_cast<int>(_image.product);
	u->id = _id;
	u->appliedAdc.fill(-1);
	u->panelAdc.fill(-1);
	// the preset is the unit's own, but an older state has one for whichever unit ran: the DL4 has no D
	u->preset = _preset == FsD && !hasPresetD(_image.product) ? FsA : _preset;

	// the firmware has the DSP running after ~0.35 s. Power-up leaves the effect off: press the preset that was on.
	// The firmware then plays what that preset stored and takes a control from the panel only once it moves: turn
	// the model selector onto its place from the model next to it (never from the Loop Sampler, the last one),
	// then move every knob once
	if (u->preset > 0)
		u->actions.push_back({secondsToFrames(0.6), 0});
	u->actions.push_back({secondsToFrames(0.8), 3});
	u->actions.push_back({secondsToFrames(1.0), 1});
	u->actions.push_back({secondsToFrames(1.1), 2});
	// A plugged-in expression pedal stood at heel so far, so that the knobs set the heel-down settings. The selector's
	// move loaded the model's own toe-down settings: at toe the knobs move onto those the unit had, then the pedal
	// goes where it stands. Heel and toe, once each, also give the firmware the pedal's whole range
	if (_toe)
		for (size_t k = 0; k < NumKnobs; ++k)
			u->toeAdc[k] = static_cast<int>(std::lround(static_cast<float>((*_toe)[k]) / 63.0f * 255.0f));
	u->haveToe = _toe.has_value();
	u->actions.push_back({secondsToFrames(1.2), 4});
	u->actions.push_back({secondsToFrames(1.25), 5});
	u->actions.push_back({secondsToFrames(1.3), 6});
	u->actions.push_back({secondsToFrames(1.35), 7});
	applyControls(*u, panelNow(), true);
	turnSelector(*u, nextTo(u->appliedModel));

	auto onPanel = [&u]
	{
		const auto s = u->machine->liveSettings();
		for (size_t k = 0; k < s.knobs.size(); ++k)
			if (s.knobs[k] != u->panelAdc[k] >> 2)
				return false;
		return s.model == u->appliedModel;
	};

	const std::vector<float> in(2 * g_chunk, 0.0f);
	std::vector<float> out(2 * g_chunk);
	uint64_t end = g_bootLimit;
	while (u->frame < end)
	{
		if (m_bootId.load() != _id)
			return;
		startupSteps(*u);
		releaseSwitch(*u, g_chunk);
		if (u->actions.empty())
			applyControls(*u, panelNow(), false);
		u->machine->process(in.data(), out.data(), g_chunk);
		u->frame += g_chunk;
		if (end == g_bootLimit && u->actions.empty() && onPanel())
			end = std::min(g_bootLimit, u->frame + g_bootSettle);
	}

	Unit* unused = nullptr;
	{
		const juce::ScopedLock sl(m_bootLock);
		if (m_bootId.load() != _id)
			return;
		// what the UI shows until the audio thread has the unit (at once, unless the host is not processing)
		m_leds.store(u->machine->leds());
		m_engaged.store(u->machine->effectEngaged());
		m_booted.store(u->machine->dspRunning());
		unused = m_ready.exchange(u.release());
		m_starting.store(false);
		m_bootDone.signal();
	}
	delete unused;	// a unit the audio thread never took
}

void Fw4Processor::adoptUnit(Unit* _u)
{
	m_old = std::move(m_unit);
	m_unit.reset(_u);
	m_fadeLeft = m_old ? g_fadeFrames : 0;
	m_followAt = 0;
	m_followOnRelease = false;
	m_seenPresses = m_pressCount.load();	// presses made while it started were meant for no unit
	if (m_old)
		copyMemory(*m_old);		// what it stored last, should the user come back to it
}

void Fw4Processor::retireOldUnit()
{
	// freed by the message thread, or by the next boot
	Unit* none = nullptr;
	if (m_retired.compare_exchange_strong(none, m_old.get()))
	{
		m_old.release();
		triggerAsyncUpdate();
	}
}

void Fw4Processor::collectRetired()
{
	delete m_retired.exchange(nullptr);
}

void Fw4Processor::copyMemory(Unit& _u)
{
	const juce::SpinLock::ScopedTryLockType sl(m_memoryLock);
	const auto p = static_cast<size_t>(_u.product);
	if (sl.isLocked() && m_memoryWriter[p] == _u.id)
	{
		m_eeproms[p] = _u.machine->eeprom();
		m_haveEeprom[p] = true;
		m_presets[p] = _u.preset;
		const auto toe = _u.machine->toeSettings();
		for (size_t k = 0; k < NumKnobs; ++k)
			m_toes[p][k] = toe.knobs[k];
		m_haveToe[p] = true;
	}
}

Fw4Processor::Panel Fw4Processor::panelNow() const
{
	Panel p;
	p.model = static_cast<int>(m_state.getRawParameterValue("model")->load());
	for (int k = 0; k < NumKnobs; ++k)
		p.knobs[static_cast<size_t>(k)] = m_state.getRawParameterValue(KnobIds[k])->load();
	p.pedal = m_state.getRawParameterValue(PedalId)->load() >= 0.5f;
	p.expression = m_state.getRawParameterValue(ExpressionId)->load();
	return p;
}

void Fw4Processor::setPanel(const Panel& _panel, const bool _gesture)
{
	auto set = [_gesture](juce::RangedAudioParameter* _p, const float _norm)
	{
		if (_p == nullptr || std::abs(_p->getValue() - _norm) < 1.0e-6f)
			return;
		if (_gesture) _p->beginChangeGesture();
		_p->setValueNotifyingHost(_norm);
		if (_gesture) _p->endChangeGesture();
	};
	auto* model = m_state.getParameter("model");
	set(model, model->convertTo0to1(static_cast<float>(juce::jlimit(0, 15, _panel.model))));
	for (int k = 0; k < NumKnobs; ++k)
		set(m_state.getParameter(KnobIds[k]), juce::jlimit(0.0f, 1.0f, _panel.knobs[static_cast<size_t>(k)]));
}

void Fw4Processor::applyControls(Unit& _u, const Panel& _panel, const bool _force)
{
	auto& m = *_u.machine;
	for (int k = 0; k < NumKnobs; ++k)
	{
		const float v = _panel.knobs[static_cast<size_t>(k)];
		const int adc = juce::jlimit(0, 255, static_cast<int>(std::lround(v * 255.0f)));
		auto& seen = _u.panelAdc[static_cast<size_t>(k)];
		if (!_force && adc == seen)
			continue;
		seen = adc;
		// the panel arriving at the preset it follows: the pedal's knob stays where it is
		auto& followed = _u.followedAdc[static_cast<size_t>(k)];
		const bool arrived = !_force && adc == followed;
		followed = -1;
		auto& detached = _u.detached[static_cast<size_t>(k)];
		if (arrived)
		{
			detached = true;
			continue;
		}
		if (!_force)
			_u.knobMovedAt[static_cast<size_t>(k)] = _u.frame;
		auto& nudge = _u.nudgeBackAt[static_cast<size_t>(k)];
		const int from = _u.appliedAdc[static_cast<size_t>(k)];
		if (!_force && (adc == from || (detached && std::abs(adc - from) < 8)))
		{
			// moved onto or next to where the pedal's knob stands (it stayed there through a follow): the firmware
			// only takes a knob that moves, and ignores a move of about one step (from ADC 125, 121 is not taken),
			// so move it off and back as at startup
			m.setAdc(KnobAdc[static_cast<size_t>(k)], static_cast<uint8_t>(adc ^ 0x10));
			nudge = _u.frame + secondsToFrames(0.1);	// then onto adc
			_u.appliedAdc[static_cast<size_t>(k)] = adc;
			detached = false;
			continue;
		}
		nudge = 0;
		detached = false;
		m.setAdc(KnobAdc[static_cast<size_t>(k)], static_cast<uint8_t>(adc));
		_u.appliedAdc[static_cast<size_t>(k)] = adc;
	}
	for (int k = 0; k < NumKnobs; ++k)
	{
		auto& nudge = _u.nudgeBackAt[static_cast<size_t>(k)];
		if (nudge != 0 && _u.frame >= nudge)
		{
			nudge = 0;
			m.setAdc(KnobAdc[static_cast<size_t>(k)], static_cast<uint8_t>(_u.appliedAdc[static_cast<size_t>(k)]));
		}
	}
	const int model = _panel.model;
	if (_force)
	{
		turnSelector(_u, model);
		_u.appliedModel = model;
		_u.presetModel = -1;
		_u.selectorBackAt = 0;
	}
	else if (model != _u.appliedModel)
	{
		// When the panel follows a preset, the pedal's selector stays where it is: the MM4 and FM4 load a model's own
		// settings whenever their selector moves, also onto the model of the preset that plays, and all three take
		// the move for an edit. Picking that very position later takes what it takes on the pedal: a step away and back
		if (model == _u.presetModel)
		{
		}
		else if (model == _u.selectorModel)
		{
			turnSelector(_u, nextTo(model));
			_u.selectorBackAt = _u.frame + secondsToFrames(0.06);
			_u.duckUntil = _u.frame + g_duckFrames;
		}
		else
		{
			turnSelector(_u, model);
			_u.duckUntil = _u.frame + g_duckFrames;
		}
		if (model != _u.presetModel)
			_u.modelMovedAt = _u.frame;
		_u.appliedModel = model;
		_u.presetModel = -1;
	}
	if (_u.selectorBackAt != 0 && _u.frame >= _u.selectorBackAt)
	{
		_u.selectorBackAt = 0;
		if (_u.selectorModel != _u.appliedModel)
		{
			turnSelector(_u, _u.appliedModel);
			_u.duckUntil = _u.frame + g_duckFrames;
		}
	}
	applyExpression(_u, _panel, _force);
}

void Fw4Processor::applyExpression(Unit& _u, const Panel& _panel, const bool _force)
{
	// The firmware takes the expression input as it comes (see Machine::ExpressionAdc): with no pedal the jack reads
	// ExpressionNone, and a pedal plays heel to toe over the range of readings the firmware has seen since it was
	// plugged in, which starts narrow
	using M = dl4::Machine;
	auto& m = *_u.machine;
	const int want = _panel.pedal ? juce::jlimit(0, static_cast<int>(M::ExpressionToe), static_cast<int>(std::lround(_panel.expression * M::ExpressionToe)))
		: M::ExpressionNone;
	auto put = [&](const int _adc)
	{
		m.setAdc(M::ExpressionAdc, static_cast<uint8_t>(_adc));
		_u.exprAdc = _adc;
	};
	if (_force)
	{
		// startup: a pedal stands at heel while the knobs move onto the panel, so that they set the heel-down settings
		// and the toe-down ones stay those of the preset. It goes across its range once they have (startup step 4)
		_u.exprSweep = 0;
		put(want == M::ExpressionNone ? M::ExpressionNone : M::ExpressionHeel);
		return;
	}
	if (_u.exprSweep != 0 && want != M::ExpressionNone)
	{
		if (_u.frame < _u.exprSweepAt)
			return;
		if (_u.exprSweep == 1)
		{
			put(M::ExpressionToe);
			_u.exprSweep = 2;
			_u.exprSweepAt = _u.frame + g_sweepStep;
			return;
		}
		_u.exprAdc = -1;	// across: on to where the pedal stands
	}
	_u.exprSweep = 0;
	if (want == _u.exprAdc)
		return;
	if (want != M::ExpressionNone && _u.exprAdc == M::ExpressionNone)
	{
		// plugged in: heel, then toe, so that the pedal's travel is the firmware's whole range. The effect would play
		// both on the way: the input plays in its place meanwhile
		put(M::ExpressionHeel);
		_u.exprSweep = 1;
		_u.exprSweepAt = _u.frame + g_sweepStep;
		_u.duckUntil = std::max(_u.duckUntil, _u.frame + g_duckFrames);
		return;
	}
	put(want);
}

void Fw4Processor::turnSelector(Unit& _u, const int _model)
{
	_u.machine->setModel(_model);
	_u.selectorModel = _model;
}

void Fw4Processor::startupSteps(Unit& _u)
{
	auto& m = *_u.machine;
	while (!_u.actions.empty() && _u.actions.front().frame <= _u.frame)
	{
		const auto a = _u.actions.front();
		_u.actions.erase(_u.actions.begin());
		if (a.kind == 0 && _u.currentSwitch == 0)
		{
			_u.currentSwitch = _u.preset;
			m.setFootswitchState(_u.currentSwitch);
			_u.heldFrames = 0;
			_u.autoRelease = true;
		}
		else if (a.kind == 1)
		{
			for (int k = 0; k < NumKnobs; ++k)
				m.setAdc(KnobAdc[static_cast<size_t>(k)], static_cast<uint8_t>(_u.appliedAdc[static_cast<size_t>(k)] ^ 0x10));
		}
		else if (a.kind == 2)
		{
			applyControls(_u, panelNow(), true);
		}
		else if (a.kind == 3)
		{
			turnSelector(_u, _u.appliedModel);
		}
		else if (a.kind >= 4 && _u.exprAdc != dl4::Machine::ExpressionNone)
		{
			// the expression pedal, plugged in: see bootUnit
			using M = dl4::Machine;
			if (a.kind == 4)
			{
				m.setAdc(M::ExpressionAdc, M::ExpressionToe);
				_u.exprAdc = M::ExpressionToe;
			}
			else if (a.kind == 7)
			{
				_u.exprSweep = 2;	// at toe: on to where it stands
				_u.exprSweepAt = _u.frame;
			}
			else if (_u.haveToe)
			{
				// the pedal's knobs then read the toe-down settings, and the firmware plays the panel's at heel
				for (size_t k = 0; k < NumKnobs; ++k)
				{
					const int adc = a.kind == 5 ? _u.toeAdc[k] ^ 0x10 : _u.toeAdc[k];
					m.setAdc(KnobAdc[k], static_cast<uint8_t>(adc));
					if (a.kind == 6)
					{
						_u.detached[k] = _u.toeAdc[k] != _u.appliedAdc[k];
						_u.appliedAdc[k] = _u.toeAdc[k];
					}
				}
			}
		}
	}
}

void Fw4Processor::releaseSwitch(Unit& _u, const size_t _frames)
{
	// a press is released once the UI lets go and it has been held long enough for the firmware to see it
	if (_u.currentSwitch == 0)
		return;
	_u.heldFrames += static_cast<int>(_frames);
	const bool tap = _u.currentSwitch == FsTap && !hasPresetD(static_cast<dl4::Product>(_u.product));
	const auto minHold = static_cast<int>(secondsToFrames(tap ? 0.05 : 0.1));
	const bool up = _u.autoRelease || m_downState.load() != _u.currentSwitch;
	if (up && _u.heldFrames >= minHold)
	{
		_u.machine->setFootswitchState(0);
		_u.currentSwitch = 0;
	}
}

void Fw4Processor::handleAsyncUpdate()
{
	collectRetired();
	// not when another unit has been asked for since: the panel is that one's now
	if (!m_followPending.exchange(false) || m_followUnit.load() != m_bootId.load())
		return;

	// the firmware keeps 6 bits per knob (ADC >> 2): v / 63 maps back onto the same ADC step, so the firmware sees
	// the value it already has and keeps the preset
	// A control that is not to follow (-1, see runMachine) stays as it is
	Panel p = panelNow();
	if (const int model = m_followModel.load(); model >= 0)
		p.model = model;
	for (size_t k = 0; k < p.knobs.size(); ++k)
		if (const int v = m_followKnobs[k].load(); v >= 0)
			p.knobs[k] = static_cast<float>(v) / 63.0f;
	setPanel(p, true);
}

int Fw4Processor::takeLedChanges(LedChange* _out, const int _max)
{
	const auto r = m_ledFifo.read(_max);
	if (m_starting.load())
		return 0;
	int n = 0;
	for (int i = 0; i < r.blockSize1; ++i) _out[n++] = m_ledRing[static_cast<size_t>(r.startIndex1 + i)];
	for (int i = 0; i < r.blockSize2; ++i) _out[n++] = m_ledRing[static_cast<size_t>(r.startIndex2 + i)];
	return n;
}

Fw4Processor::LedClock Fw4Processor::ledClock() const
{
	LedClock c;
	for (uint32_t s = 1; s & 1 || s != m_clockSeq.load();)
	{
		s = m_clockSeq.load();
		c.frame = m_clockFrame.load();
		c.ms = m_clockMs.load();
		c.blockMs = m_clockBlockMs.load();
	}
	return c;
}

void Fw4Processor::prepareToPlay(const double _sampleRate, const int _blockSize)
{
	const juce::SpinLock::ScopedLockType sl(m_lock);
	m_hostRate = _sampleRate;
	m_toMachine.setRates(_sampleRate, g_machineRate);
	m_fromMachine.setRates(g_machineRate, _sampleRate);

	// a few frames of output kept ahead, see g_prime
	std::vector<float> zeros(g_prime, 0.0f);
	m_fromMachine.push(zeros.data(), zeros.data(), zeros.size());

	const auto maxIn = static_cast<size_t>(_blockSize) + 64;
	m_inL.resize(maxIn); m_inR.resize(maxIn);
	m_srcL.resize(maxIn); m_srcR.resize(maxIn);
	m_outL.resize(maxIn); m_outR.resize(maxIn);
	m_mIn.resize(2 * g_chunk); m_mOut.resize(2 * g_chunk); m_mOld.resize(2 * g_chunk);

	// into the machine through one resampler, out of it through the other, which also starts g_prime frames ahead
	const double latency = StreamResampler::Delay + (g_prime + StreamResampler::Delay) / g_machineRate * _sampleRate;
	const int samples = juce::roundToInt(latency);
	setLatencySamples(samples);
	// the input that plays with the effect off comes out as late as the unit's output does
	m_dryL.assign(static_cast<size_t>(samples), 0.0f);
	m_dryR.assign(static_cast<size_t>(samples), 0.0f);
	m_dryPos = 0;
}

bool Fw4Processor::isBusesLayoutSupported(const BusesLayout& _layouts) const
{
	const auto out = _layouts.getMainOutputChannelSet();
	const auto in = _layouts.getMainInputChannelSet();
	return (out == juce::AudioChannelSet::stereo() || out == juce::AudioChannelSet::mono())
		&& (in == juce::AudioChannelSet::stereo() || in == juce::AudioChannelSet::mono());
}

void Fw4Processor::runMachine(size_t _frames)
{
	auto& u = *m_unit;
	auto& m = *u.machine;
	float l[g_chunk], r[g_chunk];
	while (_frames > 0)
	{
		const auto n = std::min<size_t>(_frames, g_chunk);
		// While the next unit starts, this one plays on as it is: the panel belongs to the next one then. The panel
		// is read first: startUnit raises m_starting before it moves the parameters, so settings of the next unit
		// never get here
		const auto panel = panelNow();
		const bool leaving = m_starting.load();

		// footswitches: a new press from the UI wins
		if (const auto presses = m_pressCount.load(); presses != m_seenPresses && m.dspRunning() && !leaving)
		{
			m_seenPresses = presses;
			u.currentSwitch = m_pressState.load();
			m.setFootswitchState(u.currentSwitch);
			u.heldFrames = 0;
			u.autoRelease = false;
			u.darkAt = 0;
			// a preset switch loads settings; on the DL4, TAP sets the delay time from the second tap on and moves
			// the firmware's Delay Time knob value with it (see NOTES.md). The settings before the first of a run of
			// presses are kept, so a change made by an earlier tap is still seen after the last one
			if (u.currentSwitch >= FsA && u.currentSwitch <= FsTap)
			{
				if (m_followAt == 0 && !m_followOnRelease)
				{
					m_beforePress = m.liveSettings();
					m_followFrom = u.frame;
				}
				m_followAt = u.frame + secondsToFrames(0.5);
				m_followSeen = m.liveSettings();
				m_followStill = u.frame;
			}
			m_followOnRelease = m_followAt != 0;
		}
		else
		{
			// with an edited sound the firmware waits for the switch to come up (held 3 s, it stores the sound into
			// that preset instead) and only then loads the preset: look again after the release
			const bool down = u.currentSwitch != 0;
			releaseSwitch(u, n);
			if (down && u.currentSwitch == 0 && m_followOnRelease)
			{
				m_followOnRelease = false;
				m_followAt = u.frame + secondsToFrames(0.5);
				m_followSeen = m.liveSettings();
				m_followStill = u.frame;
			}
		}

		// Watch the settings for 0.5 s from the press (and from the release) and follow them as soon as they differ
		// and have held still for 30 ms: the firmware loads a preset within a few dozen milliseconds. A press that loaded nothing in 0.5 s (the looper's
		// switches, storing a preset, or switching the effect off) leaves the controls where they are.
		// A control the panel itself has moved since the press changes the settings too: that one is the user's (or
		// the host's) and stays out of all this, or a knob turned right after a switch would be taken for a preset
		if (m_followAt != 0)
		{
			const auto s = m.liveSettings();
			const bool ownModel = u.modelMovedAt >= m_followFrom;
			const auto own = [&u, this](const size_t _k) { return u.knobMovedAt[_k] >= m_followFrom; };
			const auto differs = [&](const dl4::Machine::Settings& _from)
			{
				if (!ownModel && s.model != _from.model)
					return true;
				for (size_t k = 0; k < s.knobs.size(); ++k)
					if (!own(k) && s.knobs[k] != _from.knobs[k])
						return true;
				return false;
			};
			if (differs(m_followSeen))
			{
				m_followSeen = s;
				m_followStill = u.frame;
			}
			const bool changed = differs(m_beforePress);
			const bool settled = changed && u.frame >= m_followStill + secondsToFrames(0.03);
			if (u.frame >= m_followAt)
				m_followAt = 0;
			if (settled && !leaving && m.effectEngaged())
			{
				m_beforePress = s;
				if (!ownModel && s.model != u.appliedModel)
					u.presetModel = s.model;
				m_followModel.store(ownModel ? -1 : s.model);
				for (size_t k = 0; k < s.knobs.size(); ++k)
				{
					if (own(k))
					{
						m_followKnobs[k].store(-1);
						continue;
					}
					m_followKnobs[k].store(s.knobs[k]);
					// what handleAsyncUpdate will set the knob to
					u.followedAdc[k] = static_cast<int>(std::lround(static_cast<float>(s.knobs[k]) / 63.0f * 255.0f));
				}
				m_followUnit.store(u.id);
				m_followPending.store(true);
				triggerAsyncUpdate();
			}
		}

		if (!leaving)
			applyControls(u, panel, false);

		m_toMachine.pull(l, r, n);
		for (size_t i = 0; i < n; ++i) { m_mIn[2 * i] = l[i]; m_mIn[2 * i + 1] = r[i]; }
		m.process(m_mIn.data(), m_mOut.data(), n);
		if (m_fadeLeft > 0)
		{
			// the unit before this one plays the same input underneath, on its way out
			m_old->machine->process(m_mIn.data(), m_mOld.data(), n);
			for (size_t i = 0; i < n; ++i)
			{
				const float x = static_cast<float>(std::max(0, m_fadeLeft - static_cast<int>(i))) / g_fadeFrames;
				const float g = x * x * (3.0f - 2.0f * x);	// share of the old unit, eased at both ends
				m_mOut[2 * i] += g * (m_mOld[2 * i] - m_mOut[2 * i]);
				m_mOut[2 * i + 1] += g * (m_mOld[2 * i + 1] - m_mOut[2 * i + 1]);
			}
			m_fadeLeft -= static_cast<int>(n);
		}
		// a model load plays the unit's input in place of its output, see g_duckFrames. Decided here, a chunk at a
		// time, so that the cover lasts as long as the load whatever the size of the host's blocks
		if (const float target = u.frame < u.duckUntil ? 1.0f : 0.0f; target != 0.0f || m_duck != 0.0f)
		{
			for (size_t i = 0; i < n; ++i)
			{
				m_duck += juce::jlimit(-g_duckStep, g_duckStep, target - m_duck);
				m_mOut[2 * i] += m_duck * (m_mIn[2 * i] - m_mOut[2 * i]);
				m_mOut[2 * i + 1] += m_duck * (m_mIn[2 * i + 1] - m_mOut[2 * i + 1]);
			}
		}
		for (size_t i = 0; i < n; ++i) { l[i] = m_mOut[2 * i]; r[i] = m_mOut[2 * i + 1]; }
		m_fromMachine.push(l, r, n);

		u.frame += n;
		_frames -= n;

		m_clockFrames += n;
		if (const auto leds = m.leds(); leds != m_ringLeds)
		{
			const auto w = m_ledFifo.write(1);
			if (w.blockSize1 > 0)
			{
				m_ledRing[static_cast<size_t>(w.startIndex1)] = {m_clockFrames, leds};
				m_ringLeds = leds;
			}
		}
	}

	const auto leds = m.leds();
	m_leds.store(leds);
	{
		auto pack = [](const dl4::Machine::Settings& _s)
		{
			uint64_t v = static_cast<uint64_t>(_s.model);
			for (const auto k : _s.knobs) v = v << 8 | k;
			return v;
		};
		m_playing.store(pack(m.liveSettings()));
		m_playingToe.store(pack(m.toeSettings()));
	}
	m_engaged.store(m.effectEngaged());
	m_booted.store(m.dspRunning());
	// an edited preset blinks its LED: keep the preset it was on through the dark phase. In the looper a dark LED is
	// a stopped loop, not an edited preset
	const bool d = (leds & 1) && hasPresetD(static_cast<dl4::Product>(u.product));	// the DL4 has its tap LED there
	if (const int p = (leds & 8) ? FsA : (leds & 4) ? FsB : (leds & 2) ? FsC : d ? FsD : 0; m.dspRunning() && u.frame > secondsToFrames(1.2))
	{
		if (p != 0 || !m.effectEngaged() || m.inLooper())
			u.preset = p;
		else if (u.preset != 0)
			u.darkAt = u.frame;
	}
	const bool on = m.dspRunning() && m.effectEngaged();
	m_presetOn.store(on ? u.preset : 0);
	m_presetEdited.store(on && u.preset != 0 && u.darkAt != 0 && u.frame - u.darkAt < secondsToFrames(2.5));

	// keep a copy of the EEPROM (presets the user stores on the pedal) and of the preset that is on, for the plugin
	// state and for the next time this unit starts
	if (u.frame >= u.memoryCopyAt)
	{
		copyMemory(u);
		u.memoryCopyAt = u.frame + secondsToFrames(0.35);
	}
}

void Fw4Processor::handleMidi(const juce::MidiBuffer& _midi)
{
	if (_midi.isEmpty())
		return;
	const bool learning = m_learnTarget.load() >= 0;
	const auto& map = midiMap();
	auto set = [this](const char* _id, const float _v)
	{
		auto* p = m_state.getParameter(_id);
		if (std::abs(p->getValue() - _v) > 1.0e-6f)
			p->setValueNotifyingHost(_v);
	};
	// the editor's MIDI light counts channel messages (notes, controllers, program changes and the rest), not the
	// clock and other system messages, which some setups send all the time
	uint32_t seen = 0;
	for (const auto meta : _midi)
		seen += meta.numBytes > 0 && meta.data[0] < 0xf0 ? 1u : 0u;
	if (seen > 0)
		m_midiCount.fetch_add(seen, std::memory_order_relaxed);
	for (const auto meta : _midi)
	{
		const auto msg = meta.getMessage();
		const bool program = msg.isProgramChange();
		if (!program && !msg.isController())
			continue;
		const int channel = msg.getChannel();
		const int number = program ? msg.getProgramChangeNumber() : msg.getControllerNumber();
		const int value = program ? 127 : msg.getControllerValue();
		if (learning)
		{
			if (const auto w = m_midiFifo.write(1); w.blockSize1 > 0)
				m_midiRing[static_cast<size_t>(w.startIndex1)] = {program, channel, number, value};
			continue;
		}
		const auto hit = program ? map.program(channel, number) : map.controller(channel, number);
		if (MidiMap::isSwitch(hit.target))
		{
			// as the UI's switches: down, then up. A program change or a latching switch is one press
			constexpr int states[4] = {FsA, FsB, FsC, FsTap};
			const int state = states[hit.target - MidiMap::Switch1];
			if (program || hit.latching)
			{
				footswitch(state, true);
				footswitch(state, false);
			}
			else if (value < 64)
				footswitch(state, false);
			else if (m_downState.load() != state)	// some pedals repeat the value while held
				footswitch(state, true);
		}
		else if (hit.target == MidiMap::Expression)
		{
			set(PedalId, 1.0f);		// a pedal that moves is plugged in
			set(ExpressionId, map.scale(hit.target, value));
		}
		else if (MidiMap::isKnob(hit.target))
		{
			set(KnobIds[hit.target - MidiMap::Knob1], map.scale(hit.target, value));
		}
	}
}

void Fw4Processor::processBlock(juce::AudioBuffer<float>& _buffer, juce::MidiBuffer& _midi)
{
	juce::ScopedNoDenormals noDenormals;
	handleMidi(_midi);
	_midi.clear();
	const int n = _buffer.getNumSamples();
	const int chIn = getTotalNumInputChannels(), chOut = getTotalNumOutputChannels();
	if (n == 0 || chOut == 0)
		return;

	const float* inL = _buffer.getReadPointer(0);
	const float* inR = _buffer.getReadPointer(chIn > 1 ? 1 : 0);
	if (chIn > 1 && static_cast<size_t>(n) <= m_srcL.size())
	{
		feedEmptySide(inL, inR, n, static_cast<int>(m_state.getRawParameterValue(InputId)->load()) == InputAuto);
		inL = m_srcL.data();
		inR = m_srcR.data();
	}

	// an offline render has no reason to play the first part without the unit: wait for it
	if (isNonRealtime() && m_starting.load())
		m_bootDone.wait(10000);

	const juce::SpinLock::ScopedTryLockType sl(m_lock);
	if (sl.isLocked())
	{
		if (m_old && m_fadeLeft <= 0)
			retireOldUnit();
		if (!m_old)
			if (auto* next = m_ready.exchange(nullptr))
				adoptUnit(next);
	}
	const bool run = sl.isLocked() && m_unit != nullptr && static_cast<size_t>(n) <= m_inL.size();

	if (run)
	{
		m_toMachine.push(inL, inR, static_cast<size_t>(n));
		runMachine(m_toMachine.available());
		m_clockSeq.fetch_add(1);
		m_clockFrame.store(m_clockFrames);
		m_clockMs.store(juce::Time::getMillisecondCounterHiRes());
		m_clockBlockMs.store(1000.0 * n / m_hostRate);
		m_clockSeq.fetch_add(1);
		const auto avail = m_fromMachine.available();
		const auto take = std::min<size_t>(avail, static_cast<size_t>(n));
		m_fromMachine.pull(m_outL.data(), m_outR.data(), take);
		for (size_t i = take; i < static_cast<size_t>(n); ++i) m_outL[i] = m_outR[i] = 0.0f;
	}

	// with the effect off the pedal routes the input around the DSP; a short ramp avoids clicks. That input is
	// delayed by the latency the host was told, so that it stays in time with the host's other tracks and with the
	// unit's output it fades into
	const float target = run && m_engaged.load() ? 1.0f : 0.0f;
	const float step = 1.0f / (0.005f * static_cast<float>(m_hostRate));
	for (int i = 0; i < n; ++i)
	{
		m_wetGain += juce::jlimit(-step, step, target - m_wetGain);
		float dl = inL[i], dr = inR[i];
		if (!m_dryL.empty())
		{
			std::swap(dl, m_dryL[m_dryPos]);
			std::swap(dr, m_dryR[m_dryPos]);
			if (++m_dryPos == m_dryL.size())
				m_dryPos = 0;
		}
		const float wl = run ? m_outL[static_cast<size_t>(i)] : 0.0f;
		const float wr = run ? m_outR[static_cast<size_t>(i)] : 0.0f;
		m_inL[static_cast<size_t>(std::min(i, static_cast<int>(m_inL.size()) - 1))] = dl + m_wetGain * (wl - dl);
		m_inR[static_cast<size_t>(std::min(i, static_cast<int>(m_inR.size()) - 1))] = dr + m_wetGain * (wr - dr);
	}
	if (static_cast<size_t>(n) > m_inL.size())
		return;	// the host broke its promised block size: leave the input as it is
	_buffer.copyFrom(0, 0, m_inL.data(), n);
	if (chOut > 1)
		_buffer.copyFrom(1, 0, m_inR.data(), n);
}

void Fw4Processor::feedEmptySide(const float* _l, const float* _r, const int _n, const bool _auto)
{
	// Input Stereo: both sides as they come (ramped back from a filled side)
	// It never takes signal away: only a side below -80 dBFS (an unused input, its noise included) is filled, and
	// only once it has been that quiet for half a second while nothing or only the other side played. The count goes
	// on through silence, so a mono source has both sides from its first note. The moment both sides play, they are
	// apart again
	constexpr float silent = 1.0e-4f;	// -80 dBFS
	bool anyL = false, anyR = false;
	for (int i = 0; i < _n; ++i)
	{
		anyL |= std::abs(_l[i]) > silent;
		anyR |= std::abs(_r[i]) > silent;
	}
	m_silentL = anyL ? 0 : m_silentL + static_cast<size_t>(_n);
	m_silentR = anyR ? 0 : m_silentR + static_cast<size_t>(_n);
	const auto hold = static_cast<size_t>(0.5 * m_hostRate);
	if (!_auto || (anyL && anyR))
		m_emptySide = 0;
	else if (anyL && m_silentR >= hold)
		m_emptySide = 2;
	else if (anyR && m_silentL >= hold)
		m_emptySide = 1;

	const float targetL = m_emptySide == 1 ? 1.0f : 0.0f, targetR = m_emptySide == 2 ? 1.0f : 0.0f;
	const float step = 1.0f / (0.005f * static_cast<float>(m_hostRate));
	for (int i = 0; i < _n; ++i)
	{
		m_fillL += juce::jlimit(-step, step, targetL - m_fillL);
		m_fillR += juce::jlimit(-step, step, targetR - m_fillR);
		m_srcL[static_cast<size_t>(i)] = _l[i] + m_fillL * (_r[i] - _l[i]);
		m_srcR[static_cast<size_t>(i)] = _r[i] + m_fillR * (_l[i] - _r[i]);
	}
}

Fw4Processor::Memory Fw4Processor::memory() const
{
	// the running unit's panel is the parameters; a unit change in between is seen by m_panelUnit, see startUnit
	int live;
	Panel now;
	do
	{
		live = m_panelUnit.load();
		now = panelNow();
	}
	while (live != m_panelUnit.load());

	Memory r;
	const juce::SpinLock::ScopedLockType sl(m_memoryLock);
	for (int u = 0; u < 3; ++u)
	{
		const auto i = static_cast<size_t>(u);
		const juce::String id = RomLibrary::unitId(static_cast<dl4::Product>(u));
		const bool panel = u == live || m_havePanel[i];
		if (panel)
		{
			const auto& p = u == live ? now : m_panels[i];
			juce::String text(p.model);
			for (const float k : p.knobs)
				text << ' ' << juce::String(k, 6);
			r.emplace_back("panel_" + id, text);
		}
		if (panel || m_haveEeprom[i])
			r.emplace_back("preset_" + id, juce::String(m_presets[i]));
		if (m_haveEeprom[i])
			r.emplace_back("eeprom_" + id, juce::Base64::toBase64(m_eeproms[i].data(), sizeof(m_eeproms[i])));
		if (m_haveToe[i])
		{
			juce::StringArray toe;
			for (const int k : m_toes[i])
				toe.add(juce::String(k));
			r.emplace_back("toe_" + id, toe.joinIntoString(" "));
		}
	}
	return r;
}

void Fw4Processor::setMemory(const std::function<juce::String(const juce::String&)>& _get)
{
	for (int u = 0; u < 3; ++u)
	{
		const auto i = static_cast<size_t>(u);
		const juce::String id = RomLibrary::unitId(static_cast<dl4::Product>(u));
		const auto panel = juce::StringArray::fromTokens(_get("panel_" + id), " ", "");
		const auto toe = juce::StringArray::fromTokens(_get("toe_" + id), " ", "");
		const auto preset = _get("preset_" + id);
		juce::MemoryOutputStream eeprom;
		const auto text = _get("eeprom_" + id);
		const bool haveEeprom = text.isNotEmpty() && juce::Base64::convertFromBase64(eeprom, text) && eeprom.getDataSize() == sizeof(m_eeproms[i]);

		const juce::SpinLock::ScopedLockType sl(m_memoryLock);
		if (panel.size() == NumKnobs + 1)
		{
			m_panels[i].model = juce::jlimit(0, 15, panel[0].getIntValue());
			for (int k = 0; k < NumKnobs; ++k)
				m_panels[i].knobs[static_cast<size_t>(k)] = juce::jlimit(0.0f, 1.0f, panel[k + 1].getFloatValue());
			m_havePanel[i] = true;
		}
		if (preset.isNotEmpty())
			m_presets[i] = juce::jlimit(0, static_cast<int>(FsD), preset.getIntValue());
		if (toe.size() == NumKnobs)
		{
			for (int k = 0; k < NumKnobs; ++k)
				m_toes[i][static_cast<size_t>(k)] = juce::jlimit(0, 63, toe[k].getIntValue());
			m_haveToe[i] = true;
		}
		if (haveEeprom)
		{
			std::memcpy(m_eeproms[i].data(), eeprom.getData(), sizeof(m_eeproms[i]));
			m_haveEeprom[i] = true;
		}
		if (preset.isNotEmpty() || haveEeprom)
			m_memoryWriter[i] = 0;	// not the unit that runs now: it is on its way out
	}
}

void Fw4Processor::keepMemory()
{
	const juce::ScopedLock sl(m_keptLock);
	auto now = memory();
	if (now == m_keptMemory)
		return;
	const auto file = settings();
	for (const auto& [key, text] : now)
		file->setValue(key, text);
	m_keptMemory = std::move(now);
}

void Fw4Processor::getStateInformation(juce::MemoryBlock& _dest)
{
	// no firmware in here: only which unit runs, the controls and what every unit remembers
	auto tree = m_state.copyState();
	tree.setProperty("unit", hasRom() ? RomLibrary::unitId(product()) : "", nullptr);
	for (const auto& [key, text] : memory())
		tree.setProperty(key, text, nullptr);
	if (auto xml = tree.createXml())
		copyXmlToBinary(*xml, _dest);
}

void Fw4Processor::setStateInformation(const void* _data, const int _size)
{
	auto xml = getXmlFromBinary(_data, _size);
	if (!xml)
		return;
	auto tree = juce::ValueTree::fromXml(*xml);
	if (!tree.isValid())
		return;

	// The parameters become the panel of the state's unit. What this instance has of a unit stays where the state
	// says nothing about it
	if (const int had = m_panelUnit.load(); had >= 0)
	{
		const juce::SpinLock::ScopedLockType sl(m_memoryLock);
		m_panels[static_cast<size_t>(had)] = panelNow();
		m_havePanel[static_cast<size_t>(had)] = true;
	}
	m_panelUnit.store(-1);

	int unit = -1;
	for (int u = 0; u < 3; ++u)
		if (tree.getProperty("unit").toString() == RomLibrary::unitId(static_cast<dl4::Product>(u)))
			unit = u;
	// a state from before every unit had a panel and a preset of its own: what it has is that of its unit
	const bool single = unit >= 0 && !tree.hasProperty(juce::String("panel_") + RomLibrary::unitId(static_cast<dl4::Product>(unit)));
	setMemory([&tree, single, unit](const juce::String& _key)
	{
		const bool preset = single && _key == juce::String("preset_") + RomLibrary::unitId(static_cast<dl4::Product>(unit));
		return tree.getProperty(preset ? juce::String("preset") : _key).toString();
	});
	for (int i = tree.getNumProperties(); i-- > 0;)
		if (const auto name = tree.getPropertyName(i).toString(); name == "unit" || name.startsWith("preset") || name.startsWith("panel_") || name.startsWith("eeprom_") || name.startsWith("toe_"))
			tree.removeProperty(name, nullptr);
	m_state.replaceState(tree);
	if (single)
	{
		const juce::SpinLock::ScopedLockType sl(m_memoryLock);
		m_panels[static_cast<size_t>(unit)] = panelNow();
		m_havePanel[static_cast<size_t>(unit)] = true;
	}

	// restart with the restored memory and controls; a project's unit that is not installed here keeps the current one
	if (!(unit >= 0 && startUnit(static_cast<dl4::Product>(unit), false)) && hasRom())
		startUnit(product(), false);

	// loading a project is no change to how the units were left: the settings file keeps what it has
	const juce::ScopedLock sl(m_keptLock);
	m_keptMemory = memory();
}

juce::AudioProcessorEditor* Fw4Processor::createEditor()
{
	// the HTML editor when the system has a WebView (WebKitGTK on Linux), the native one otherwise
	if (Fw4WebEditor::isSupported())
		return new Fw4WebEditor(*this);
	return new Fw4Editor(*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
	return new Fw4Processor();
}
