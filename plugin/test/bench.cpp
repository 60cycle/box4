// fw4bench: what the plugin's audio thread costs, and the fixed renders that have to stay the same to the bit.
// Run through tools/bench.py, which repeats it, takes medians and compares the hashes. Linux only.
//
//   fw4bench bench [--units dl4,mm4,fm4] [--json FILE] [--blocks FILE]
//   fw4bench render
//
// bench: every installed unit through Fw4Processor::processBlock at 48 kHz in blocks of 64 samples, the smallest
// a host is likely to ask for. Each block is timed on its own (CPU time of the calling thread, and cycles and
// instructions where the kernel allows the counters), and the memory it takes or frees is counted. --blocks
// writes two 32-bit numbers for every block: its nanoseconds and its cycles.
//   tour:  one instance per unit. Every model in turn (0.5 s after the selector's move, then 1 s), knobs turned a
//          block at a time, three preset switches, the expression pedal, and a change to the next unit.
//   fresh: five models per unit, each in a new instance that gets its state as a host gives it when a project loads.
//   --units is for a profile of one unit: what a unit plays depends on those before it, so the reference hashes
//   are those of a run with all three.
// render: the pedal on its own (dl4::Machine), where nothing covers a model load, and the plugin at other host rates
// and block sizes. Prints "name sha256" of what plays.
//
// The images are those of the user's library (~/.config/Box4/roms). Nothing of them leaves this program but hashes
// of the audio.

#include <malloc.h>
#include <pthread.h>
#include <sys/syscall.h>
#include <linux/perf_event.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../Source/PluginProcessor.h"
#include "../Source/RomLibrary.h"

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter();
namespace juce::detail { bool dispatchNextMessageOnSystemQueue(bool); }	// juce_Messaging_linux.cpp

#define FW4BENCH_EXPORT __attribute__((visibility("default")))

// ---------------------------------------------------------------------------------------------------------------
// Memory taken and freed by the thread that calls processBlock, while it is inside it. These take the place of the
// C library's functions for the whole process (this library comes before it in the lookup order) and pass
// everything on to it; operator new ends up here as well.
extern "C"
{
	void* __libc_malloc(size_t);
	void __libc_free(void*);
	void* __libc_calloc(size_t, size_t);
	void* __libc_realloc(void*, size_t);
	void* __libc_memalign(size_t, size_t);
}

namespace
{
	std::atomic<bool> g_inBlock{false};
	pthread_t g_audioThread;
	uint64_t g_allocs = 0, g_allocBytes = 0, g_frees = 0;

	inline bool counted()
	{
		return g_inBlock.load(std::memory_order_relaxed) && pthread_equal(pthread_self(), g_audioThread);
	}
	inline void took(const size_t _bytes)
	{
		if (counted()) { ++g_allocs; g_allocBytes += _bytes; }
	}
}

extern "C"
{
	FW4BENCH_EXPORT void* malloc(size_t _n) { took(_n); return __libc_malloc(_n); }
	FW4BENCH_EXPORT void free(void* _p) { if (_p != nullptr && counted()) ++g_frees; __libc_free(_p); }
	FW4BENCH_EXPORT void* calloc(size_t _a, size_t _b) { took(_a * _b); return __libc_calloc(_a, _b); }
	FW4BENCH_EXPORT void* realloc(void* _p, size_t _n) { took(_n); return __libc_realloc(_p, _n); }
	FW4BENCH_EXPORT void* memalign(size_t _a, size_t _n) { took(_n); return __libc_memalign(_a, _n); }
	FW4BENCH_EXPORT void* aligned_alloc(size_t _a, size_t _n) { took(_n); return __libc_memalign(_a, _n); }
	FW4BENCH_EXPORT int posix_memalign(void** _p, size_t _a, size_t _n)
	{
		took(_n);
		void* r = __libc_memalign(_a, _n);
		if (r == nullptr)
			return ENOMEM;
		*_p = r;
		return 0;
	}
}

namespace
{
	// -----------------------------------------------------------------------------------------------------------
	// SHA-256 (FIPS 180-4), fed a piece at a time
	class Sha256
	{
	public:
		void add(const void* _data, size_t _len)
		{
			const auto* p = static_cast<const uint8_t*>(_data);
			m_total += _len;
			while (_len > 0)
			{
				const size_t n = std::min(_len, sizeof(m_buf) - m_fill);
				std::memcpy(m_buf + m_fill, p, n);
				m_fill += n; p += n; _len -= n;
				if (m_fill == sizeof(m_buf)) { block(m_buf); m_fill = 0; }
			}
		}
		template<typename T> void addValue(const T& _v) { add(&_v, sizeof(_v)); }

