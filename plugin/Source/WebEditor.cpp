#include "WebEditor.h"

#include "BinaryData.h"
#include "FamilyLinks.h"
#include "RomLibrary.h"

#if JUCE_LINUX || JUCE_BSD
 #include <dlfcn.h>
#endif

namespace
{
	// The page has two layouts, wide (selector and knobs side by side) and narrow (knobs under the selector), and
	// takes the one that comes out larger in the window, scaled to fit: these are their sizes, margin included
	// (LAYOUTS in ui/index.html), without the bar over them, which does not scale (BAR there). The window opens wide, at 80%, and may take any shape
	constexpr int g_wideW = 1152, g_wideH = 578, g_narrowH = 728, g_barH = 44;


	std::vector<std::byte> pageBytes()
	{
		const auto* p = reinterpret_cast<const std::byte*>(BinaryData::index_html);
		return {p, p + BinaryData::index_htmlSize};
	}

	// What the page needs of the WebView, apart from the page itself. On Windows that is WebView2, which JUCE only
	// uses when asked to (its default there is the old Internet Explorer control, which cannot serve the page or
	// talk to it), and WebView2 keeps its data in a folder that has to be writable: the host's own is often not
	juce::WebBrowserComponent::Options baseOptions()
	{
		return juce::WebBrowserComponent::Options{}
#if JUCE_WINDOWS
			.withBackend(juce::WebBrowserComponent::Options::Backend::webview2)
			.withWinWebView2Options(juce::WebBrowserComponent::Options::WinWebView2{}
				.withUserDataFolder(RomLibrary::folder().getSiblingFile("WebView2")))
#endif
			.withNativeIntegrationEnabled();
	}
}

struct Fw4WebEditor::Browser : juce::WebBrowserComponent
{
	Browser(const Options& _o, std::function<void()> _onLoaded) : WebBrowserComponent(_o), onLoaded(std::move(_onLoaded)) {}
	void pageFinishedLoading(const juce::String&) override { if (onLoaded) onLoaded(); }
	std::function<void()> onLoaded;
};

juce::WebBrowserComponent::Options Fw4WebEditor::options(Fw4WebEditor& _self)
{
	return baseOptions()
		.withKeepPageLoadedWhenBrowserIsHidden()
		.withResourceProvider([](const juce::String& _path) -> std::optional<juce::WebBrowserComponent::Resource>
		{
			if (_path == "/" || _path == "/index.html")
				return juce::WebBrowserComponent::Resource{pageBytes(), "text/html; charset=utf-8"};
			return std::nullopt;
		})
		.withEventListener("box4", [&_self](const juce::var& _msg) { _self.onUiEvent(_msg); });
}

bool Fw4WebEditor::isSupported()
{
#if JUCE_LINUX || JUCE_BSD
	// JUCE says yes here whether WebKitGTK is installed or not, and then shows an empty window. These are the
	// libraries its WebView loads (plugin/patches/juce8-linux-webview.patch); each brings GTK and the rest with it
	static const bool installed = []
	{
		for (const char* name : {"libwebkit2gtk-4.1.so.0", "libwebkit2gtk-4.0.so.37"})
			if (void* lib = dlopen(name, RTLD_LAZY | RTLD_LOCAL))
			{
				dlclose(lib);
				return true;
			}
		return false;
	}();
	if (!installed)
		return false;
#endif
	return juce::WebBrowserComponent::areOptionsSupported(baseOptions());
}

Fw4WebEditor::Fw4WebEditor(Fw4Processor& _p) : AudioProcessorEditor(_p), m_proc(_p)
{
	m_sentKnobs.fill(-1.0f);
	m_sentMidiCount = m_proc.midiCount();	// what came before the window opened does not blink
	m_browser = std::make_unique<Browser>(options(*this), [this]
	{
		m_loaded = true;
		call("setVersion", {JucePlugin_VersionString});
		pushAll();
	});
	addAndMakeVisible(*m_browser);

	setResizable(true, true);
	// below ~66% the text gets too small to read, even with the page enlarging it at small sizes: at the smallest
	// window the wide layout still comes out at that
	setResizeLimits(g_wideW * 2 / 3, g_wideH * 2 / 3 + g_barH, g_wideW * 2, g_narrowH * 2 + g_barH);
	setSize(g_wideW * 4 / 5, g_wideH * 4 / 5 + g_barH);

	m_browser->goToURL(juce::WebBrowserComponent::getResourceProviderRoot());
	startTimerHz(30);
	m_updates->start();
}

