// Offline check of the plugin processor at a host rate: boot, preset, tone burst, echoes, state round trip, and
// changing the unit while audio runs. Usage: fw4test <image, folder or zip> [host rate]
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>
#include "../Source/PluginProcessor.h"
#include "../Source/RomLibrary.h"

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter();
#if JUCE_LINUX
namespace juce::detail { bool dispatchNextMessageOnSystemQueue(bool); }	// juce_Messaging_linux.cpp
#endif

static void render(juce::AudioProcessor& p, double sr, double seconds, double toneAt, std::vector<float>& outL)
{
	const int bs = 256;
	juce::AudioBuffer<float> buf(2, bs);
	juce::MidiBuffer midi;
	const auto total = static_cast<int>(seconds * sr);
	for (int pos = 0; pos < total; pos += bs)
	{
		for (int i = 0; i < bs; ++i)
		{
			const double t = (pos + i) / sr;
			const float v = (t >= toneAt && t < toneAt + 0.2) ? 0.3f * static_cast<float>(std::sin(2 * M_PI * 440 * (t - toneAt))) : 0.0f;
			buf.setSample(0, i, v); buf.setSample(1, i, v);
		}
		p.processBlock(buf, midi);
		for (int i = 0; i < bs; ++i) outL.push_back(buf.getSample(0, i));
	}
}

static void report(const std::vector<float>& x, double sr, double from, double to)
{
	for (double t = from; t < to; t += 0.1)
	{
		double e = 0; const auto a = static_cast<size_t>(t * sr), b = static_cast<size_t>((t + 0.1) * sr);
		for (size_t i = a; i < b && i < x.size(); ++i) e += x[i] * x[i];
		std::printf("  %5.2fs %.4f %s\n", t, std::sqrt(e / (b - a)), std::string(static_cast<size_t>(std::sqrt(e / (b - a)) * 200), '#').c_str());
	}
}