		std::string hex()
		{
			const uint64_t bits = m_total * 8;
			const uint8_t one = 0x80, zero = 0;
			add(&one, 1);
			while (m_fill != 56) add(&zero, 1);
			uint8_t len[8];
			for (int i = 0; i < 8; ++i) len[i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
			add(len, 8);
			char out[65];
			for (int i = 0; i < 8; ++i) std::snprintf(out + 8 * i, 9, "%08x", m_h[i]);
			return out;
		}

	private:
		void block(const uint8_t* _b)
		{
			static constexpr uint32_t k[64] = {
				0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
				0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
				0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
				0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
				0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
				0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
				0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
				0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
			auto rotr = [](uint32_t x, int n) { return (x >> n) | (x << (32 - n)); };
			uint32_t w[64];
			for (int i = 0; i < 16; ++i)
				w[i] = static_cast<uint32_t>(_b[4 * i]) << 24 | static_cast<uint32_t>(_b[4 * i + 1]) << 16 | static_cast<uint32_t>(_b[4 * i + 2]) << 8 | _b[4 * i + 3];
			for (int i = 16; i < 64; ++i)
			{
				const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
				const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
				w[i] = w[i - 16] + s0 + w[i - 7] + s1;
			}
			uint32_t a = m_h[0], b = m_h[1], c = m_h[2], d = m_h[3], e = m_h[4], f = m_h[5], g = m_h[6], h = m_h[7];
			for (int i = 0; i < 64; ++i)
			{
				const uint32_t t1 = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
				const uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
				h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
			}
			m_h[0] += a; m_h[1] += b; m_h[2] += c; m_h[3] += d; m_h[4] += e; m_h[5] += f; m_h[6] += g; m_h[7] += h;
		}

		uint32_t m_h[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
		uint8_t m_buf[64];
		size_t m_fill = 0;
		uint64_t m_total = 0;
	};

	// how loud what went into a hash was: a render of silence would compare just as well, and say nothing
	struct Level
	{
		void add(const float* _data, const size_t _count)
		{
			for (size_t i = 0; i < _count; ++i)
			{
				peak = std::max(peak, std::fabs(static_cast<double>(_data[i])));
				energy += static_cast<double>(_data[i]) * _data[i];
			}
			count += _count;
		}
		void print(const char* _name) const
		{
			std::fprintf(stderr, "%s: peak %.4f, rms %.4f, %zu samples\n", _name, peak, count ? std::sqrt(energy / static_cast<double>(count)) : 0.0, count);
		}
		double peak = 0.0, energy = 0.0;
		size_t count = 0;
	};

	// -----------------------------------------------------------------------------------------------------------
	// The input: a plucked note every 0.4 s (every eighth one a rest), three partials that die away, a little noise,
	// the two sides not alike. Whole numbers only, so that it is the same whatever a compiler does with floating
	// point. The pitch and the decay follow the sample count, not the rate: it does not have to sound like much
	class Guitar
	{
	public:
		explicit Guitar(const double _rate, const bool _leftOnly = false) : m_noteLength(static_cast<uint32_t>(_rate * 0.4)), m_leftOnly(_leftOnly)
		{
			constexpr double hz[8] = {82.0, 110.0, 147.0, 196.0, 247.0, 330.0, 220.0, 165.0};
			for (int i = 0; i < 8; ++i)
				m_step[i] = static_cast<uint32_t>(hz[i] * 4294967296.0 / _rate);
		}

		void next(float& _l, float& _r)
		{
			if (m_pos == 0)
			{
				m_env = (m_note & 7) == 7 ? 0 : 0xffffff;
				m_inc = m_step[(m_note * 5) & 7];
				++m_note;
			}
			if (++m_pos == m_noteLength)
				m_pos = 0;
			m_phase[0] += m_inc; m_phase[1] += 2 * m_inc; m_phase[2] += 3 * m_inc;
			const int64_t a = wave(m_phase[0]), b = wave(m_phase[1]), c = wave(m_phase[2]);
			m_env = static_cast<uint32_t>((static_cast<uint64_t>(m_env) * 0xfffa0000u) >> 32);
			m_rng = m_rng * 1664525u + 1013904223u;
			const int32_t noiseL = static_cast<int32_t>(m_rng) >> 21;
			m_rng = m_rng * 1664525u + 1013904223u;
			const int32_t noiseR = static_cast<int32_t>(m_rng) >> 21;
			const auto l = static_cast<int32_t>(((a + b / 2 + c / 4) * static_cast<int64_t>(m_env)) >> 26) + noiseL;
			const auto r = static_cast<int32_t>(((a / 2 + b + c / 2) * static_cast<int64_t>(m_env)) >> 26) + noiseR;
			_l = static_cast<float>(l) / 8388608.0f;
			_r = m_leftOnly ? 0.0f : static_cast<float>(r) / 8388608.0f;
		}

	private:
		// one period of a sine made of two parabolas, -2^23..2^23
		static int64_t wave(const uint32_t _phase)
		{
			const int64_t x = static_cast<int32_t>(_phase) >> 8;
			const int64_t ax = x < 0 ? -x : x;
			return (x * ((int64_t(1) << 23) - ax)) >> 21;
		}

		uint32_t m_noteLength;
		bool m_leftOnly;
		uint32_t m_step[8];
		uint32_t m_pos = 0, m_note = 0, m_inc = 0, m_env = 0, m_rng = 12345;
		uint32_t m_phase[3] = {0, 0, 0};
	};

	// -----------------------------------------------------------------------------------------------------------
	uint64_t clockNs(const clockid_t _id)
	{
		timespec ts;
		clock_gettime(_id, &ts);
		return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
	}

	// cycles and instructions of this thread in user mode. Left at 0 where the kernel does not allow them
	class Counters
	{
	public:
		Counters()
		{
			perf_event_attr a{};
			a.type = PERF_TYPE_HARDWARE;
			a.size = sizeof(a);
			a.config = PERF_COUNT_HW_CPU_CYCLES;
			a.exclude_kernel = 1;
			a.exclude_hv = 1;
			a.read_format = PERF_FORMAT_GROUP;
			m_fd = static_cast<int>(syscall(SYS_perf_event_open, &a, 0, -1, -1, 0));
			if (m_fd < 0)
				return;
			a.config = PERF_COUNT_HW_INSTRUCTIONS;
			m_fd2 = static_cast<int>(syscall(SYS_perf_event_open, &a, 0, -1, m_fd, 0));
			if (m_fd2 < 0) { close(m_fd); m_fd = -1; }
		}
		~Counters()
		{
			if (m_fd2 >= 0) close(m_fd2);
			if (m_fd >= 0) close(m_fd);
		}
		bool ok() const { return m_fd >= 0; }
		void read(uint64_t& _cycles, uint64_t& _instructions) const
		{
			struct { uint64_t n; uint64_t v[2]; } d{};
			if (m_fd >= 0 && ::read(m_fd, &d, sizeof(d)) == static_cast<ssize_t>(sizeof(d)))
			{
				_cycles = d.v[0];
				_instructions = d.v[1];
			}
		}

	private:
		int m_fd = -1, m_fd2 = -1;
	};

	long statusKb(const char* _key)
	{
		long v = -1;
		if (FILE* f = std::fopen("/proc/self/status", "r"))
		{
			char line[256];
			const size_t n = std::strlen(_key);
			while (std::fgets(line, sizeof(line), f))
				if (std::strncmp(line, _key, n) == 0 && line[n] == ':')
					v = std::strtol(line + n + 1, nullptr, 10);
			std::fclose(f);
		}
		return v;
	}

	long heapKb()
	{
		const auto mi = mallinfo2();
		return static_cast<long>((mi.uordblks + mi.hblkhd) / 1024);
	}

	void pumpMessages()
	{
		while (juce::detail::dispatchNextMessageOnSystemQueue(true)) {}
	}

	const char* unitName(const int _u) { return RomLibrary::unitId(static_cast<dl4::Product>(_u)); }

	// The emulator reports what the DSP sets up on stdout. That goes to stderr here, and what this program has to
	// say goes where stdout was
	FILE* g_out = nullptr;

	// -----------------------------------------------------------------------------------------------------------
	// what is measured
	enum Class { Load, Steady, Knobs, Presets, Pedal, Switch, Fresh, NumClasses };
	constexpr const char* g_className[NumClasses] = {"load", "steady", "knobs", "presets", "pedal", "switch", "fresh"};

	struct Segment
	{
		int unit = 0, cls = 0, model = -1;
		bool fresh = false;
		uint64_t blocks = 0, samples = 0, cpuNs = 0, maxNs = 0, cycles = 0, instructions = 0, allocs = 0, allocBytes = 0, frees = 0;
	};

	struct LoadTime { int unit; const char* kind; int model; double wallMs, cpuMs; };

	struct Results
	{
		std::vector<Segment> segments;
		std::vector<uint32_t> blockNs;	// for every block its time, then its cycles
		std::vector<LoadTime> loads;
		std::vector<std::pair<std::string, std::string>> hashes;
		std::vector<std::pair<std::string, long>> memory;
		bool counters = false;
	};

	// -----------------------------------------------------------------------------------------------------------
	// one instance of the plugin with a host around it: input in, blocks through, output into a hash
	class Host
	{
	public:
		Host(const double _rate, const int _block, Results* _results = nullptr, const Counters* _counters = nullptr, const bool _leftOnly = false)
			: m_rate(_rate), m_block(_block), m_results(_results), m_counters(_counters), m_guitar(_rate, _leftOnly), m_buffer(2, _block)
		{
			m_processor.reset(createPluginFilter());
			m_fw = dynamic_cast<Fw4Processor*>(m_processor.get());
			m_processor->setPlayConfigDetails(2, 2, _rate, _block);
			m_processor->setNonRealtime(true);	// the first block after a unit was asked for waits for it: nothing depends on the time it takes
			m_processor->prepareToPlay(_rate, _block);
		}

		Fw4Processor& fw() { return *m_fw; }
		juce::AudioProcessor& processor() { return *m_processor; }
		void hashInto(Sha256* _hash) { m_hash = _hash; }
		const Level& level() const { return m_level; }

		void begin(const int _unit, const int _class, const int _model, const bool _fresh)
		{
			if (m_results == nullptr)
				return;
			Segment s;
			s.unit = _unit; s.cls = _class; s.model = _model; s.fresh = _fresh;
			m_results->segments.push_back(s);
		}

		// one block: the input, the call and what it took
		void block()
		{
			auto* l = m_buffer.getWritePointer(0);
			auto* r = m_buffer.getWritePointer(1);
			for (int i = 0; i < m_block; ++i)
				m_guitar.next(l[i], r[i]);

			uint64_t c0 = 0, i0 = 0, c1 = 0, i1 = 0;
			const uint64_t a0 = g_allocs, b0 = g_allocBytes, f0 = g_frees;
			if (m_counters != nullptr) m_counters->read(c0, i0);
			g_inBlock.store(true, std::memory_order_relaxed);
			const uint64_t t0 = clockNs(CLOCK_THREAD_CPUTIME_ID);
			m_processor->processBlock(m_buffer, m_midi);
			const uint64_t t1 = clockNs(CLOCK_THREAD_CPUTIME_ID);
			g_inBlock.store(false, std::memory_order_relaxed);
			if (m_counters != nullptr) m_counters->read(c1, i1);

			if (m_hash != nullptr)
			{
				m_hash->add(m_buffer.getReadPointer(0), sizeof(float) * static_cast<size_t>(m_block));
				m_hash->add(m_buffer.getReadPointer(1), sizeof(float) * static_cast<size_t>(m_block));
				m_level.add(m_buffer.getReadPointer(0), static_cast<size_t>(m_block));
				m_level.add(m_buffer.getReadPointer(1), static_cast<size_t>(m_block));
			}
			if (m_results != nullptr && !m_results->segments.empty())
			{
				auto& s = m_results->segments.back();
				const uint64_t ns = t1 - t0;
				++s.blocks;
				s.samples += static_cast<uint64_t>(m_block);
				s.cpuNs += ns;
				s.maxNs = std::max(s.maxNs, ns);
				s.cycles += c1 - c0;
				s.instructions += i1 - i0;
				s.allocs += g_allocs - a0;
				s.allocBytes += g_allocBytes - b0;
				s.frees += g_frees - f0;
				m_results->blockNs.push_back(static_cast<uint32_t>(std::min<uint64_t>(ns, 0xffffffffu)));
				m_results->blockNs.push_back(static_cast<uint32_t>(std::min<uint64_t>(c1 - c0, 0xffffffffu)));
			}
		}

		int blocksIn(const double _seconds) const { return static_cast<int>(_seconds * m_rate / m_block + 0.5); }
		void run(const double _seconds) { for (int b = blocksIn(_seconds); b > 0; --b) block(); }

		void setModel(const int _model)
		{
			auto* p = m_fw->state().getParameter("model");
			p->setValueNotifyingHost(p->convertTo0to1(static_cast<float>(_model)));
		}
		void setKnob(const int _knob, const float _value) { m_fw->state().getParameter(Fw4Processor::KnobIds[_knob])->setValueNotifyingHost(_value); }
		void setParameter(const char* _id, const float _value) { m_fw->state().getParameter(_id)->setValueNotifyingHost(_value); }
		void press(const int _switch, const double _held, const double _after)
		{
			m_fw->footswitch(_switch, true);
			run(_held);
			m_fw->footswitch(_switch, false);
			run(_after);
		}

	private:
		double m_rate;
		int m_block;
		Results* m_results;
		const Counters* m_counters;
		Guitar m_guitar;
		juce::AudioBuffer<float> m_buffer;
		juce::MidiBuffer m_midi;
		std::unique_ptr<juce::AudioProcessor> m_processor;
		Fw4Processor* m_fw = nullptr;
		Sha256* m_hash = nullptr;
		Level m_level;
	};

	// a value that goes from 0 to 1 and back over _steps steps
	float triangle(const int _i, const int _steps)
	{
		const float x = static_cast<float>(_i) / static_cast<float>(_steps);
		return x < 0.5f ? 2.0f * x : 2.0f - 2.0f * x;
	}

	// what a tour does once every model has played: the same in the benchmark and in the renders
	void controls(Host& _h, const int _unit, const double _scale)
	{
		// knobs turned as a host automates them, a new value with every block
		_h.begin(_unit, Load, 7, false);
		_h.setModel(7);
		_h.run(0.3 * _scale);
		_h.begin(_unit, Knobs, 7, false);
		for (int k = 0; k < Fw4Processor::NumKnobs; ++k)
		{
			const int steps = _h.blocksIn(0.4 * _scale);
			for (int i = 0; i < steps; ++i)
			{
				_h.setKnob(k, triangle(i, steps));
				_h.block();
			}
			_h.setKnob(k, 0.5f);
		}
		// three presets, the controls following each as they do with the editor open
		_h.begin(_unit, Presets, -1, false);
		for (const int fs : {Fw4Processor::FsB, Fw4Processor::FsC, Fw4Processor::FsA})
		{
			_h.press(fs, 0.12, 0.5 * _scale);
			pumpMessages();
		}
		// the expression pedal: plugged in, toe down and back, pulled out
		_h.begin(_unit, Pedal, -1, false);
		_h.setParameter(Fw4Processor::PedalId, 1.0f);
		_h.run(0.2);
		{
			const int steps = _h.blocksIn(1.0 * _scale);
			for (int i = 0; i < steps; ++i)
			{
				_h.setParameter(Fw4Processor::ExpressionId, triangle(i, steps));
				_h.block();
			}
		}
		_h.setParameter(Fw4Processor::ExpressionId, 0.0f);
		_h.setParameter(Fw4Processor::PedalId, 0.0f);
		_h.run(0.2);
	}

	// -----------------------------------------------------------------------------------------------------------
	constexpr double g_benchRate = 48000.0;
	constexpr int g_benchBlock = 64;
	constexpr int g_freshModels[5] = {0, 3, 7, 11, 14};

	int bench(const std::vector<int>& _units, const char* _jsonFile, const char* _blocksFile)
	{
		Results res;
		Counters counters;
		res.counters = counters.ok();
		res.blockNs.reserve(400000);
		res.segments.reserve(512);
		res.memory.emplace_back("rss_start_kb", statusKb("VmRSS"));
		const long heapStart = heapKb();

		std::vector<juce::MemoryBlock> states[3];
		bool first = true;

		for (const int u : _units)
		{
			Sha256 hash;
			const auto wall0 = std::chrono::steady_clock::now();
			const uint64_t cpu0 = clockNs(CLOCK_PROCESS_CPUTIME_ID);
			Host h(g_benchRate, g_benchBlock, &res, &counters);
			h.hashInto(&hash);
			// a new instance starts the unit used last (the first one: the first that is installed)
			if (!h.fw().waitForUnit(20000)) { std::fprintf(stderr, "the unit did not start\n"); return 2; }
			if (h.fw().product() != static_cast<dl4::Product>(u) && !(h.fw().selectUnit(static_cast<dl4::Product>(u)) && h.fw().waitForUnit(20000)))
			{
				std::fprintf(stderr, "no image for %s\n", unitName(u));
				return 2;
			}
			res.loads.push_back({u, "new", -1, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - wall0).count(),
				static_cast<double>(clockNs(CLOCK_PROCESS_CPUTIME_ID) - cpu0) / 1.0e6});
			if (first)
			{
				res.memory.emplace_back("rss_first_unit_kb", statusKb("VmRSS"));
				res.memory.emplace_back("heap_first_unit_kb", heapKb() - heapStart);
			}

			for (int m = 0; m < 16; ++m)
			{
				h.begin(u, Load, m, false);
				h.setModel(m);
				h.run(0.5);
				h.begin(u, Steady, m, false);
				h.run(1.0);
				for (const int f : g_freshModels)
					if (f == m)
					{
						states[u].emplace_back();
						h.processor().getStateInformation(states[u].back());
					}
			}
			controls(h, u, 1.0);
			if (first)
			{
				res.memory.emplace_back("rss_first_tour_kb", statusKb("VmRSS"));
				res.memory.emplace_back("heap_first_tour_kb", heapKb() - heapStart);
				first = false;
			}

			// on to the next unit while this one plays: the two crossfade
			const int next = (u + 1) % 3;
			if ((Fw4Processor::installedUnits() >> next & 1) != 0)
			{
				h.begin(u, Switch, -1, false);
				const auto w0 = std::chrono::steady_clock::now();
				const uint64_t p0 = clockNs(CLOCK_PROCESS_CPUTIME_ID);
				h.fw().selectUnit(static_cast<dl4::Product>(next));
				h.fw().waitForUnit(20000);
				res.loads.push_back({next, "switch", -1, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - w0).count(),
					static_cast<double>(clockNs(CLOCK_PROCESS_CPUTIME_ID) - p0) / 1.0e6});
				h.run(1.0);
			}
			h.level().print((std::string("bench-tour-") + unitName(u)).c_str());
			res.hashes.emplace_back(std::string("bench-tour-") + unitName(u), hash.hex());
		}

		for (const int u : _units)
		{
			Sha256 hash;
			for (size_t i = 0; i < states[u].size(); ++i)
			{
				const auto wall0 = std::chrono::steady_clock::now();
				const uint64_t cpu0 = clockNs(CLOCK_PROCESS_CPUTIME_ID);
				Host h(g_benchRate, g_benchBlock, &res, &counters);
				h.hashInto(&hash);
				h.processor().setStateInformation(states[u][i].getData(), static_cast<int>(states[u][i].getSize()));
				if (!h.fw().waitForUnit(20000)) { std::fprintf(stderr, "the unit did not start\n"); return 2; }
				res.loads.push_back({u, "state", g_freshModels[i], std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - wall0).count(),
					static_cast<double>(clockNs(CLOCK_PROCESS_CPUTIME_ID) - cpu0) / 1.0e6});
				h.begin(u, Fresh, g_freshModels[i], true);
				h.run(1.5);
			}
			res.hashes.emplace_back(std::string("bench-fresh-") + unitName(u), hash.hex());
		}