Fw4WebEditor::~Fw4WebEditor()
{
	stopTimer();
	for (int i = 0; i < Fw4Processor::NumKnobs; ++i)
		if (m_dragging[static_cast<size_t>(i)])
			knobParam(i)->endChangeGesture();
	if (m_exprDragging)
		param(Fw4Processor::ExpressionId)->endChangeGesture();
	if (m_proc.learning() >= 0)
		m_proc.setLearning(-1);
}

void Fw4WebEditor::resized()
{
	m_browser->setBounds(getLocalBounds());
}

juce::RangedAudioParameter* Fw4WebEditor::knobParam(const int _i) const
{
	return m_proc.state().getParameter(Fw4Processor::KnobIds[juce::jlimit(0, Fw4Processor::NumKnobs - 1, _i)]);
}

juce::RangedAudioParameter* Fw4WebEditor::modelParam() const
{
	return m_proc.state().getParameter("model");
}

juce::RangedAudioParameter* Fw4WebEditor::inputParam() const
{
	return m_proc.state().getParameter(Fw4Processor::InputId);
}

void Fw4WebEditor::call(const juce::String& _fn, const juce::Array<juce::var>& _args)
{
	if (!m_loaded)
		return;
	auto* o = new juce::DynamicObject();
	o->setProperty("fn", _fn);
	o->setProperty("args", _args);
	m_browser->emitEventIfBrowserIsVisible("box4", juce::var(o));
}