int main(int argc, char** argv)
{
	juce::ScopedJuceInitialiser_GUI gui;
	// the units' memories of this run go into a file of its own, not into the user's
	const auto settingsFile = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("fw4test.settings");
	settingsFile.deleteFile();
	Fw4Processor::setSettingsFile(settingsFile);
	std::unique_ptr<juce::AudioProcessor> p(createPluginFilter());
	auto& fw = dynamic_cast<Fw4Processor&>(*p);
	const double sr = argc > 2 ? std::atof(argv[2]) : 48000.0;
	p->setPlayConfigDetails(2, 2, sr, 256);
	p->setNonRealtime(true);	// offline: the first block waits for the unit to start
	p->prepareToPlay(sr, 256);
	std::printf("import: %s\n", fw.addRoms({juce::File(argv[1])}).toRawUTF8());
	if (!fw.selectUnit(dl4::Product::DL4)) return 1;
	std::printf("%s, latency %d samples at %.0f Hz\n", fw.romStatus().toRawUTF8(), p->getLatencySamples(), sr);

	std::vector<float> out;
	render(*p, sr, 1.5, 10.0, out);
	std::printf("after 1.5 s: booted %d engaged %d leds %02x\n", fw.booted(), fw.engaged(), fw.leds());
	out.clear();
	render(*p, sr, 2.5, 0.2, out);
	std::printf("tone at 0.2 s:\n"); report(out, sr, 0.0, 2.5);

	// state round trip into a second instance
	juce::MemoryBlock state; p->getStateInformation(state);
	std::unique_ptr<juce::AudioProcessor> q(createPluginFilter());
	q->setPlayConfigDetails(2, 2, sr, 256);
	q->setNonRealtime(true);
	q->prepareToPlay(sr, 256);
	q->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
	out.clear();
	render(*q, sr, 3.0, 1.6, out);
	auto& fq = dynamic_cast<Fw4Processor&>(*q);
	std::printf("restored instance: %s, engaged %d\n", fq.romStatus().toRawUTF8(), fq.engaged());
	report(out, sr, 1.5, 2.5);

	// footswitch A again: effect off → dry
	fq.footswitch(Fw4Processor::FsA, true); fq.footswitch(Fw4Processor::FsA, false);
	out.clear();
	render(*q, sr, 1.0, 0.5, out);
	std::printf("after pressing A again: engaged %d leds %02x\n", fq.engaged(), fq.leds());
	report(out, sr, 0.4, 1.0);

	// preset switches from the UI: the controls follow the settings each preset loads
	auto show = [&](const char* _what)
	{
		// deliver the messages posted so far (the processor's control update among them)
#if JUCE_LINUX
		while (juce::detail::dispatchNextMessageOnSystemQueue(true)) {}
#endif
		auto& st = fq.state();
		std::printf("%s: engaged %d leds %x model %d knobs", _what, fq.engaged(), fq.leds(), static_cast<int>(st.getRawParameterValue("model")->load()));
		for (auto* id : Fw4Processor::KnobIds)
			std::printf(" %2d", static_cast<int>(std::lround(st.getRawParameterValue(id)->load() * 63.0f)));
		std::printf("  plays");
		for (const int x : fq.playing()) std::printf(" %2d", x);
		std::printf("\n");
	};
	int followFails = 0;
	show("before");
	for (const int fs : {Fw4Processor::FsB, Fw4Processor::FsC, Fw4Processor::FsA})
	{
		fq.footswitch(fs, true); fq.footswitch(fs, false);
		out.clear();
		render(*q, sr, 1.0, 10.0, out);
		show(fs == Fw4Processor::FsA ? "after A" : fs == Fw4Processor::FsB ? "after B" : "after C");
	}
	// the controls followed the preset, yet the pedal's own did not move: A is not edited
	{
		out.clear();
		render(*q, sr, 2.5, 10.0, out);
		const bool ok = fq.presetOn() == Fw4Processor::FsA && !fq.presetEdited();
		std::printf("DL4 A after the controls followed it: on %d, edited %d: %s\n", fq.presetOn(), fq.presetEdited(), ok ? "ok" : "FAIL");
		followFails += !ok;
	}

	// an edited preset blinks its LED off every 2 s: the effect stays on through it
	int dark = 0, off = 0;
	{
		fq.state().getParameter(Fw4Processor::KnobIds[1])->setValueNotifyingHost(0.9f);	// edit A
		juce::AudioBuffer<float> buf(2, 256);
		juce::MidiBuffer midi;
		for (int pos = 0; pos < static_cast<int>(5 * sr); pos += 256)
		{
			buf.clear();
			q->processBlock(buf, midi);
			dark += (fq.leds() & 0x0e) == 0;
			off += !fq.engaged();
		}
	}
	std::printf("edited preset over 5 s: %d blocks with its LED dark (want some), %d blocks off (want 0)\n", dark, off);

	// a knob turned right after a preset switch is the user's own move, not settings the preset loaded: it stays
	// where it was put (off the firmware's 64 steps here) while the other controls follow the preset
	{
		auto deliver = [&]
		{
#if JUCE_LINUX
			while (juce::detail::dispatchNextMessageOnSystemQueue(true)) {}
#endif
		};
		fq.footswitch(Fw4Processor::FsB, true); fq.footswitch(Fw4Processor::FsB, false);
		out.clear();
		render(*q, sr, 0.3, 10.0, out);
		deliver();
		auto* mix = fq.state().getParameter(Fw4Processor::KnobIds[4]);
		const float put = 0.4321f;	// ADC 110: the firmware keeps 27
		mix->setValueNotifyingHost(put);
		out.clear();
		render(*q, sr, 1.0, 10.0, out);
		deliver();
		const int repeats = static_cast<int>(std::lround(fq.state().getRawParameterValue(Fw4Processor::KnobIds[1])->load() * 63.0f));
		const bool ok = std::abs(mix->getValue() - put) < 1.0e-6f && fq.playing()[5] == 27 && fq.presetOn() == Fw4Processor::FsB && repeats == fq.playing()[2];
		std::printf("Mix turned 0.3 s after pressing B: Mix %.4f (put %.4f), firmware %d, preset %d, Repeats %d (firmware %d): %s\n",
			mix->getValue(), put, fq.playing()[5], fq.presetOn(), repeats, fq.playing()[2], ok ? "ok" : "FAIL");
		followFails += !ok;
	}

	int bad = (off == 0 && dark > 0 ? 0 : 1) + followFails;

	// the tap LED at a short delay: the firmware moves it in 50 ms steps, and the changes the editor gets keep those
	// times even with host blocks of 43 ms (taking the LEDs at the end of each block would not). Shorter still, the
	// firmware leaves the LED lit
	{
		std::unique_ptr<juce::AudioProcessor> t(createPluginFilter());
		auto& ft = dynamic_cast<Fw4Processor&>(*t);
		const int bs = 2048;
		t->setPlayConfigDetails(2, 2, sr, bs);
		t->setNonRealtime(true);
		t->prepareToPlay(sr, bs);
		if (ft.selectUnit(dl4::Product::DL4))
		{
			juce::AudioBuffer<float> buf(2, bs);
			juce::MidiBuffer midi;
			auto runFor = [&](const double _seconds)
			{
				for (int pos = 0; pos < static_cast<int>(_seconds * sr); pos += bs) { buf.clear(); t->processBlock(buf, midi); }
			};
			runFor(1.5);
			if (!ft.engaged()) { ft.footswitch(Fw4Processor::FsA, true); ft.footswitch(Fw4Processor::FsA, false); runFor(1.0); }
			auto* model = ft.state().getParameter("model");
			model->setValueNotifyingHost(model->convertTo0to1(0.0f));	// a delay whose tap LED blinks at its time
			runFor(1.0);
			auto* time = ft.state().getParameter(Fw4Processor::KnobIds[0]);
			time->setValueNotifyingHost(0.5f);
			runFor(0.5);
			time->setValueNotifyingHost(0.15f);	// 150 ms echoes: 50 ms on, 100 off
			runFor(1.0);
			std::array<Fw4Processor::LedChange, 256> ch;
			while (ft.takeLedChanges(ch.data(), static_cast<int>(ch.size())) > 0) {}
			runFor(2.0);
			const int got = ft.takeLedChanges(ch.data(), static_cast<int>(ch.size()));
			int edges = 0, offGrid = 0;
			uint32_t prev = ch[0].leds;
			uint64_t last = 0;
			std::printf("tap LED at a short delay, %d-frame blocks (ms between changes):", bs);
			for (int i = 1; i < got; ++i)
			{
				if (((ch[static_cast<size_t>(i)].leds ^ prev) & 1) == 0) { prev = ch[static_cast<size_t>(i)].leds; continue; }
				prev = ch[static_cast<size_t>(i)].leds;
				const uint64_t f = ch[static_cast<size_t>(i)].frame;
				if (last != 0)
				{
					const double ms = static_cast<double>(f - last) * 1000.0 / Fw4Processor::MachineRate;
					std::printf(" %.0f", ms);
					offGrid += std::abs(ms - 50.0 * std::round(ms / 50.0)) > 6.0;
					++edges;
				}
				last = f;
			}
			const bool ok = edges >= 20 && offGrid == 0;
			std::printf("\n  %d changes, %d off the 50 ms steps: %s\n", edges, offGrid, ok ? "ok" : "FAIL");
			bad += !ok;
		}
	}

	// DL4 Loop Sampler: its echo sits in front of the looper and plays whatever the loop does, also with the loop
	// stopped or none recorded, when the switches' LEDs are dark. Those LEDs show the loop, not a preset
	{
		std::unique_ptr<juce::AudioProcessor> t(createPluginFilter());
		auto& ft = dynamic_cast<Fw4Processor&>(*t);
		t->setPlayConfigDetails(2, 2, sr, 256);
		t->setNonRealtime(true);
		t->prepareToPlay(sr, 256);
		if (ft.selectUnit(dl4::Product::DL4))
		{
			std::vector<float> x;
			auto runFor = [&](const double _seconds) { x.clear(); render(*t, sr, _seconds, 10.0, x); };
			auto press = [&](const int _switch) { ft.footswitch(_switch, true); runFor(0.1); ft.footswitch(_switch, false); runFor(0.4); };
			// level of the first echo of a 0.2 s tone, half a second after the tone
			auto echo = [&]
			{
				x.clear();
				render(*t, sr, 1.0, 0.1, x);
				double e = 0;
				const auto a = static_cast<size_t>(0.45 * sr), b = static_cast<size_t>(0.95 * sr);
				for (size_t i = a; i < b; ++i) e += x[i] * x[i];
				return std::sqrt(e / static_cast<double>(b - a));
			};
			auto check = [&](const char* _what, const double _level, const bool _dark)
			{
				const bool ok = _level > 0.005 && ft.engaged() && (!_dark || ((ft.leds() & 0x0e) == 0 && ft.presetOn() == 0));
				std::printf("DL4 Loop Sampler, %s: echo %.4f, on %d, leds %02x, preset %d: %s\n", _what, _level, ft.engaged(), ft.leds(), ft.presetOn(), ok ? "ok" : "FAIL");
				bad += !ok;
			};
			runFor(1.5);
			auto* model = ft.state().getParameter("model");
			model->setValueNotifyingHost(model->convertTo0to1(15.0f));
			for (int k = 0; k < Fw4Processor::NumKnobs; ++k)
				ft.state().getParameter(Fw4Processor::KnobIds[k])->setValueNotifyingHost(k == 2 ? 0.0f : 0.55f);
			runFor(1.0);
			check("no loop yet", echo(), true);
			press(Fw4Processor::FsA);	// record silence, so that only the echo can be heard afterwards
			runFor(1.0);
			press(Fw4Processor::FsB);	// end of the recording: it plays
			check("loop playing", echo(), false);
			press(Fw4Processor::FsB);
			check("loop stopped", echo(), true);
		}
	}

	// DL4 Digital Delay: Mix fully up is all echo, no dry signal (as the pedal's handbook says). And a signal on the
	// left only (one cable in Left/Mono) plays on both sides, while a stereo input keeps its sides apart
	{
		std::unique_ptr<juce::AudioProcessor> t(createPluginFilter());
		auto& ft = dynamic_cast<Fw4Processor&>(*t);
		const int bs = 256;
		t->setPlayConfigDetails(2, 2, sr, bs);
		t->setNonRealtime(true);
		t->prepareToPlay(sr, bs);
		if (ft.selectUnit(dl4::Product::DL4))
		{
			juce::AudioBuffer<float> buf(2, bs);
			juce::MidiBuffer midi;
			// a 0.2 s tone after 0.5 s of silence, gL and gR on each side; level of each output side while it plays
			auto burst = [&](const float _gL, const float _gR, double& _outL, double& _outR, const std::vector<float>* _addR = nullptr)
			{
				double eL = 0, eR = 0;
				int count = 0;
				const int lat = t->getLatencySamples();
				for (int pos = 0; pos < static_cast<int>(1.0 * sr); pos += bs)
				{
					for (int i = 0; i < bs; ++i)
					{
						const double s = (pos + i) / sr - 0.5;
						const float v = s >= 0 && s < 0.2 ? 0.3f * static_cast<float>(std::sin(2 * M_PI * 440 * s)) : 0.0f;
						buf.setSample(0, i, _gL * v);
						buf.setSample(1, i, _gR * v + (_addR ? (*_addR)[static_cast<size_t>(pos + i) % _addR->size()] : 0.0f));
					}
					t->processBlock(buf, midi);
					for (int i = 0; i < bs; ++i)
					{
						const double s = (pos + i - lat) / sr - 0.5;
						if (s >= 0.05 && s < 0.2) { eL += buf.getSample(0, i) * buf.getSample(0, i); eR += buf.getSample(1, i) * buf.getSample(1, i); ++count; }
					}
				}
				_outL = std::sqrt(eL / std::max(1, count));
				_outR = std::sqrt(eR / std::max(1, count));
			};
			auto runFor = [&](double _seconds)
			{
				for (int pos = 0; pos < static_cast<int>(_seconds * sr); pos += bs) { buf.clear(); t->processBlock(buf, midi); }
			};
			auto set = [&](const char* _id, float _v) { ft.state().getParameter(_id)->setValueNotifyingHost(_v); };
			runFor(1.5);
			if (!ft.engaged()) { ft.footswitch(Fw4Processor::FsA, true); ft.footswitch(Fw4Processor::FsA, false); runFor(1.0); }
			auto* model = ft.state().getParameter("model");
			model->setValueNotifyingHost(model->convertTo0to1(7.0f));	// Digital Delay
			runFor(1.0);
			set(Fw4Processor::KnobIds[0], 0.6f);	// echoes well after the tone
			set(Fw4Processor::KnobIds[4], 0.5f);
			runFor(0.5);
			double half = 0, full = 0, r = 0;
			burst(1.0f, 1.0f, half, r);
			set(Fw4Processor::KnobIds[4], 1.0f);
			runFor(0.5);
			burst(1.0f, 1.0f, full, r);
			const bool wet = half > 0.05 && full < 0.001;
			std::printf("DL4 Mix half / full, dry level while the tone plays: %.4f / %.6f: %s\n", half, full, wet ? "ok" : "FAIL");
			bad += !wet;

			set(Fw4Processor::KnobIds[4], 0.5f);
			runFor(0.5);
			double l = 0;
			burst(1.0f, 0.0f, l, r);
			const bool mono = l > 0.05 && std::abs(20 * std::log10(r / l)) < 0.5;
			std::printf("left input only: out L %.4f R %.4f: %s\n", l, r, mono ? "ok" : "FAIL");
			burst(1.0f, 0.5f, l, r);
			const bool stereo = l > 0.05 && std::abs(20 * std::log10(r / l) + 6.02) < 0.5;
			std::printf("stereo input, right at half: out L %.4f R %.4f: %s\n", l, r, stereo ? "ok" : "FAIL");
			bad += !mono + !stereo;

			// an unused input with some noise on it is still an empty side; a quiet right side that does play is not
			std::vector<float> noise(static_cast<size_t>(2.0 * sr));
			juce::Random rnd(1);
			for (auto& x : noise) x = 3.0e-5f * (2.0f * rnd.nextFloat() - 1.0f);		// about -90 dBFS
			burst(1.0f, 0.0f, l, r, &noise);
			const bool noisy = l > 0.05 && std::abs(20 * std::log10(r / l)) < 0.5;
			std::printf("left input, right only noise: out L %.4f R %.4f: %s\n", l, r, noisy ? "ok" : "FAIL");
			burst(1.0f, 0.01f, l, r);
			const bool quiet = l > 0.05 && std::abs(20 * std::log10(r / l) + 40.0) < 1.0;
			std::printf("stereo input, right 40 dB down: out L %.4f R %.4f: %s\n", l, r, quiet ? "ok" : "FAIL");
			bad += !noisy + !quiet;

			// Input Stereo: the left alone stays on the left
			auto* input = ft.state().getParameter(Fw4Processor::InputId);
			input->setValueNotifyingHost(input->convertTo0to1(static_cast<float>(Fw4Processor::InputStereo)));
			burst(1.0f, 0.0f, l, r);
			const bool apart = l > 0.05 && r < 0.001;
			std::printf("Input Stereo, left input only: out L %.4f R %.4f: %s\n", l, r, apart ? "ok" : "FAIL");
			bad += !apart;
		}
	}

	const auto units = Fw4Processor::installedUnits();

	// Most of the time the DSP waits, and the machine counts those turns instead of running them
	// (Machine::setSkipWaits). What a unit plays has to be the same to the bit as with every turn run: through its
	// start, a preset switch, moved knobs, a change of model and another preset
	for (int u = 0; u < RomLibrary::NumUnits; ++u)
	{
		dl4::Image image;
		if (!(units >> u & 1) || !RomLibrary::load(static_cast<dl4::Product>(u), image))
			continue;
		const size_t chunk = 64, chunks = static_cast<size_t>(4.5 * dl4::Machine::SampleRate) / chunk;
		std::vector<float> played[2];
		double took[2]{};
		for (int skip = 0; skip < 2; ++skip)
		{
			dl4::Machine m(image);
			m.setSkipWaits(skip != 0);
			m.setModel(3);
			std::vector<float> in(2 * chunk), out(2 * chunk);
			double phase = 0;
			const auto t0 = std::chrono::steady_clock::now();
			for (size_t c = 0; c < chunks; ++c)
			{
				auto at = [&](const double _seconds) { return c == static_cast<size_t>(_seconds * dl4::Machine::SampleRate) / chunk; };
				if (at(1.5)) m.setFootswitchState(1);
				if (at(1.65)) m.setFootswitchState(0);
				if (at(2.2)) m.setAdc(0, 200);
				if (at(2.4)) m.setAdc(2, 40);
				if (at(2.8)) m.setModel(11);
				if (at(3.6)) m.setFootswitchState(2);
				if (at(3.75)) m.setFootswitchState(0);
				for (size_t i = 0; i < chunk; ++i)
				{
					in[2 * i] = in[2 * i + 1] = 0.2f * static_cast<float>(std::sin(phase));
					phase += 2 * M_PI * 220 / dl4::Machine::SampleRate;
				}
				m.process(in.data(), out.data(), chunk);
				played[skip].insert(played[skip].end(), out.begin(), out.end());
			}
			took[skip] = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		}
		bool sound = false;
		for (const float v : played[0]) sound = sound || std::abs(v) > 0.01f;
		const bool ok = sound && played[0] == played[1];
		std::printf("%s: 4.5 s played with the DSP's waits run in %.2f s, counted in %.2f s (%.1f times as fast), the same to the bit: %s\n",
			image.name.c_str(), took[0], took[1], took[0] / took[1], ok ? "ok" : "FAIL");
		bad += !ok;
	}

	// The latency the host is told is what the plugin adds around the pedal (the two rate conversions): with the
	// effect off the input comes out exactly that late. The pedal's DSP takes some milliseconds more to pass its
	// input, by an amount that changes with the model and from one load to the next (3 to 9 ms seen), so that part
	// is shown here and not counted
	{
		std::unique_ptr<juce::AudioProcessor> t(createPluginFilter());
		auto& ft = dynamic_cast<Fw4Processor&>(*t);
		const int bs = 256;
		t->setPlayConfigDetails(2, 2, sr, bs);
		t->setNonRealtime(true);
		t->prepareToPlay(sr, bs);
		if (ft.selectUnit(dl4::Product::DL4))
		{
			juce::AudioBuffer<float> buf(2, bs);
			juce::MidiBuffer midi;
			// a click, and where its peak comes out (between samples: a parabola through the three around it)
			auto click = [&]
			{
				std::vector<float> y;
				const int at = 3 * bs + 17;
				for (int pos = 0; pos < 16 * bs; pos += bs)
				{
					buf.clear();
					if (at >= pos && at < pos + bs) { buf.setSample(0, at - pos, 0.5f); buf.setSample(1, at - pos, 0.5f); }
					t->processBlock(buf, midi);
					for (int i = 0; i < bs; ++i) y.push_back(buf.getSample(0, i));
				}
				size_t peak = 1;
				for (size_t i = 1; i + 1 < y.size(); ++i) if (std::abs(y[i]) > std::abs(y[peak])) peak = i;
				const double a = std::abs(y[peak - 1]), b = std::abs(y[peak]), c = std::abs(y[peak + 1]);
				return static_cast<double>(peak) + 0.5 * (a - c) / (a - 2 * b + c) - at;
			};
			auto runFor = [&](const double _seconds)
			{
				for (int pos = 0; pos < static_cast<int>(_seconds * sr); pos += bs) { buf.clear(); t->processBlock(buf, midi); }
			};
			auto press = [&](const int _switch) { ft.footswitch(_switch, true); ft.footswitch(_switch, false); runFor(1.0); };
			const int told = t->getLatencySamples();
			runFor(1.5);
			// the unit starts as the tests before left it: the switch of the preset that is lit switches the effect off
			if (ft.engaged()) press(ft.presetOn() ? ft.presetOn() : Fw4Processor::FsA);
			const double offLate = ft.engaged() ? -1.0 : click();
			press(Fw4Processor::FsA);
			auto* model = ft.state().getParameter("model");
			model->setValueNotifyingHost(model->convertTo0to1(7.0f));	// Digital Delay
			ft.state().getParameter(Fw4Processor::KnobIds[4])->setValueNotifyingHost(0.0f);
			runFor(1.0);
			const double onLate = ft.engaged() ? click() : -1.0;
			const bool ok = std::abs(offLate - told) < 0.01 && onLate >= told;
			std::printf("latency: host told %d samples; a click comes out %.2f late with the effect off: %s (through the DL4 at Mix 0: %.2f, %.1f ms of them the pedal's own)\n",
				told, offLate, ok ? "ok" : "FAIL", onLate, (onLate - told) * 1000.0 / sr);
			bad += !ok;
		}
	}

	// A model load is covered by the unit's input (the DSP's output drops out for a moment while it loads), from
	// the selector's move to 140 ms after it, whatever the host's block size: here blocks of 85 ms
	if (units >> static_cast<int>(dl4::Product::MM4) & 1)
	{
		std::unique_ptr<juce::AudioProcessor> t(createPluginFilter());
		auto& ft = dynamic_cast<Fw4Processor&>(*t);
		const int bs = 4096;
		t->setPlayConfigDetails(2, 2, sr, bs);
		t->setNonRealtime(true);
		t->prepareToPlay(sr, bs);
		if (ft.selectUnit(dl4::Product::MM4))
		{
			juce::AudioBuffer<float> buf(2, bs);
			juce::MidiBuffer midi;
			std::vector<float> in, wet;
			double phase = 0;
			auto runFor = [&](const double _seconds)
			{
				for (int pos = 0; pos < static_cast<int>(_seconds * sr); pos += bs)
				{
					for (int i = 0; i < bs; ++i)
					{
						const auto v = 0.2f * static_cast<float>(std::sin(phase));
						phase += 2 * M_PI * 220 / sr;
						buf.setSample(0, i, v); buf.setSample(1, i, v);
						in.push_back(v);
					}
					t->processBlock(buf, midi);
					for (int i = 0; i < bs; ++i) wet.push_back(buf.getSample(0, i));
				}
			};
			runFor(1.5);
			if (!ft.engaged()) { ft.footswitch(Fw4Processor::FsA, true); ft.footswitch(Fw4Processor::FsA, false); runFor(1.0); }
			auto* model = ft.state().getParameter("model");
			model->setValueNotifyingHost(model->convertTo0to1(14.0f));	// Ring Modulator: nothing like its input
			ft.state().getParameter(Fw4Processor::KnobIds[4])->setValueNotifyingHost(1.0f);
			runFor(1.0);
			const size_t moved = in.size() + static_cast<size_t>(t->getLatencySamples());	// where the move shows in the output
			model->setValueNotifyingHost(model->convertTo0to1(13.0f));
			runFor(0.6);
			// samples that are not the input, as late as the host was told
			auto notDry = [&](const double _from, const double _to)
			{
				int n = 0;
				const auto late = static_cast<size_t>(t->getLatencySamples());
				for (auto i = moved + static_cast<size_t>(_from * sr); i < moved + static_cast<size_t>(_to * sr) && i < wet.size(); ++i)
					n += std::abs(wet[i] - in[i - late]) > 0.01f;
				return n;
			};
			const int during = notDry(0.01, 0.13), before = notDry(-0.2, -0.01), after = notDry(0.2, 0.5);
			const bool ok = during == 0 && before > 0 && after > 0;
			std::printf("MM4 model load, %d-frame blocks: %d samples off the input in the 120 ms it is covered (want 0), %d before and %d after (want some): %s\n",
				bs, during, before, after, ok ? "ok" : "FAIL");
			bad += !ok;
		}
	}

	// changing the unit as a host does it: blocks at the pace of real time, a steady tone going in. The unit that
	// plays goes on until the next one has started, then the two crossfade: never the dry tone, never a step
	q->setNonRealtime(false);
	float lastStep = 0.0f;	// largest step of the unit that plays, from the last change on
	for (const auto next : {dl4::Product::MM4, dl4::Product::FM4, dl4::Product::DL4})
	{
		if (!(units >> static_cast<int>(next) & 1))
			continue;
		const int bs = 256;
		juce::AudioBuffer<float> buf(2, bs);
		juce::MidiBuffer midi;
		std::vector<float> in, wet;
		double phase = 0;
		int blocksDry = 0, blocksStarting = 0, blocksBypassed = 0, switchedAt = -1;
		const int before = static_cast<int>(0.3 * sr) / bs, total = static_cast<int>(2.0 * sr) / bs;
		auto t = std::chrono::steady_clock::now();
		const auto t0 = t;
		double startedAfter = 0;
		for (int b = 0; b < total; ++b)
		{
			if (b == before && !fq.selectUnit(next)) return 1;
			for (int i = 0; i < bs; ++i)
			{
				const auto v = 0.2f * static_cast<float>(std::sin(phase));
				phase += 2 * M_PI * 220 / sr;
				buf.setSample(0, i, v); buf.setSample(1, i, v);
				in.push_back(v);
			}
			q->processBlock(buf, midi);
			for (int i = 0; i < bs; ++i) wet.push_back(buf.getSample(0, i));
			if (b >= before)
			{
				// what the status line says
				if (!fq.booted()) ++blocksStarting;
				else if (!fq.engaged()) ++blocksBypassed;
				else if (switchedAt < 0) { switchedAt = b; startedAfter = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() - before * bs / sr; }
				// the dry input comes out late by the reported latency
				double d = 0;
				const auto late = static_cast<size_t>(q->getLatencySamples());
				for (int i = 0; i < bs; ++i) d += std::abs(buf.getSample(0, i) - in[in.size() - bs + static_cast<size_t>(i) - late]);
				blocksDry += d < 1.0e-6;
			}
			t += std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(bs / sr));
			std::this_thread::sleep_until(t);
		}
		// largest step between two samples: through the crossfade, against the new unit playing on its own after it
		auto step = [&](double _from, double _to)
		{
			float m = 0;
			const auto a = static_cast<size_t>(std::max(0.0, switchedAt * bs + _from * sr)), e = std::min(wet.size(), static_cast<size_t>(std::max(0.0, switchedAt * bs + _to * sr)));
			for (size_t i = std::max<size_t>(a, 1); i < e; ++i) m = std::max(m, std::abs(wet[i] - wet[i - 1]));
			return m;
		};
		// the unit before plays on its own up to the change, and since the last change: a sound of its own (a sweeping
		// filter) can have steps as large as any in the crossfade
		const float stepFade = step(-0.02, 0.1), stepAfter = step(0.2, 1.0), stepOld = std::max(lastStep, step(-0.3, -0.02));
		std::printf("to %s: on after %.2f s (%d blocks starting, %d bypassed, %d dry; want 0 bypassed, 0 dry), largest step %.4f in the crossfade, %.4f after it, %.4f before\n",
			fq.romStatus().toRawUTF8(), startedAfter, blocksStarting, blocksBypassed, blocksDry, stepFade, stepAfter, stepOld);
		std::printf("  level around the change (20 ms steps):");
		for (int w = -5; w < 15 && switchedAt >= 0; ++w)
		{
			double e = 0; const auto a = static_cast<size_t>(switchedAt * bs + w * 0.02 * sr), n = static_cast<size_t>(0.02 * sr);
			for (size_t i = a; i < a + n && i < wet.size(); ++i) e += wet[i] * wet[i];
			std::printf(" %.3f", std::sqrt(e / n));
		}
		std::printf("\n");
		bad += blocksBypassed != 0 || blocksDry != 0 || switchedAt < 0 || stepFade > 2.0f * std::max(stepAfter, stepOld) + 0.002f;
		lastStep = step(0.1, 2.0);
	}

	// DL4 tap tempo: from the second tap the firmware sets the delay time, and the Delay Time knob follows it
	q->setNonRealtime(true);
	if ((units & 1) && fq.selectUnit(dl4::Product::DL4))
	{
		auto run = [&](const double _seconds) { out.clear(); render(*q, sr, _seconds, 10.0, out); };
		auto delayKnob = [&]
		{
#if JUCE_LINUX
			while (juce::detail::dispatchNextMessageOnSystemQueue(true)) {}
#endif
			return static_cast<int>(std::lround(fq.state().getRawParameterValue(Fw4Processor::KnobIds[0])->load() * 63.0f));
		};
		run(2.0);
		if (!fq.engaged()) { fq.footswitch(Fw4Processor::FsA, true); fq.footswitch(Fw4Processor::FsA, false); run(1.0); }
		auto* model = fq.state().getParameter("model");
		model->setValueNotifyingHost(model->convertTo0to1(0.0f));	// a delay model
		fq.state().getParameter(Fw4Processor::KnobIds[0])->setValueNotifyingHost(5.0f / 63.0f);
		run(0.5);
		const int before = delayKnob();
		for (int i = 0; i < 3; ++i)
		{
			fq.footswitch(Fw4Processor::FsTap, true);
			run(0.08);
			fq.footswitch(Fw4Processor::FsTap, false);
			run(0.42);
		}
		run(1.0);
		const int after = delayKnob();
		run(1.0);
		const int plays = fq.playing()[1];
		const bool ok = before == 5 && after != 5 && after == plays && delayKnob() == after;
		std::printf("DL4 tap tempo, 500 ms: Delay Time knob %d -> %d, firmware %d  %s\n", before, after, plays, ok ? "ok" : "FAIL");
		bad += !ok;
	}

	// MM4 and FM4 against their manuals: four memories, a switch gets the sound stored there (the lit one switches
	// the effect off and on), holding one for 3 seconds stores the sound that plays. After every step the panel has
	// to show what the firmware plays
	q->setNonRealtime(true);
	std::array<int, Fw4Processor::NumKnobs + 1> storedInD{};	// on the MM4
	for (const auto unit : {dl4::Product::MM4, dl4::Product::FM4})
	{
		if (!(units >> static_cast<int>(unit) & 1) || !fq.selectUnit(unit))
			continue;
		out.clear();
		render(*q, sr, 2.0, 10.0, out);
		using Panel = std::array<int, Fw4Processor::NumKnobs + 1>;
		auto run = [&](const double _seconds) { out.clear(); render(*q, sr, _seconds, 10.0, out); };
		auto panel = [&]
		{
			// deliver the processor's control update, then let the pedal see the panel
#if JUCE_LINUX
			while (juce::detail::dispatchNextMessageOnSystemQueue(true)) {}
#endif
			run(0.3);
			Panel v{};
			v[0] = static_cast<int>(fq.state().getRawParameterValue("model")->load());
			for (size_t k = 0; k < Fw4Processor::NumKnobs; ++k)
				v[k + 1] = static_cast<int>(std::lround(fq.state().getRawParameterValue(Fw4Processor::KnobIds[k])->load() * 63.0f));
			return v;
		};
		auto hold = [&](const int _fs, const double _seconds)
		{
			fq.footswitch(_fs, true);
			if (_seconds > 0) run(_seconds);
			fq.footswitch(_fs, false);
			run(1.0);
			return panel();
		};
		int fails = 0;
		auto check = [&](const char* _what, const bool _ok, const Panel& _panel)
		{
			const auto snd = fq.playing();
			const bool ok = _ok && snd == _panel;
			std::printf("  %-52s %s  panel", _what, ok ? "ok  " : "FAIL");
			for (const int x : _panel) std::printf(" %2d", x);
			std::printf("  plays");
			for (const int x : snd) std::printf(" %2d", x);
			std::printf("  leds %x on %d\n", fq.leds() & 15, fq.engaged());
			fails += !ok;
		};
		auto setKnob = [&](const float _v) { fq.state().getParameter(Fw4Processor::KnobIds[1])->setValueNotifyingHost(_v); run(0.5); };
		std::printf("%s, switches and memories:\n", fq.romStatus().toRawUTF8());

		auto onA = hold(Fw4Processor::FsA, 0);
		if (!fq.engaged()) onA = hold(Fw4Processor::FsA, 0);
		check("A gets its sound", fq.engaged() && (fq.leds() & 15) == 8, onA);
		// a preset just selected is not edited: its LED stays lit, with no dark moment every 2 s
		for (const int fs : {Fw4Processor::FsB, Fw4Processor::FsA})
		{
			const auto v = hold(fs, 0);
			int dark = 0;
			for (int i = 0; i < 30; ++i) { run(0.1); dark += (fq.leds() & 15) == 0; }
			check(fs == Fw4Processor::FsB ? "B selected: lit, not edited" : "A selected: lit, not edited",
				dark == 0 && fq.presetOn() == fs && !fq.presetEdited(), v);
		}
		const auto onD = hold(Fw4Processor::FsD, 0);
		check("D (fourth switch) gets its sound", fq.engaged() && (fq.leds() & 15) == 1 && onD != onA, onD);
		auto v = hold(Fw4Processor::FsD, 0);
		check("D again switches the effect off", !fq.engaged() && v == onD, v);
		v = hold(Fw4Processor::FsD, 0);
		check("D once more switches it on", fq.engaged() && v == onD, v);
		setKnob(0.25f);
		v = hold(Fw4Processor::FsA, 1.0);
		check("edited sound, A held 1 s: A loads on release", v == onA, v);
		setKnob(0.75f);
		const auto edited = panel();
		run(2.5);
		check("knob moved: A edited", edited != onA && fq.presetOn() == Fw4Processor::FsA && fq.presetEdited(), edited);
		v = hold(Fw4Processor::FsD, 3.5);
		check("D held 3.5 s: the sound stays, D lit", v == edited && (fq.leds() & 15) == 1, v);
		v = hold(Fw4Processor::FsA, 0);
		check("A still has its own sound", v == onA, v);
		v = hold(Fw4Processor::FsD, 0);
		check("D recalls the stored sound", v == edited && v != onD, v);
		if (unit == dl4::Product::MM4)
			storedInD = edited;

		// the panel's selector on a model of its own, then a preset with another model, then that model again
		const int own = (onA[0] + 5) % 15;
		auto* model = fq.state().getParameter("model");
		model->setValueNotifyingHost(model->convertTo0to1(static_cast<float>(own)));
		run(0.5);
		const bool turned = fq.playing()[0] == own;
		v = hold(Fw4Processor::FsA, 0);
		check("selector turned, then A", turned && v == onA, v);
		model->setValueNotifyingHost(model->convertTo0to1(static_cast<float>(own)));
		run(0.5);
		const bool back = fq.playing()[0] == own;
		std::printf("  %-52s %s\n", "selector back on the model it stood on", back ? "ok" : "FAIL");
		fails += !back;

		// the pedal's factory reset (on the FM4: the MM4 keeps its D for the memory tests below). It starts again with
		// the effect off and the panel as it was, and D, where an edited sound was stored, has its factory sound again
		if (unit == dl4::Product::FM4)
		{
			const auto kept = panel();
			const bool started = fq.restoreFactoryPresets() && fq.waitForUnit(10000);
			run(2.0);
			const auto after = panel();
			const bool off = !fq.engaged() && fq.presetOn() == 0;
			v = hold(Fw4Processor::FsD, 0);
			check("factory presets: off, panel kept, D as it came", started && off && after == kept && v == onD, v);
		}
		bad += fails;
	}

	// Every unit keeps a panel and a preset of its own: through a change of unit, in the state, and in the settings
	// file for an instance that gets no state
	if ((units & 3) == 3)
	{
		using Panel = std::array<int, Fw4Processor::NumKnobs + 1>;
		int fails = 0;
		auto run = [&](Fw4Processor& _f, const double _seconds) { out.clear(); render(_f, sr, _seconds, 10.0, out); };
		auto panel = [&](Fw4Processor& _f)
		{
#if JUCE_LINUX
			while (juce::detail::dispatchNextMessageOnSystemQueue(true)) {}
#endif
			Panel v{};
			v[0] = static_cast<int>(_f.state().getRawParameterValue("model")->load());
			for (size_t k = 0; k < Fw4Processor::NumKnobs; ++k)
				v[k + 1] = static_cast<int>(std::lround(_f.state().getRawParameterValue(Fw4Processor::KnobIds[k])->load() * 63.0f));
			return v;
		};
		auto set = [&](Fw4Processor& _f, const Panel& _v)
		{
			auto* model = _f.state().getParameter("model");
			model->setValueNotifyingHost(model->convertTo0to1(static_cast<float>(_v[0])));
			run(_f, 0.3);	// the MM4 and FM4 load the model's own settings: the knobs after that
			for (size_t k = 0; k < Fw4Processor::NumKnobs; ++k)
				_f.state().getParameter(Fw4Processor::KnobIds[k])->setValueNotifyingHost(static_cast<float>(_v[k + 1]) / 63.0f);
			run(_f, 0.5);
		};
		auto unit = [&](Fw4Processor& _f, const dl4::Product _p) { _f.selectUnit(_p); run(_f, 0.5); return panel(_f); };
		auto check = [&](Fw4Processor& _f, const char* _what, const Panel& _want, const int _leds)
		{
			const auto pan = panel(_f);
			const auto snd = _f.playing();
			// an edited preset blinks its LED: wait for it to come on again
			// the DL4's tap LED blinks with the delay time: only its preset LEDs count
			const int mask = _f.product() == dl4::Product::DL4 ? 14 : 15;
			for (int i = 0; i < 10 && _f.engaged() && (_f.leds() & mask) == 0; ++i) run(_f, 0.1);
			const bool ok = pan == _want && snd == _want && (_f.leds() & mask) == _leds && _f.engaged() == (_leds != 0);
			std::printf("  %-52s %s  panel", _what, ok ? "ok  " : "FAIL");
			for (const int x : pan) std::printf(" %2d", x);
			std::printf("  plays");
			for (const int x : snd) std::printf(" %2d", x);
			std::printf("  leds %x on %d\n", _f.leds() & 15, _f.engaged());
			fails += !ok;
		};
		auto press = [&](Fw4Processor& _f, const int _fs) { _f.footswitch(_fs, true); _f.footswitch(_fs, false); run(_f, 1.0); panel(_f); run(_f, 0.3); };
		std::printf("a panel and a preset for every unit:\n");

		// DL4: preset B, then an edit. MM4: preset C, then an edit
		const Panel onDl4{3, 10, 20, 30, 40, 50}, onMm4{12, 60, 50, 40, 30, 20};
		unit(fq, dl4::Product::DL4);
		press(fq, Fw4Processor::FsB);
		if (!fq.engaged()) press(fq, Fw4Processor::FsB);
		set(fq, onDl4);
		check(fq, "DL4 on B, edited", onDl4, 4);
		unit(fq, dl4::Product::MM4);
		press(fq, Fw4Processor::FsC);
		if (!fq.engaged()) press(fq, Fw4Processor::FsC);
		set(fq, onMm4);
		check(fq, "MM4 on C, edited", onMm4, 2);
#if JUCE_LINUX
		{
			// while the plugin runs, changes reach the settings file within a few seconds
			const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(6);
			while (std::chrono::steady_clock::now() < until)
			{
				while (juce::detail::dispatchNextMessageOnSystemQueue(true)) {}
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
			}
			const auto text = settingsFile.loadFileAsString();
			const bool written = text.contains("panel_mm4\" val=\"12 ") && text.contains("preset_mm4\" val=\"3\"") && text.contains("eeprom_dl4");
			std::printf("  %-52s %s\n", "the settings file has it after 6 s", written ? "ok" : "FAIL");
			fails += !written;
		}
#endif
		unit(fq, dl4::Product::DL4);
		check(fq, "back to the DL4: as it was left", onDl4, 4);
		unit(fq, dl4::Product::MM4);
		check(fq, "back to the MM4: as it was left", onMm4, 2);

		// the state into another instance, which has what the settings file had when it started
		juce::MemoryBlock both; q->getStateInformation(both);
		{
			std::unique_ptr<juce::AudioProcessor> r(createPluginFilter());
			auto& fr = dynamic_cast<Fw4Processor&>(*r);
			r->setPlayConfigDetails(2, 2, sr, 256);
			r->setNonRealtime(true);
			r->prepareToPlay(sr, 256);
			r->setStateInformation(both.getData(), static_cast<int>(both.getSize()));
			run(fr, 0.5);
			check(fr, "state restored: the MM4 runs, as it was left", onMm4, 2);
			unit(fr, dl4::Product::DL4);
			check(fr, "state restored: the DL4 as it was left", onDl4, 4);
			unit(fr, dl4::Product::MM4);
			check(fr, "state restored: and the MM4 again", onMm4, 2);
		}

		// no state at all: an instance made after this one is gone starts from the settings file
		p.reset();
		const Panel offMm4{5, 33, 33, 33, 33, 33};
		for (int i = 0; i < 3 && fq.engaged(); ++i) press(fq, Fw4Processor::FsC);	// the effect off
		set(fq, offMm4);
		q.reset();
		{
			std::unique_ptr<juce::AudioProcessor> r(createPluginFilter());
			auto& fr = dynamic_cast<Fw4Processor&>(*r);
			r->setPlayConfigDetails(2, 2, sr, 256);
			r->setNonRealtime(true);
			r->prepareToPlay(sr, 256);
			run(fr, 0.5);
			const bool mm4 = fr.product() == dl4::Product::MM4;
			std::printf("  %-52s %s\n", "new instance: the unit used last", mm4 ? "ok" : "FAIL");
			fails += !mm4;
			const auto pan = panel(fr);
			const bool off = pan == offMm4 && !fr.engaged();
			std::printf("  %-52s %s\n", "new instance: the MM4 off, its panel as it was left", off ? "ok" : "FAIL");
			fails += !off;
			unit(fr, dl4::Product::DL4);
			check(fr, "new instance: the DL4 as it was left", onDl4, 4);
			unit(fr, dl4::Product::MM4);
			press(fr, Fw4Processor::FsD);
			check(fr, "new instance: the MM4 has the sound stored in D", storedInD, 1);
		}
		bad += fails;
	}
	// The expression pedal and MIDI in, on the DL4's Digital Delay with echoes well after a short tone: how much of the
	// tone comes through while it plays is the Mix that plays (all of it up to Mix 32, less from there, none at 63)
	if (units & 1)
	{
		std::unique_ptr<juce::AudioProcessor> t(createPluginFilter());
		auto& ft = dynamic_cast<Fw4Processor&>(*t);
		const int bs = 256;
		t->setPlayConfigDetails(2, 2, sr, bs);
		t->setNonRealtime(true);
		t->prepareToPlay(sr, bs);
		juce::MidiBuffer pending;
		auto runOn = [&](juce::AudioProcessor& _p, const double _seconds)
		{
			juce::AudioBuffer<float> buf(2, bs);
			for (int pos = 0; pos < static_cast<int>(_seconds * sr); pos += bs)
			{
				buf.clear();
				_p.processBlock(buf, pending);
				pending.clear();
			}
#if JUCE_LINUX
			while (juce::detail::dispatchNextMessageOnSystemQueue(true)) {}
#endif
		};
		auto runFor = [&](const double _seconds) { runOn(*t, _seconds); };
		auto cc = [&](const int _number, const int _value) { pending.addEvent(juce::MidiMessage::controllerEvent(1, _number, _value), 0); };
		auto level = [&](juce::AudioProcessor& _p)
		{
			juce::AudioBuffer<float> buf(2, bs);
			double e = 0;
			int count = 0;
			const int lat = _p.getLatencySamples();
			for (int pos = 0; pos < static_cast<int>(0.8 * sr); pos += bs)
			{
				for (int i = 0; i < bs; ++i)
				{
					const double s = (pos + i) / sr - 0.3;
					const float v = s >= 0 && s < 0.2 ? 0.3f * static_cast<float>(std::sin(2 * M_PI * 440 * s)) : 0.0f;
					buf.setSample(0, i, v); buf.setSample(1, i, v);
				}
				_p.processBlock(buf, pending);
				pending.clear();
				for (int i = 0; i < bs; ++i)
					if (const double s = (pos + i - lat) / sr - 0.3; s >= 0.05 && s < 0.2) { e += buf.getSample(0, i) * buf.getSample(0, i); ++count; }
			}
			return std::sqrt(e / std::max(1, count));
		};
		auto set = [&](const char* _id, const float _v) { ft.state().getParameter(_id)->setValueNotifyingHost(_v); };
		auto mix = [](const std::array<int, Fw4Processor::NumKnobs + 1>& _s) { return _s[5]; };
		auto report = [&](const char* _what, const bool _ok, const juce::String& _detail)
		{
			std::printf("  %-58s %s  %s\n", _what, _ok ? "ok  " : "FAIL", _detail.toRawUTF8());
			bad += !_ok;
		};
		std::printf("expression pedal and MIDI in (DL4):\n");
		if (ft.selectUnit(dl4::Product::DL4))
		{
			runFor(1.5);
			if (ft.presetOn() != Fw4Processor::FsA) { ft.footswitch(Fw4Processor::FsA, true); ft.footswitch(Fw4Processor::FsA, false); runFor(1.0); }
			auto* model = ft.state().getParameter("model");
			model->setValueNotifyingHost(model->convertTo0to1(7.0f));	// Digital Delay
			runFor(1.0);
			set(Fw4Processor::KnobIds[0], 0.6f);
			set(Fw4Processor::KnobIds[1], 0.0f);	// one echo, gone before the next tone
			set(Fw4Processor::KnobIds[4], 0.5f);
			runFor(0.5);
			report("no pedal: Mix 32 is heel and toe alike", mix(ft.playing()) == 32 && mix(ft.playingToe()) == 32,
				"heel " + juce::String(mix(ft.playing())) + ", toe " + juce::String(mix(ft.playingToe())));
			const double noPedal = level(*t);

			// CC 11 plugs the pedal in; at toe the knobs set the toe-down settings
			cc(11, 0);
			runFor(0.5);
			const bool plugged = ft.state().getRawParameterValue(Fw4Processor::PedalId)->load() > 0.5f;
			cc(11, 127);
			runFor(0.3);
			set(Fw4Processor::KnobIds[4], 1.0f);
			runFor(0.5);
			report("CC 11 plugs the pedal in; at toe, Mix sets the toe only", plugged && mix(ft.playing()) == 32 && mix(ft.playingToe()) == 63,
				"heel " + juce::String(mix(ft.playing())) + ", toe " + juce::String(mix(ft.playingToe())));
			cc(11, 0);
			runFor(0.3);
			const double heel = level(*t);
			cc(11, 100);	// three quarters: Mix about 56
			runFor(0.3);
			const double half = level(*t);
			cc(11, 127);
			runFor(0.3);
			const double toe = level(*t);
			report("dry level at heel, three quarters, toe", heel > 0.05 && std::abs(heel - noPedal) < 0.01 && toe < 0.005 && half > toe + 0.01 && half < heel - 0.01,
				juce::String(heel, 4) + " / " + juce::String(half, 4) + " / " + juce::String(toe, 4) + " (no pedal " + juce::String(noPedal, 4) + ")");
			report("moving the pedal edits nothing", ft.presetOn() == Fw4Processor::FsA && mix(ft.playing()) == 32, "preset " + juce::String(ft.presetOn()));

			// switch 1 held through CC 80 for 3.5 s stores the sound, toe-down settings included
			cc(80, 127);
			runFor(3.5);
			cc(80, 0);
			runFor(1.0);
			const bool stored = ft.presetOn() == Fw4Processor::FsA;	// its LED flashes for a moment: not edited after that
			cc(81, 127);
			runFor(0.15);
			cc(81, 0);
			runFor(1.0);
			const bool onB = ft.presetOn() == Fw4Processor::FsB;
			pending.addEvent(juce::MidiMessage::programChange(1, 0), 0);	// a program change presses A
			runFor(1.0);
			report("CC 80 held 3.5 s stores A; CC 81 loads B; PC 0 loads A", stored && onB && ft.presetOn() == Fw4Processor::FsA && mix(ft.playingToe()) == 63,
				"stored " + juce::String(stored ? 1 : 0) + ", B " + juce::String(onB ? 1 : 0) + ", then preset " + juce::String(ft.presetOn()) + " toe Mix " + juce::String(mix(ft.playingToe())));

			// a project saved with the pedal at toe starts there
			{
				juce::MemoryBlock state;
				t->getStateInformation(state);
				std::unique_ptr<juce::AudioProcessor> r(createPluginFilter());
				auto& fr = dynamic_cast<Fw4Processor&>(*r);
				r->setPlayConfigDetails(2, 2, sr, bs);
				r->setNonRealtime(true);
				r->prepareToPlay(sr, bs);
				r->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
				runOn(*r, 2.5);
				const double l = level(*r);
				report("restored with the pedal at toe: plays the toe-down Mix", l < 0.005 && fr.presetOn() == Fw4Processor::FsA && mix(fr.playingToe()) == 63,
					"level " + juce::String(l, 4) + ", preset " + juce::String(fr.presetOn()) + ", Mix heel " + juce::String(mix(fr.playing())) + " toe " + juce::String(mix(fr.playingToe())) + ", pedal "
					+ juce::String(fr.state().getRawParameterValue(Fw4Processor::PedalId)->load()) + " at " + juce::String(fr.state().getRawParameterValue(Fw4Processor::ExpressionId)->load()));
			}

			// unplugged: the heel-down settings play, and become the toe-down ones
			set(Fw4Processor::PedalId, 0.0f);
			runFor(0.5);
			const double out = level(*t);
			report("unplugged: heel plays, and is the toe now", std::abs(out - heel) < 0.005 && ft.playing() == ft.playingToe(),
				"level " + juce::String(out, 4) + ", toe Mix " + juce::String(mix(ft.playingToe())));

			// a latching switch: every message is one press
			auto b = Fw4Processor::midiMap().get(MidiMap::Switch1);
			b.latching = true;
			Fw4Processor::setMidiBinding(MidiMap::Switch1, b);
			cc(80, 127);
			runFor(1.0);
			const bool off = !ft.engaged();
			cc(80, 0);
			runFor(1.0);
			report("latching CC 80: 127 switches A off, 0 on again", off && ft.engaged() && ft.presetOn() == Fw4Processor::FsA,
				"off " + juce::String(off ? 1 : 0) + ", then preset " + juce::String(ft.presetOn()));

			// a pedal that sends 20 at toe and 100 at heel
			{
				MidiMap::Binding e;
				e.cc = 11;
				e.lo = 20;
				e.hi = 100;
				e.invert = true;
				Fw4Processor::setMidiBinding(MidiMap::Expression, e);
				auto at = [&](const int _v) { cc(11, _v); runFor(0.05); return ft.state().getRawParameterValue(Fw4Processor::ExpressionId)->load(); };
				const float heel = at(100), toe = at(20), past = at(5), mid = at(80);
				report("CC 11 over 20..100, inverted: 100 heel, 20 toe, 80 a quarter", heel == 0.0f && toe == 1.0f && past == 1.0f && std::abs(mid - 0.25f) < 1.0e-6f,
					juce::String(heel) + " / " + juce::String(toe) + " / " + juce::String(past) + " / " + juce::String(mid) + "  " + MidiMap::describe(Fw4Processor::midiMap().get(MidiMap::Expression)));
				Fw4Processor::setMidiBinding(MidiMap::Expression, MidiMap::defaults(MidiMap::Expression));
				set(Fw4Processor::PedalId, 0.0f);
				runFor(0.3);
			}

			// learning: what comes in is kept, and works nothing
			ft.setLearning(MidiMap::Switch2);
			cc(81, 127);
			cc(81, 0);
			cc(20, 99);
			runFor(1.0);
			std::array<Fw4Processor::MidiEvent, 8> ev{};
			const int got = ft.takeMidiEvents(ev.data(), static_cast<int>(ev.size()));
			ft.setLearning(-1);
			report("while learning, MIDI is kept and presses nothing", got == 3 && ev[2].number == 20 && ev[2].value == 99 && ft.presetOn() == Fw4Processor::FsA,
				juce::String(got) + " events, preset " + juce::String(ft.presetOn()));
		}

		// the map: one message works one control, and it comes back from its text
		{
			MidiMap m;
			MidiMap::Binding b;
			b.cc = 80;
			b.channel = 2;
			m.set(MidiMap::Switch2, b);
			MidiMap n;
			n.fromJson(m.toJson());
			const bool ok = m.get(MidiMap::Switch1).cc == -1 && m.get(MidiMap::Switch1).pc == 0 && n.get(MidiMap::Switch2) == b
				&& n.controller(2, 80).target == MidiMap::Switch2 && n.controller(3, 80).target == -1 && n.controller(5, 11).target == MidiMap::Expression
				&& MidiMap::describe(n.get(MidiMap::Switch2)) == "CC 80 on channel 2" && MidiMap::describe(n.get(MidiMap::Switch1)) == "PC 0";
			report("MIDI map: taken over, kept as text, looked up by channel", ok, MidiMap::describe(n.get(MidiMap::Switch1)) + " / " + MidiMap::describe(n.get(MidiMap::Switch2)));
		}
		Fw4Processor::resetMidiMap();
	}

	settingsFile.deleteFile();
	return bad;
}