		res.memory.emplace_back("rss_end_kb", statusKb("VmRSS"));
		res.memory.emplace_back("rss_peak_kb", statusKb("VmHWM"));
		res.memory.emplace_back("heap_end_kb", heapKb() - heapStart);

		// what came of it
		FILE* out = _jsonFile != nullptr ? std::fopen(_jsonFile, "w") : g_out;
		if (out == nullptr) { std::fprintf(stderr, "cannot write %s\n", _jsonFile); return 2; }
		std::fprintf(out, "{\n  \"version\": 2, \"rate\": %.0f, \"block\": %d, \"counters\": %s,\n  \"segments\": [\n", g_benchRate, g_benchBlock, res.counters ? "true" : "false");
		for (size_t i = 0; i < res.segments.size(); ++i)
		{
			const auto& s = res.segments[i];
			std::fprintf(out, "    {\"unit\": \"%s\", \"class\": \"%s\", \"model\": %d, \"blocks\": %" PRIu64 ", \"samples\": %" PRIu64 ", \"cpu_ns\": %" PRIu64 ", \"max_ns\": %" PRIu64
				", \"cycles\": %" PRIu64 ", \"instructions\": %" PRIu64 ", \"allocs\": %" PRIu64 ", \"alloc_bytes\": %" PRIu64 ", \"frees\": %" PRIu64 "}%s\n",
				unitName(s.unit), g_className[s.cls], s.model, s.blocks, s.samples, s.cpuNs, s.maxNs, s.cycles, s.instructions, s.allocs, s.allocBytes, s.frees,
				i + 1 < res.segments.size() ? "," : "");
		}
		std::fprintf(out, "  ],\n  \"loads\": [\n");
		for (size_t i = 0; i < res.loads.size(); ++i)
		{
			const auto& l = res.loads[i];
			std::fprintf(out, "    {\"unit\": \"%s\", \"kind\": \"%s\", \"model\": %d, \"wall_ms\": %.3f, \"cpu_ms\": %.3f}%s\n", unitName(l.unit), l.kind, l.model, l.wallMs, l.cpuMs,
				i + 1 < res.loads.size() ? "," : "");
		}
		std::fprintf(out, "  ],\n  \"memory\": {");
		for (size_t i = 0; i < res.memory.size(); ++i)
			std::fprintf(out, "%s\"%s\": %ld", i ? ", " : "", res.memory[i].first.c_str(), res.memory[i].second);
		std::fprintf(out, "},\n  \"hashes\": {");
		for (size_t i = 0; i < res.hashes.size(); ++i)
			std::fprintf(out, "%s\"%s\": \"%s\"", i ? ", " : "", res.hashes[i].first.c_str(), res.hashes[i].second.c_str());
		std::fprintf(out, "}\n}\n");
		if (out != g_out)
			std::fclose(out);