void Fw4WebEditor::onUiEvent(const juce::var& _msg)
{
	const auto type = _msg["type"].toString();
	if (type == "param")
	{
		const int id = _msg["id"];
		const auto v = static_cast<float>(static_cast<double>(_msg["value"]));
		auto* p = knobParam(id);
		const bool gesture = !m_dragging[static_cast<size_t>(juce::jlimit(0, Fw4Processor::NumKnobs - 1, id))];
		if (gesture) pedalToEnd();
		if (gesture) p->beginChangeGesture();
		p->setValueNotifyingHost(v);
		if (gesture) p->endChangeGesture();
		m_sentKnobs[static_cast<size_t>(juce::jlimit(0, Fw4Processor::NumKnobs - 1, id))] = v;
	}
	else if (type == "gesture")
	{
		const int id = juce::jlimit(0, Fw4Processor::NumKnobs - 1, static_cast<int>(_msg["id"]));
		const bool begin = _msg["begin"];
		if (begin != m_dragging[static_cast<size_t>(id)])
		{
			m_dragging[static_cast<size_t>(id)] = begin;
			if (begin) pedalToEnd();
			if (begin) knobParam(id)->beginChangeGesture();
			else knobParam(id)->endChangeGesture();
		}
	}
	else if (type == "model")
	{
		const int m = juce::jlimit(0, 15, static_cast<int>(_msg["value"]));
		auto* p = modelParam();
		p->beginChangeGesture();
		p->setValueNotifyingHost(p->convertTo0to1(static_cast<float>(m)));
		p->endChangeGesture();
		m_sentModel = m;
	}
	else if (type == "input")
	{
		const int v = juce::jlimit(0, 1, static_cast<int>(_msg["value"]));
		auto* p = inputParam();
		p->beginChangeGesture();
		p->setValueNotifyingHost(p->convertTo0to1(static_cast<float>(v)));
		p->endChangeGesture();
		m_sentInput = v;
	}
	else if (type == "pedal" || type == "expression")
	{
		// the pedal plugged in or out; where it stands (moving it plugs it in)
		const bool pedal = type == "pedal";
		const auto v = static_cast<float>(static_cast<double>(_msg["value"]));
		auto set = [](juce::RangedAudioParameter* _p, const float _v, const bool _gesture)
		{
			if (_gesture) _p->beginChangeGesture();
			_p->setValueNotifyingHost(_v);
			if (_gesture) _p->endChangeGesture();
		};
		if (!pedal || v > 0.5f)
			if (param(Fw4Processor::PedalId)->getValue() < 0.5f)
				set(param(Fw4Processor::PedalId), 1.0f, true);
		if (pedal)
			set(param(Fw4Processor::PedalId), v > 0.5f ? 1.0f : 0.0f, true);
		else
		{
			set(param(Fw4Processor::ExpressionId), juce::jlimit(0.0f, 1.0f, v), !m_exprDragging);
			m_sentExpression = juce::jlimit(0.0f, 1.0f, v);
		}
	}
	else if (type == "exprGesture")
	{
		const bool begin = _msg["begin"];
		if (begin != m_exprDragging)
		{
			m_exprDragging = begin;
			if (begin) param(Fw4Processor::ExpressionId)->beginChangeGesture();
			else param(Fw4Processor::ExpressionId)->endChangeGesture();
		}
	}
	else if (type == "learn")
	{
		// what came in before is not for this target
		const int target = static_cast<int>(_msg["target"]);
		m_proc.setLearning(-1);
		std::array<Fw4Processor::MidiEvent, 64> stale;
		while (m_proc.takeMidiEvents(stale.data(), static_cast<int>(stale.size())) > 0) {}
		m_learnHave = false;
		if (target >= 0 && target < MidiMap::NumTargets)
			m_proc.setLearning(target);
	}
	else if (type == "forget")
	{
		const int target = static_cast<int>(_msg["target"]);
		if (target >= 0 && target < MidiMap::NumTargets)
			Fw4Processor::setMidiBinding(target, {});
	}
	else if (type == "latching")
	{
		const int target = static_cast<int>(_msg["target"]);
		if (MidiMap::isSwitch(target))
		{
			auto b = Fw4Processor::midiMap().get(target);
			b.latching = static_cast<bool>(_msg["value"]);
			Fw4Processor::setMidiBinding(target, b);
		}
	}
	else if (type == "invert" || type == "fullRange")
	{
		const int target = static_cast<int>(_msg["target"]);
		if (MidiMap::isContinuous(target))
		{
			auto b = Fw4Processor::midiMap().get(target);
			if (type == "invert")
				b.invert = static_cast<bool>(_msg["value"]);
			else
				b.lo = 0, b.hi = 127;
			Fw4Processor::setMidiBinding(target, b);
		}
	}
	else if (type == "learnDone")
	{
		if (m_proc.learning() == MidiMap::Expression && m_learnHave)
			finishRange();
	}
	else if (type == "midiDefaults")
	{
		Fw4Processor::resetMidiMap();
	}
	else if (type == "factoryPresets")
	{
		if (m_proc.restoreFactoryPresets())
			call("notify", {m_proc.romStatus().upToFirstOccurrenceOf(" ", false, false) + ": factory presets restored"});
	}
	else if (type == "midiTipDone")
	{
		Fw4Processor::setMidiTipSeen();
		m_sentMidiTip = 0;
	}
	else if (type == "names")
	{
		Fw4Processor::setModelKnobNames(static_cast<bool>(_msg["value"]));
		m_sentNames = static_cast<bool>(_msg["value"]) ? 1 : 0;
	}
	else if (type == "switch")
	{
		const int index = juce::jlimit(0, 3, static_cast<int>(_msg["index"]));
		constexpr int states[4] = {Fw4Processor::FsA, Fw4Processor::FsB, Fw4Processor::FsC, Fw4Processor::FsTap};
		m_proc.footswitch(states[index], static_cast<bool>(_msg["down"]));
	}
	else if (type == "unit")
	{
		const auto id = _msg["id"].toString();
		for (int u = 0; u < RomLibrary::NumUnits; ++u)
			if (id == RomLibrary::unitId(static_cast<dl4::Product>(u)))
				m_proc.selectUnit(static_cast<dl4::Product>(u));
		pushAll();
	}
	else if (type == "addRoms")
	{
		chooseRom();
	}
	else if (type == "romData")
	{
		// the files of one drop come one by one, then "romDone": they are one import, with one result to show
		juce::MemoryOutputStream mo;
		if (juce::Base64::convertFromBase64(mo, _msg["data"].toString()))
			m_dropped.push_back(mo.getMemoryBlock());
	}
	else if (type == "romDone")
	{
		const auto summary = m_proc.addRomData(m_dropped);
		m_dropped.clear();
		pushAll();
		call("notify", {summary});
	}
	else if (type == "openUpdate")
	{
		// the release page, in the user's browser: nothing is downloaded or installed from here
		// not the release's own page: what the check learnt can be a day old, and a newer one may be out since
		if (m_updates->newer().version.isNotEmpty())
			juce::URL(juce::String(UpdateCheck::kReleases) + "latest").launchInDefaultBrowser();
	}
	else if (type == "skipUpdate")
	{
		m_updates->skip();
	}
	else if (type == "openLink")
	{
		if (const auto url = familyLink(_msg["id"].toString(), "box4"); !url.isEmpty())
			url.launchInDefaultBrowser();
		if (_msg["id"].toString() == "kofi")
			m_support.done();
	}
	else if (type == "noSupport")
	{
		m_support.done();
	}
}