		if (_blocksFile != nullptr)
		{
			FILE* b = std::fopen(_blocksFile, "wb");
			if (b == nullptr) { std::fprintf(stderr, "cannot write %s\n", _blocksFile); return 2; }
			std::fwrite(res.blockNs.data(), sizeof(uint32_t), res.blockNs.size(), b);
			std::fclose(b);
		}
		return 0;
	}

	// -----------------------------------------------------------------------------------------------------------
	// The pedal on its own. Every model with knobs that move, then what the switches do on each unit: presets, a
	// sound stored in one, the expression input, two switches at once, and on the DL4 tap tempo and the Loop Sampler.
	// Three hashes: what plays; what the pedal shows and keeps (LEDs, whether the effect is on, settings, EEPROM),
	// 64 frames at a time; and the clocks of its two processors at the end. The clocks say where the emulation
	// stopped, to the instruction, and that depends on where the JIT ends its blocks: they are listed, and a change
	// of them alone is reported, but it is not a change of what the pedal does
	void renderMachine(const dl4::Product _product)
	{
		const char* name = RomLibrary::unitId(_product);
		dl4::Image image;
		if (!RomLibrary::load(_product, image))
		{
			std::fprintf(g_out, "machine-%s  not installed\n", name);
			return;
		}
		using M = dl4::Machine;
		constexpr size_t chunk = 64;
		M m(image);
		m.setModel(3);
		Guitar guitar(M::SampleRate);
		Sha256 audio, state, clocks;
		Level level;
		std::vector<float> in(2 * chunk), out(2 * chunk);

		auto run = [&](const double _seconds, const bool _silent = false)
		{
			for (auto chunks = static_cast<size_t>(_seconds * M::SampleRate / chunk + 0.5); chunks > 0; --chunks)
			{
				for (size_t i = 0; i < chunk; ++i)
				{
					guitar.next(in[2 * i], in[2 * i + 1]);
					if (_silent) in[2 * i] = in[2 * i + 1] = 0.0f;
				}
				m.process(in.data(), out.data(), chunk);
				audio.add(out.data(), sizeof(float) * out.size());
				level.add(out.data(), out.size());
				state.addValue(m.leds());
				state.addValue(m.effectEngaged());
				for (const auto& s : {m.liveSettings(), m.toeSettings()})
				{
					state.addValue(s.model);
					state.add(s.knobs.data(), s.knobs.size());
				}
				state.addValue(m.dspRunning());
			}
		};
		auto press = [&](const int _state, const double _held, const double _after)
		{
			m.setFootswitchState(_state);
			run(_held);
			m.setFootswitchState(0);
			run(_after);
		};
		const auto& knob = Fw4Processor::KnobAdc;

		run(1.5, true);
		press(1, 0.15, 0.5);
		for (int model = 0; model < 16; ++model)
		{
			m.setModel(model);
			run(0.3);
			m.setAdc(knob[static_cast<size_t>(model % 5)], static_cast<uint8_t>(40 + 13 * model));
			run(0.3);
			m.setAdc(knob[static_cast<size_t>((model + 2) % 5)], static_cast<uint8_t>(220 - 9 * model));
			run(0.4);
		}

		if (_product == dl4::Product::DL4)
		{
			// tap tempo on a delay
			m.setModel(7);
			run(0.4);
			for (int i = 0; i < 3; ++i)
				press(4, 0.08, 0.42);
			run(0.8);
			// the Loop Sampler: record, play with an overdub, stop, play, half speed, reverse, play once
			m.setModel(15);
			run(0.5);
			press(1, 0.15, 0.9);
			press(1, 0.15, 0.6);
			press(1, 0.15, 0.6);
			press(2, 0.15, 0.3);
			press(2, 0.15, 0.6);
			press(4, 0.08, 0.6);
			press(4, 0.08, 0.12);
			press(4, 0.08, 0.6);
			press(3, 0.15, 1.2);
			press(2, 0.15, 0.3);
			m.setModel(9);
			run(0.5);
		}

		// presets, the fourth switch (TAP on the DL4), two switches at once
		for (const int s : {2, 3, 4, 1, 5, 6, 7, 8, 9, 10})
			press(s, 0.15, 0.55);
		// an edited sound stored in B, then A and back to it
		m.setAdc(knob[1], 200);
		run(0.3);
		press(2, 3.5, 0.5);
		press(1, 0.15, 0.5);
		press(2, 0.15, 0.5);
		// the expression pedal: plugged in at heel, to toe in steps, a knob set there, back and pulled out
		m.setAdc(M::ExpressionAdc, M::ExpressionHeel);
		run(0.2);
		for (int v = 16; v <= M::ExpressionToe; v += 16)
		{
			m.setAdc(M::ExpressionAdc, static_cast<uint8_t>(v));
			run(0.03);
		}
		m.setAdc(M::ExpressionAdc, M::ExpressionToe);
		run(0.1);
		m.setAdc(knob[4], 250);
		run(0.3);
		m.setAdc(M::ExpressionAdc, 120);
		run(0.3);
		m.setAdc(M::ExpressionAdc, M::ExpressionNone);
		run(0.3);
		// the lit preset's switch: off, and on again
		press(2, 0.15, 0.4);
		press(2, 0.15, 0.4);

		state.add(m.eeprom().data(), sizeof(uint16_t) * m.eeprom().size());
		clocks.addValue(m.mcuCycles());
		clocks.addValue(m.dspInstructions());
		clocks.addValue(m.wordsToDsp());
		level.print((std::string("machine-") + name).c_str());
		std::fprintf(stderr, "machine-%s: %" PRIu64 " 8051 cycles, %" PRIu64 " DSP instructions, %" PRIu64 " words to the DSP\n", name, m.mcuCycles(), m.dspInstructions(), m.wordsToDsp());
		std::fprintf(g_out, "machine-%s  %s\n", name, audio.hex().c_str());
		std::fprintf(g_out, "machine-%s-state  %s\n", name, state.hex().c_str());
		std::fprintf(g_out, "machine-%s-clocks  %s\n", name, clocks.hex().c_str());
	}

	// the plugin at another rate and block size: three models, the controls, a change of unit
	void renderPlugin(const dl4::Product _product, const double _rate, const int _block, const bool _leftOnly)
	{
		char name[64];
		std::snprintf(name, sizeof(name), "plugin-%s-%.0f-%d%s", RomLibrary::unitId(_product), _rate, _block, _leftOnly ? "-left" : "");
		const int u = static_cast<int>(_product);
		Sha256 hash;
		Host h(_rate, _block, nullptr, nullptr, _leftOnly);
		h.hashInto(&hash);
		if (!(h.fw().waitForUnit(20000) && h.fw().selectUnit(_product) && h.fw().waitForUnit(20000)))
		{
			std::fprintf(g_out, "%s  not installed\n", name);
			return;
		}
		for (const int model : {2, 9, 13})
		{
			h.setModel(model);
			h.run(0.9);
		}
		controls(h, u, 0.5);
		h.press(Fw4Processor::FsA, 0.12, 0.4);	// the lit preset: off
		h.press(Fw4Processor::FsA, 0.12, 0.4);
		const int next = (u + 1) % 3;
		if ((Fw4Processor::installedUnits() >> next & 1) != 0)
		{
			h.fw().selectUnit(static_cast<dl4::Product>(next));
			h.run(0.7);
		}
		h.level().print(name);
		std::fprintf(g_out, "%s  %s\n", name, hash.hex().c_str());
	}