bool Fw4WebEditor::isInterestedInFileDrag(const juce::StringArray&)
{
	return true;
}

void Fw4WebEditor::fileDragEnter(const juce::StringArray&, int, int)
{
	call("setDragging", {true});
}

void Fw4WebEditor::fileDragExit(const juce::StringArray&)
{
	call("setDragging", {false});
}

void Fw4WebEditor::filesDropped(const juce::StringArray& _files, int, int)
{
	call("setDragging", {false});
	juce::Array<juce::File> items;
	for (const auto& f : _files)
		items.add(juce::File(f));
	const auto summary = m_proc.addRoms(items);
	pushAll();
	call("notify", {summary});
}

void Fw4WebEditor::chooseRom()
{
	m_chooser = std::make_unique<juce::FileChooser>("Add EPROM images (64 KB .bin, or .zip)", juce::File::getSpecialLocation(juce::File::userHomeDirectory), "*");
	m_chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
		| juce::FileBrowserComponent::canSelectMultipleItems, [this](const juce::FileChooser& _fc)
	{
		const auto files = _fc.getResults();
		if (files.isEmpty())
			return;
		const auto summary = m_proc.addRoms(files);
		pushAll();
		call("notify", {summary});
	});
}

void Fw4WebEditor::pollLearn()
{
	const int target = m_proc.learning();
	if (target < 0)
		return;
	const double now = juce::Time::getMillisecondCounterHiRes();
	std::array<Fw4Processor::MidiEvent, 64> ev;
	const int got = m_proc.takeMidiEvents(ev.data(), static_cast<int>(ev.size()));
	auto finish = [&](const Fw4Processor::MidiEvent& _e, const bool _latching)
	{
		MidiMap::Binding b;
		(_e.program ? b.pc : b.cc) = _e.number;
		b.channel = _e.channel;
		b.latching = _latching;
		endLearn(&b);
	};
	for (int i = 0; i < got; ++i)
	{
		const auto& e = ev[static_cast<size_t>(i)];
		if (target == MidiMap::Expression)
		{
			// the controller that moves first, and the range of values it sends while the pedal is rocked
			if (e.program || (m_learnHave && (e.channel != m_learnFirst.channel || e.number != m_learnFirst.number)))
				continue;
			const int lo = m_learnHave ? std::min(m_learnLo, e.value) : e.value, hi = m_learnHave ? std::max(m_learnHi, e.value) : e.value;
			if (!m_learnHave || lo != m_learnLo || hi != m_learnHi)
			{
				MidiMap::Binding b;
				b.cc = e.number;
				b.channel = e.channel;
				b.lo = lo;
				b.hi = hi > lo ? hi : lo + 1;
				call("learnProgress", {target, MidiMap::describe(b)});
			}
			if (!m_learnHave)
				m_learnFirst = e;
			m_learnHave = true;
			m_learnLo = lo;
			m_learnHi = hi;
			m_learnAt = now;
			continue;
		}
		if (!MidiMap::isSwitch(target))
		{
			// the knobs take a controller
			if (!e.program)
			{
				MidiMap::Binding b;
				b.cc = e.number;
				b.channel = e.channel;
				b.invert = Fw4Processor::midiMap().get(target).invert;
				return endLearn(&b);
			}
			continue;
		}
		if (e.program)
			return finish(e, false);
		if (!m_learnHave)
		{
			m_learnHave = true;
			m_learnFirst = e;
			m_learnAt = now;
			if (e.value < 64)
				return finish(e, true);		// a latching switch going off
		}
		else if (!e.program && e.channel == m_learnFirst.channel && e.number == m_learnFirst.number && e.value < 64)
			return finish(m_learnFirst, false);	// let go: momentary
	}
	// the expression pedal: still for 2 s once it has gone some way
	if (target == MidiMap::Expression)
	{
		if (m_learnHave && m_learnHi - m_learnLo >= 16 && now - m_learnAt > 2000.0)
			finishRange();
		return;
	}
	// held for more than a moment with nothing after it: one message per press
	if (m_learnHave && now - m_learnAt > 1500.0)
		finish(m_learnFirst, true);
}

void Fw4WebEditor::finishRange()
{
	MidiMap::Binding b;
	b.cc = m_learnFirst.number;
	b.channel = m_learnFirst.channel;
	// a range too short to be the pedal's travel: the whole one
	if (m_learnHi - m_learnLo >= 16)
		b.lo = m_learnLo, b.hi = m_learnHi;
	b.invert = Fw4Processor::midiMap().get(MidiMap::Expression).invert;
	endLearn(&b);
}

float Fw4WebEditor::shownKnob(const int _i) const
{
	// The pedal plays every knob between its heel-down and toe-down setting (see Machine::ExpressionAdc): a knob whose
	// two settings differ turns with the pedal. Where they are the same, or with no pedal, the knob shows its parameter
	const float v = knobParam(_i)->getValue();
	if (param(Fw4Processor::PedalId)->getValue() < 0.5f || !m_proc.booted())
		return v;
	const int heel = m_proc.playing()[static_cast<size_t>(_i) + 1], toe = m_proc.playingToe()[static_cast<size_t>(_i) + 1];
	if (heel == toe)
		return v;
	// the pedal's position as the firmware has it: its readings over the whole range it has been moved through
	const int adc = static_cast<int>(std::lround(param(Fw4Processor::ExpressionId)->getValue() * dl4::Machine::ExpressionToe));
	const int pos = std::min(63, (adc >> 2) * 63 / (dl4::Machine::ExpressionToe >> 2));
	const float plays = static_cast<float>(heel) + static_cast<float>((toe - heel) * pos) / 63.0f;
	// at an end, the parameter itself (the firmware keeps 6 bits of it)
	return std::lround(plays) == std::lround(v * 63.0f) ? v : plays / 63.0f;
}

void Fw4WebEditor::pedalToEnd()
{
	// Between heel and toe a knob would set one end while the effect plays a blend of both: the pedal goes to the end
	// whose setting the knob sets (the same halves as the firmware's), so that what it shows is what plays
	if (param(Fw4Processor::PedalId)->getValue() < 0.5f)
		return;
	auto* e = param(Fw4Processor::ExpressionId);
	const float v = e->getValue();
	if (v <= 0.0f || v >= 1.0f)
		return;
	const bool toe = (static_cast<int>(std::lround(v * dl4::Machine::ExpressionToe)) >> 2) >= 32;
	e->beginChangeGesture();
	e->setValueNotifyingHost(toe ? 1.0f : 0.0f);
	e->endChangeGesture();
}

void Fw4WebEditor::endLearn(const MidiMap::Binding* _learned)
{
	const int target = m_proc.learning();
	m_proc.setLearning(-1);
	m_learnHave = false;
	if (_learned != nullptr && target >= 0)
		Fw4Processor::setMidiBinding(target, *_learned);
	call("learned", {target, _learned != nullptr ? MidiMap::describe(*_learned) : juce::String()});
}

void Fw4WebEditor::pushAll()
{
	if (!m_loaded)
		return;
	m_sentProduct = -2;
	m_sentModel = -1;
	m_sentInput = -1;
	m_sentNames = -1;
	m_sentPedal = -1;
	m_sentExpression = -1.0f;
	m_sentMidi.clear();
	m_sentMidiTip = -1;
	m_sentKnobs.fill(-1.0f);
	m_sentLeds = 0xffffffff;
	m_ledsDueMs = 0.0;
	// changes made before the page was there: it starts from the LEDs as they are
	std::array<Fw4Processor::LedChange, 64> stale;
	while (m_proc.takeLedChanges(stale.data(), static_cast<int>(stale.size())) > 0) {}
	m_sentStatus.clear();
	m_sentInstalled = 0xffffffff;
	m_updateSerial = ~0u;
	timerCallback();
}