	int render()
	{
		for (const auto p : {dl4::Product::DL4, dl4::Product::MM4, dl4::Product::FM4})
			renderMachine(p);
		renderPlugin(dl4::Product::DL4, 44100.0, 512, false);
		renderPlugin(dl4::Product::MM4, 96000.0, 1024, false);
		renderPlugin(dl4::Product::FM4, 48000.0, 256, true);
		renderPlugin(dl4::Product::DL4, 88200.0, 37, false);
		return 0;
	}
}

extern "C" FW4BENCH_EXPORT int fw4bench_main(int argc, char** argv)
{
	g_audioThread = pthread_self();
	const std::string mode = argc > 1 ? argv[1] : "";
	if (mode != "bench" && mode != "render")
	{
		std::fprintf(stderr, "usage: %s bench [--units dl4,mm4,fm4] [--json FILE] [--blocks FILE]\n       %s render\n", argv[0], argv[0]);
		return 1;
	}

	std::fflush(stdout);
	g_out = fdopen(dup(STDOUT_FILENO), "w");
	dup2(STDERR_FILENO, STDOUT_FILENO);

	juce::ScopedJuceInitialiser_GUI gui;
	// the units' memories of this run go into a file of its own, not into the user's
	const auto settingsFile = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("fw4bench-" + juce::String(static_cast<int>(getpid())) + ".settings");
	settingsFile.deleteFile();
	Fw4Processor::setSettingsFile(settingsFile);

	int result = 0;
	if (mode == "render")
	{
		result = render();
	}
	else
	{
		std::vector<int> units;
		const char* json = nullptr;
		const char* blocks = nullptr;
		for (int i = 2; i < argc; ++i)
		{
			const std::string a = argv[i];
			if (a == "--json" && i + 1 < argc) json = argv[++i];
			else if (a == "--blocks" && i + 1 < argc) blocks = argv[++i];
			else if (a == "--units" && i + 1 < argc)
			{
				const std::string list = argv[++i];
				for (int u = 0; u < 3; ++u)
					if (list.find(unitName(u)) != std::string::npos)
						units.push_back(u);
			}
		}
		if (units.empty())
			for (int u = 0; u < 3; ++u)
				if ((Fw4Processor::installedUnits() >> u & 1) != 0)
					units.push_back(u);
		result = bench(units, json, blocks);
	}
	std::fflush(g_out);
	settingsFile.deleteFile();
	return result;
}