void Fw4WebEditor::updateLeds()
{
	// The firmware moves the tap LED in 50 ms steps, which a short delay makes plain: a 150 ms echo blinks 50 ms
	// on, 100 off. Polling the LEDs would add the host's block and this timer's period to every step, so each change
	// goes to the page with the time it is due instead: the moment the audio thread made it, a block and a timer
	// period later, when it is sure to have been seen
	constexpr double margin = 50.0;
	const double now = juce::Time::getMillisecondCounterHiRes();
	const auto clock = m_proc.ledClock();
	std::array<Fw4Processor::LedChange, 64> changes;
	for (int got; (got = m_proc.takeLedChanges(changes.data(), static_cast<int>(changes.size()))) > 0;)
		for (int i = 0; i < got; ++i)
		{
			const auto& c = changes[static_cast<size_t>(i)];
			const double ago = static_cast<double>(static_cast<int64_t>(clock.frame - c.frame)) * 1000.0 / Fw4Processor::MachineRate;
			const double due = clock.ms + clock.blockMs + margin - ago;
			sendLeds(c.leds, due - now);
			m_ledsDueMs = std::max(m_ledsDueMs, due);
		}

	// what came without a change: a unit that starts (dark), one the boot thread hands over, no audio running
	if (const uint32_t leds = m_proc.leds(); leds != m_sentLeds && now > m_ledsDueMs + margin)
		sendLeds(leds, 0.0);
}

void Fw4WebEditor::sendLeds(const uint32_t _leds, const double _delayMs)
{
	// latch outputs 3/2/1 are the preset switches A/B/C, output 0 the tap LED (MM4, FM4: preset D)
	m_sentLeds = _leds;
	juce::Array<juce::var> arr;
	arr.add((_leds & 8) ? "red" : "off");
	arr.add((_leds & 4) ? "red" : "off");
	arr.add((_leds & 2) ? "red" : "off");
	arr.add((_leds & 1) ? "red" : "off");
	call("setLeds", {juce::var(arr), juce::roundToInt(std::max(0.0, _delayMs))});
}

void Fw4WebEditor::timerCallback()
{
	if (!m_loaded)
		return;

	const int product = m_proc.hasRom() ? static_cast<int>(m_proc.product()) : -1;
	const auto installed = Fw4Processor::installedUnits();
	if (product != m_sentProduct || installed != m_sentInstalled)
	{
		m_sentProduct = product;
		m_sentInstalled = installed;
		auto* units = new juce::DynamicObject();
		for (int u = 0; u < RomLibrary::NumUnits; ++u)
			units->setProperty(RomLibrary::unitId(static_cast<dl4::Product>(u)), (installed >> u & 1) != 0);
		auto* info = new juce::DynamicObject();
		info->setProperty("installed", juce::var(units));
		info->setProperty("unit", product >= 0 ? RomLibrary::unitId(m_proc.product()) : "");
		call("setUnits", {juce::var(info)});
		m_sentModel = -1;
		m_sentKnobs.fill(-1.0f);
		m_sentLeds = 0xffffffff;
		m_sentStatus.clear();
	}

	// parameters changed by the host (automation, presets, the generic editor)
	for (int i = 0; i < Fw4Processor::NumKnobs; ++i)
	{
		const float v = shownKnob(i);
		if (!m_dragging[static_cast<size_t>(i)] && std::abs(v - m_sentKnobs[static_cast<size_t>(i)]) > 1.0e-4f)
		{
			m_sentKnobs[static_cast<size_t>(i)] = v;
			call("setParam", {i, v});
		}
	}
	const int model = juce::roundToInt(modelParam()->convertFrom0to1(modelParam()->getValue()));
	if (model != m_sentModel)
	{
		m_sentModel = model;
		call("setModel", {model});
	}

	const int input = juce::roundToInt(inputParam()->convertFrom0to1(inputParam()->getValue()));
	if (input != m_sentInput)
	{
		m_sentInput = input;
		call("setInput", {input});
	}

	// the expression pedal
	if (const int pedal = param(Fw4Processor::PedalId)->getValue() > 0.5f ? 1 : 0; pedal != m_sentPedal)
	{
		m_sentPedal = pedal;
		call("setPedal", {pedal == 1});
	}
	if (const float v = param(Fw4Processor::ExpressionId)->getValue(); !m_exprDragging && std::abs(v - m_sentExpression) > 1.0e-4f)
	{
		m_sentExpression = v;
		call("setExpression", {v});
	}

	// the MIDI map, one for every instance: what works each control, in the order of MidiMap::Target
	if (const auto& map = Fw4Processor::midiMap(); map.toJson() != m_sentMidi)
	{
		m_sentMidi = map.toJson();
		juce::Array<juce::var> list;
		for (int t = 0; t < MidiMap::NumTargets; ++t)
		{
			const auto b = map.get(t);
			auto* o = new juce::DynamicObject();
			o->setProperty("text", MidiMap::describe(b));
			o->setProperty("latching", b.latching);
			o->setProperty("invert", b.invert);
			o->setProperty("full", b.fullRange());
			list.add(juce::var(o));
		}
		call("setMidi", {juce::var(list)});
	}
	pollLearn();

	// the MIDI light: MIDI came in since the last look
	if (const auto n = m_proc.midiCount(); n != m_sentMidiCount)
	{
		m_sentMidiCount = n;
		call("midiActivity", {});
	}
	// the pointer to MIDI, until it has been answered in any window. The Audio Unit takes no MIDI: none there
	if (const int tip = !Fw4Processor::midiTipSeen() && m_proc.wrapperType != juce::AudioProcessor::wrapperType_AudioUnit ? 1 : 0;
		tip != m_sentMidiTip)
	{
		m_sentMidiTip = tip;
		call("setMidiTip", {tip == 1});
	}

	// one setting for every instance: another editor that changes it changes this one too
	if (const int names = Fw4Processor::modelKnobNames() ? 1 : 0; names != m_sentNames)
	{
		m_sentNames = names;
		call("setNames", {names == 1});
	}

	updateLeds();

	// a newer release, once the check has found one (or the user has skipped it, here or in another window)
	if (const auto serial = m_updates->serial(); serial != m_updateSerial)
	{
		m_updateSerial = serial;
		call("setUpdate", {m_updates->newer().version});
	}
	if (m_support.due(isShowing() && m_proc.hasRom(), m_updates->newer().version.isNotEmpty() || m_sentMidiTip == 1))
		call("showSupport", {});

	if (m_proc.hasRom())
	{
		const bool isDl4 = m_proc.product() == dl4::Product::DL4;
		const juce::String letters = isDl4 ? "A, B or C" : "A, B, C or D";
		const juce::String preset = juce::String::charToString(static_cast<juce::juce_wchar>('A' + m_proc.presetOn() - 1));
		// state: a short word or two for what the pedal does; hint: what the switches do about it; kind styles the state
		juce::String state, hint, kind = "on";
		if (!m_proc.booted())
			state = "Starting", kind = "busy";
		else if (isDl4 && m_proc.playing()[0] == 15)
			state = "Loop Sampler";
		else if (!m_proc.engaged())
			state = "Off", hint = letters + " loads a preset", kind = "off";
		else if (m_proc.presetOn() == 0)
			state = "On";
		else if (m_proc.presetEdited())
			state = "Preset " + preset + " edited", hint = "hold " + preset + " for 3 s to store it", kind = "edit";
		else
			state = "Preset " + preset, hint = "press " + preset + " again to turn off";

		// the image name is "DL4 1.03": the unit buttons already name the unit, so only its version is shown
		const juce::String rom = m_proc.romStatus();
		const juce::String version = rom.containsChar(' ') ? rom.fromFirstOccurrenceOf(" ", false, false) : rom;

		const juce::String status = state + "|" + hint + "|" + kind + "|" + version;
		if (status != m_sentStatus)
		{
			m_sentStatus = status;
			call("setStatus", {state, hint, kind, version});
		}
	}
}
