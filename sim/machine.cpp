#include "machine.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>

#include "mcs51.h"
#include "sha256.h"

#include "dsp56kEmu/dsp.h"
#include "dsp56kEmu/jit.h"
#include "dsp56kEmu/memory.h"
#include "dsp56kEmu/peripherals.h"
#include "dsp56kEmu/shi.h"

namespace dl4
{
	namespace
	{
		struct Known { const char* sha256; Product product; const char* name; uint32_t switchTable; uint8_t liveSettings; uint8_t toeSettings; uint8_t effectOn; };
		constexpr Known g_known[] =
		{
			{"821eac30cd04b05d3a76b717f95bbb8f06892deb25b7aec285296ce27872ab07", Product::DL4, "DL4 1.03", 0x8C0E, 0x71, 0x7B, 0x85},
			{"fc4a5eeb00133c732254fc5883f1489b7beda0c385bd28ab1825a36a502cadc3", Product::MM4, "MM4 1.0", 0x99D5, 0x5E, 0x64, 0x6B},
			{"278b4cd6dbe9c27699845f8d4220b8a797449465c32def7467184fc72575d04c", Product::FM4, "FM4 1.0", 0xB9C0, 0x5F, 0x65, 0x6C},
		};

		constexpr dsp56k::TWord g_programMemory = 0x10000;		// words of P memory
		constexpr dsp56k::TWord g_externalMemory = 0x200000;	// AAR0 = $2003B2: DRAM, X and Y shared
		constexpr uint32_t g_shiHrne = 17;						// HCSR: receive FIFO not empty
		constexpr uint32_t g_extal = 15000000;					// PCTL $2D0013 → 100 MHz core

		// The emulator counts one cycle per instruction: 100 MHz / 46875 Hz = 2133 per frame (its ESAI clock reports
		// 1066 per slot). The 8051 runs at 12 MHz / 12 = 1 M machine cycles a second: one per 100 DSP instructions
		constexpr int64_t g_dspPerMcuCycle = 100;
		constexpr int64_t g_dspPerFrame = 2133;
		constexpr uint32_t g_execPeriod = 200;
		// how far the 8051 may run ahead of the DSP while the DSP waits for a word inside a command, see
		// Machine::runMcuAhead: 0.1 s, more than the longest command takes (a model's overlay, ~60 ms)
		constexpr int64_t g_mcuLead = g_dspPerFrame * Machine::SampleRate / 10;

		// the two places where the DSP programs wait, see Machine::waitingInstructions
		constexpr dsp56k::TWord g_jmpShort = 0x0c0000;			// JMP xxx, the address in its low 12 bits
		constexpr dsp56k::TWord g_jclrShiEmpty = 0x019191;		// JCLR #17,X:HCSR,xxxx: while the receive FIFO is empty

		// port pins
		constexpr uint8_t P1_HREQ = 0x01, P1_SS_DSP = 0x02, P1_CS_EEPROM = 0x04, P1_CS_ADC = 0x08;
		constexpr uint8_t P3_RESET_DSP = 0x02, P3_LED_LATCH = 0x04, P3_MISO = 0x10, P3_SCK = 0x20, P3_MOSI = 0x80;

		// a value inside each footswitch ladder range (DL4 0x1EDC)
		constexpr uint8_t g_ladder[11] = {255, 130, 170, 205, 228, 50, 112, 120, 144, 158, 186};
	}

	std::optional<std::string> loadImage(const std::string& _path, Image& _image)
	{
		std::ifstream f(_path, std::ios::binary);
		if (!f)
			return "cannot open " + _path;
		return identifyImage(std::vector<uint8_t>(std::istreambuf_iterator<char>(f), {}), _image);
	}

	std::optional<std::string> identifyImage(std::vector<uint8_t> _bytes, Image& _image)
	{
		if (_bytes.size() != 65536)
			return "expected a 64 KB EPROM image";
		const auto h = sha256hex(_bytes.data(), _bytes.size());
		for (const auto& k : g_known)
		{
			if (h == k.sha256)
			{
				_image.bytes = std::move(_bytes);
				_image.product = k.product;
				_image.name = k.name;
				_image.switchTable = k.switchTable;
				_image.liveSettings = k.liveSettings;
				_image.toeSettings = k.toeSettings;
				_image.effectOn = k.effectOn;
				return {};
			}
		}
		return "unknown image (sha256 " + h + "): supported are DL4 1.03, MM4 1.0, FM4 1.0";
	}

	Machine::Machine(const Image& _image) : m_image(_image)
	{
		m_adc.fill(128);
		m_adc[6] = FootswitchReleased;
		// no expression pedal in its jack: the knobs play as they are
		m_adc[ExpressionAdc] = ExpressionNone;
		m_eeprom.fill(0xffff);

		// DSP
		m_validator = std::make_unique<dsp56k::DefaultMemoryValidator>();
		// The frames go through the two callbacks set below, so the ESAI is made without its own two rings of frames:
		// 42 MB a pedal that were filled with zeros here and never used
		m_periphX = std::make_unique<dsp56k::Peripherals56362>(nullptr, false);
		m_periphY = std::make_unique<dsp56k::PeripheralsNop>();
		m_mem = std::make_unique<dsp56k::Memory>(*m_validator, g_programMemory, 0x800000, g_externalMemory);
		m_dsp = std::make_unique<dsp56k::DSP>(*m_mem, m_periphX.get(), m_periphY.get());

		// the DL4's SHI handler starts inside the vector table (P:$44 jumps to $45, MM4/FM4 to $A5/$99)
		auto cfg = m_dsp->getJit().getConfig();
		cfg.dynamicFastInterrupts = true;
		cfg.doLoopExitOnPendingInterrupt = true;
		// FM4 model 8 ends a DO loop with a BSR (P:$43C): without this the loop never retires and the DSP stops
		cfg.supportBranchAtLoopEnd = true;
		// The DL4 and MM4 load a model's routines into program memory. The JIT would mark every word of them as
		// volatile for good and build no block across one: with each model loaded the per sample code ran in more
		// and shorter blocks (82 entries a frame after one turn of the selector, 200 after twelve) and never recovered.
		// A block at a written address is thrown away and built again either way
		cfg.trackVolatilePMemory = false;
		// Whole blocks have to be built again after each model's load, in the audio block that runs them first, and
		// nearly all of that time was the JIT's optimizer (6 ms for one block of 1.3 ms, where the code generator
		// itself takes a fraction of a millisecond). What it saves while a model plays is under 1 %
		cfg.enableOptimizer = false;
		m_dsp->getJit().setConfig(cfg);
		// The JIT's table of entry points must cover every address the DSP can run. Elsewhere dsp56300 maps it for all of
		// P memory at once; on macOS it grows it only as far as program memory has been written through the DSP. The boot
		// loader below writes P memory directly, so the table stayed empty and the first instruction read address 0
		m_dsp->getJit().notifyProgramMemWrite(static_cast<dsp56k::TWord>(m_mem->sizeP() - 1));

		m_periphX->setDeviceId(0x364);
		auto& clock = m_periphX->getEsaiClock();
		clock.setExternalClockFrequency(g_extal);
		clock.setSamplerate(SampleRate);

		auto& esai = m_periphX->getEsai();
		esai.setReadRxCallback([this](uint64_t& _idx, dsp56k::Audio::RxFrame& _f)
		{
			_f.resize(2);
			std::array<uint32_t, 2> fr{0, 0};
			if (!m_in.empty()) { fr = m_in.front(); m_in.pop_front(); }
			_f[0] = {fr[0], 0, 0, 0};
			_f[1] = {fr[1], 0, 0, 0};
			++_idx;
		});
		esai.setWriteTxCallback([this](uint64_t& _idx, const dsp56k::Audio::TxFrame& _f)
		{
			m_out.push_back({_f.size() > 0 ? _f[0][0] : 0, _f.size() > 1 ? _f[1][0] : 0});
			++_idx;
		});

		m_periphX->setExecCallback([this]() { syncMcu(); return g_execPeriod; });
		m_periphX->getSHI().setCallbackPoll([this]()
		{
			if (m_hostQuery)
				return;
			m_inPoll = true;
			syncMcu();
			runMcuAhead();
			m_inPoll = false;
		});

		// MCU
		m_mcu = std::make_unique<mcs51::Cpu>(m_image.bytes);
		m_mcu->setExternalPins([this](int _p) { return externalPins(_p); });
		// P3.4 is also address bit 0 of the LED latch, and the LED scan usually leaves it low. The firmware reads
		// the DSP without raising it first (the ADC and EEPROM routines do raise it), and its looper relies on
		// those status reads (Play Once), so the selected DSP's MISO must win over the low latch on the board
		m_mcu->setDrivenPins([this](int _p) -> uint8_t { return _p == 3 && m_dspRunning && !(m_p1 & P1_SS_DSP) ? P3_MISO : 0; });
		m_mcu->setLatchWritten([this](int _p, uint8_t _l) { latchWritten(_p, _l); });
		m_mcu->reset();
	}

	Machine::~Machine()
	{
		m_dsp.reset();
	}

	uint64_t Machine::mcuCycles() const { return m_mcu->cycles(); }
	uint64_t Machine::dspInstructions() const { return m_dsp->getInstructionCounter(); }
	uint8_t Machine::mcuIram(uint8_t _a) const { return m_mcu->iram(_a); }

	bool Machine::effectEngaged() const
	{
		// 0 off, 1 on. The DL4's mode byte is 2 in the Loop Sampler: its echo sits in front of the looper and plays
		// whether a loop runs or not
		return m_mcu->iram(m_image.effectOn) != 0;
	}

	bool Machine::inLooper() const
	{
		return m_image.product == Product::DL4 && m_mcu->iram(m_image.effectOn) == 2;
	}

	Machine::Settings Machine::liveSettings() const
	{
		return settingsAt(m_image.liveSettings);
	}

	Machine::Settings Machine::toeSettings() const
	{
		return settingsAt(m_image.toeSettings);
	}

	Machine::Settings Machine::settingsAt(const uint8_t _a) const
	{
		Settings s{};
		s.model = m_mcu->iram(_a) & 15;
		for (size_t k = 0; k < s.knobs.size(); ++k)
			s.knobs[k] = static_cast<uint8_t>(m_mcu->iram(static_cast<uint8_t>(_a + 1 + k)) & 63);
		return s;
	}

	uint32_t Machine::peekX(uint32_t _a) const { return m_mem->get(dsp56k::MemArea_X, _a); }
	uint32_t Machine::dspPc() const { return m_dsp->getPC().toWord(); }
	uint16_t Machine::mcuPc() const { return m_mcu->pc(); }

	void Machine::setModel(const int _model)
	{
		const auto& b = m_image.bytes;
		for (int c = 0; c < 16; ++c)
		{
			const auto t = m_image.switchTable + 2 * c;
			if ((b[t] << 8 | b[t + 1]) == _model)
			{
				m_switchCode = c;
				return;
			}
		}
	}

	void Machine::setFootswitchState(const int _state)
	{
		m_adc[6] = g_ladder[std::clamp(_state, 0, 10)];
	}

	bool Machine::hreqHigh() const
	{
		// the 8051 waits while P1.0 is high. The boot ROM takes words as they come; the program's SHI is ready
		// for the next word once it has taken the previous one out of the FIFO
		if (!m_dspRunning)
			return false;
		auto& shi = m_periphX->getSHI();
		if (!shi.isEnabled())
			return true;
		m_hostQuery = true;
		const bool full = (shi.read(dsp56k::SHI::HCSR) >> g_shiHrne) & 1;
		m_hostQuery = false;
		return full;
	}

	uint8_t Machine::externalPins(const int _port)
	{
		switch (_port)
		{
		case 1:
			return static_cast<uint8_t>(0x0e | (hreqHigh() ? P1_HREQ : 0) | (m_switchCode << 4));
		case 3:
			{
				bool miso = true;
				if (!(m_p1 & P1_SS_DSP)) miso = miso && m_dspMiso;
				if (!(m_p1 & P1_CS_ADC)) miso = miso && m_adcMiso;
				if (m_p1 & P1_CS_EEPROM) miso = miso && m_eeMiso;
				return static_cast<uint8_t>(miso ? 0xff : ~P3_MISO);
			}
		default:
			return 0xff;
		}
	}

	void Machine::latchWritten(const int _port, const uint8_t _latch)
	{
		if (_port == 1)
		{
			const uint8_t fell = m_p1 & ~_latch, rose = ~m_p1 & _latch;
			m_p1 = _latch;
			if (fell & P1_SS_DSP) { m_dspBits = 0; m_dspShiftIn = 0; }
			if (fell & P1_CS_ADC) { m_adcEdges = 0; m_adcChannel = 0; m_adcMiso = true; }
			if (rose & P1_CS_ADC) m_adcMiso = true;
			if (rose & P1_CS_EEPROM)
			{
				m_eeState = EeState::Start;
				m_eeBits = 0;
				m_eeShift = 0;
				m_eeMiso = true;	// ready: writes complete at once
			}
		}
		else if (_port == 3)
		{
			const uint8_t rose = ~m_p3 & _latch;
			m_p3 = _latch;
			if (rose & P3_SCK)
				sckRise();
			// 8-bit addressable latch (74HC259 style, 0x8CF1): address P3.4-6, data P3.7, enable P3.2 low
			if (!(_latch & P3_LED_LATCH))
			{
				const int addr = (_latch >> 4) & 7;
				const uint32_t bit = 1u << addr;
				m_leds = (_latch & P3_MOSI) ? (m_leds | bit) : (m_leds & ~bit);
			}
			if (rose & P3_RESET_DSP)
			{
				// DSP reset: back into the boot ROM, which loads the next program from SHI
				++m_hreqEvents;
				m_dspRunning = false;
				m_bootIndex = 0;
				m_bootWords.clear();
			}
		}
	}

	void Machine::sckRise()
	{
		const bool mosi = (m_p3 & P3_MOSI) != 0;

		if (!(m_p1 & P1_SS_DSP))
		{
			// CPHA = 1 (HCKR $3001): the DSP drives each bit on the leading edge, the 8051 samples after the pulse
			if (m_dspBits == 0)
				m_dspShiftOut = m_dspRunning ? m_periphX->getSHI().peekTx() : 0;
			m_dspShiftIn = (m_dspShiftIn << 1 | (mosi ? 1 : 0)) & 0xffffff;
			++m_dspBits;
			m_dspMiso = ((m_dspShiftOut >> (24 - m_dspBits)) & 1) != 0;
			if (m_dspBits == 24)
			{
				m_dspBits = 0;
				dspWordReceived(m_dspShiftIn);
			}
		}

		if (!(m_p1 & P1_CS_ADC))
		{
			// start, single ended, three channel bits, a settling clock, then 8 data bits MSB first
			++m_adcEdges;
			if (m_adcEdges >= 3 && m_adcEdges <= 5)
				m_adcChannel = m_adcChannel << 1 | (mosi ? 1 : 0);
			if (m_adcEdges >= 7 && m_adcEdges <= 14)
				m_adcMiso = ((m_adc[m_adcChannel & 7] >> (14 - m_adcEdges)) & 1) != 0;
			else
				m_adcMiso = true;
		}

		if (m_p1 & P1_CS_EEPROM)
			eepromBit(mosi);
	}

	void Machine::eepromBit(const bool _di)
	{
		switch (m_eeState)
		{
		case EeState::Start:
			if (_di) { m_eeState = EeState::Command; m_eeBits = 0; m_eeShift = 0; }
			break;
		case EeState::Command:
			m_eeShift = m_eeShift << 1 | (_di ? 1 : 0);
			if (++m_eeBits == 8)
			{
				const int op = (m_eeShift >> 6) & 3;
				m_eeAddr = m_eeShift & 0x3f;
				m_eeBits = 0;
				m_eeShift = 0;
				switch (op)
				{
				case 2:	// READ: a dummy 0, then 16 bits per word, sequential
					m_eeState = EeState::Read;
					m_eeMiso = false;
					break;
				case 1:	// WRITE
					m_eeState = EeState::Write;
					break;
				case 3:	// ERASE
					if (m_eeWriteEnabled) m_eeprom[m_eeAddr] = 0xffff;
					m_eeState = EeState::Start;
					break;
				default:
					switch (m_eeAddr >> 4)
					{
					case 3: m_eeWriteEnabled = true; break;		// EWEN
					case 0: m_eeWriteEnabled = false; break;	// EWDS
					case 2: if (m_eeWriteEnabled) m_eeprom.fill(0xffff); break;	// ERAL
					case 1: m_eeState = EeState::WriteAll; return;				// WRAL
					}
					m_eeState = EeState::Start;
					break;
				}
			}
			break;
		case EeState::Read:
			{
				const int bit = 15 - (m_eeBits & 15);
				m_eeMiso = ((m_eeprom[(m_eeAddr + (m_eeBits >> 4)) & 0x3f] >> bit) & 1) != 0;
				++m_eeBits;
				break;
			}
		case EeState::Write:
		case EeState::WriteAll:
			m_eeShift = m_eeShift << 1 | (_di ? 1 : 0);
			if (++m_eeBits == 16)
			{
				if (m_eeWriteEnabled)
				{
					if (m_eeState == EeState::Write) m_eeprom[m_eeAddr] = static_cast<uint16_t>(m_eeShift);
					else m_eeprom.fill(static_cast<uint16_t>(m_eeShift));
				}
				m_eeState = EeState::Start;
				m_eeMiso = true;
			}
			break;
		}
	}

	void Machine::dspWordReceived(const uint32_t _w)
	{
		++m_wordsToDsp;
		++m_hreqEvents;
		static const bool trace = std::getenv("PEDAL_TRACE") != nullptr;
		if (trace && m_wordsToDsp > 1064)
			std::fprintf(stderr, "[%8.4fs] %s word %06x  (mcu pc %04x)\n", static_cast<double>(m_mcu->cycles()) / 1e6, m_dspRunning ? "dsp" : "boot", _w, m_mcu->pc());
		if (m_dspRunning)
		{
			// a word that arrives while the DSP polls inside its SHI handler must not raise the receive interrupt
			// again: the emulator queues it as an event and would serve it after the word is gone
			m_periphX->getSHI().exchange(_w, !m_inPoll);
			return;
		}

		// the DSP56364 boot ROM, SHI mode: word count, load address, then the words into P memory
		switch (m_bootIndex++)
		{
		case 0: m_bootCount = _w; m_bootWords.clear(); return;
		case 1: m_bootAddr = _w; break;
		default: m_bootWords.push_back(_w); break;
		}
		if (m_bootWords.size() < m_bootCount)
			return;

		m_bootIndex = 0;
		const auto n = m_bootWords.size();
		// the first program is a stub that jumps back into the boot ROM (JMP $FF0000): it only resets the loader
		if (n >= 2 && m_bootWords[n - 2] == 0x0af080 && m_bootWords[n - 1] == 0xff0000)
			return;

		for (size_t i = 0; i < n; ++i)
			m_mem->set(dsp56k::MemArea_P, static_cast<dsp56k::TWord>(m_bootAddr + i), m_bootWords[i]);
		m_dsp->setPC(m_bootAddr);
		m_dspRunning = true;
		m_lastDspInstr = m_dsp->getInstructionCounter();
	}

	void Machine::runMcu(const int64_t _dspInstructions)
	{
		m_mcuBudget += _dspInstructions;
		while (m_mcuBudget > 0)
			m_mcuBudget -= g_dspPerMcuCycle * m_mcu->step();
	}

	void Machine::syncMcu()
	{
		if (m_inSync)
			return;
		m_inSync = true;
		const auto now = m_dsp->getInstructionCounter();
		const auto delta = static_cast<int64_t>(now - m_lastDspInstr);
		m_lastDspInstr = now;
		if (m_dspRunning)
			runMcu(delta);
		m_inSync = false;
	}

	void Machine::runMcuAhead()
	{
		// Inside a command the DSP waits in its SHI interrupt for each next word. On the board the audio interrupt, at a
		// higher priority (IPRP = 7: ESAI level 2, SHI level 0), goes on meanwhile. The emulator runs no other interrupt
		// inside a long one, so the audio stopped for as long as the 8051 took over the command, and came back with a gap
		// of silent frames: 2-3 ms for each list a moving knob sends (the 8051 works out every value between two words),
		// a crackle while a knob turns; a millisecond or two around a model's overlay. Here the 8051 runs on until the
		// word is in, the command takes no DSP time, and the 8051 waits afterwards until the DSP has caught up with it
		if (m_inSync || m_dsp->getProcessingMode() != dsp56k::DSP::LongInterrupt)
			return;
		m_inSync = true;
		// The line the 8051 waits for can only change here when a word of its own arrives at the DSP or when it resets
		// the DSP: the DSP itself stands still. The SHI is asked again after one of those, not after every instruction
		auto events = m_hreqEvents;
		bool high = hreqHigh();
		while (m_dspRunning && m_mcuBudget > -g_mcuLead && !high)
		{
			m_mcuBudget -= g_dspPerMcuCycle * m_mcu->step();
			if (m_hreqEvents != events)
			{
				events = m_hreqEvents;
				high = hreqHigh();
			}
		}
		m_inSync = false;
	}

	uint64_t Machine::waitingInstructions(int& _kind) const
	{
		// Most of the time the DSP waits, in one instruction that jumps onto itself, and the emulator spent nearly
		// all of its time running those turns one by one. A turn changes nothing but the instruction count, and it
		// is known which turn is the first that can find something new, so the turns before that one are counted
		// without being run. What plays is the same to the bit.
		const auto pc = m_dsp->getPC().toWord();
		if (pc + 1 >= g_programMemory)
			return 0;
		const auto* p = m_mem->getMemAreaPtr(dsp56k::MemArea_P);
		const auto op = p[pc];

		// The main program between interrupts: JMP onto itself. It ends with an interrupt, and those come from the
		// peripherals (the audio port, and the 8051 through them), which run next before the turn that starts at
		// their target clock
		if (op == (g_jmpShort | pc))
		{
			_kind = 0;
			return m_dsp->hasPendingInterrupts() ? 0 : m_dsp->getRemainingPeripheralsCycles();
		}

		// Inside a command from the 8051: JCLR onto itself until the next word is in the receive FIFO. In a long
		// interrupt the emulator runs neither peripherals nor other interrupts, so only the 8051 can end the wait,
		// and it is clocked by these reads (see setCallbackPoll): it takes its next step once its budget is above
		// -g_mcuLead (runMcuAhead), which is at the first read unless it has run that far ahead. The emulator counts a
		// turn before its read, so that is the turn after these; were it counted after the read, it would be one later
		// still, and the turn that is run would find nothing new
		if (op == g_jclrShiEmpty && p[pc + 1] == pc && m_dsp->getProcessingMode() == dsp56k::DSP::LongInterrupt)
		{
			auto& shi = m_periphX->getSHI();
			if (!shi.isEnabled() || hreqHigh())
				return 0;
			_kind = 1;
			const auto unsynced = static_cast<int64_t>(m_dsp->getInstructionCounter() - m_lastDspInstr);
			const auto untilStep = -(m_mcuBudget + unsynced + g_mcuLead);
			return untilStep > 0 ? static_cast<uint64_t>(untilStep) : 0;
		}
		return 0;
	}

	void Machine::stepDsp(const uint32_t _instructions)
	{
		const auto target = m_dsp->getInstructionCounter() + _instructions;
		uint64_t execs = 0;
		while (m_dspRunning && m_dsp->getInstructionCounter() < target && execs++ < 4ull * _instructions)
		{
			int kind = 0;
			if (const auto turns = m_skipWaits ? std::min<uint64_t>(waitingInstructions(kind), target - m_dsp->getInstructionCounter()) : 0; turns > 0)
			{
				// the emulator also counts clock cycles, a turn adds those of its one instruction
				auto& cycles = m_waitCycles[kind];
				if (cycles == 0)
					cycles = m_dsp->calcOpcodeCycles(m_dsp->getPC().toWord());
				m_dsp->fastForward(static_cast<dsp56k::TWord>(turns), static_cast<dsp56k::TWord>(turns * cycles));
				// The main program's wait was counted up to the turn before which the peripherals run. The emulator would
				// now call them and then run that one jump in generated code, ten times a frame: here they are called
				// and the turn is counted, which is the same without the way into the generated code and back
				if (kind != 0 || m_dsp->getRemainingPeripheralsCycles() != 0 || m_dsp->getInterruptFunc() != m_dsp->getExecPeripheralsFunc())
					continue;	// the target may be reached with that
				if (!(m_dsp->getInstructionCounter() < target && execs++ < 4ull * _instructions))
					break;
				m_dsp->getExecPeripheralsFunc()(m_dsp.get());
				m_dsp->fastForward(1, cycles);
				continue;
			}
			m_dsp->exec();
		}
	}

	void Machine::process(const float* _in, float* _out, const size_t _frames)
	{
		auto toDsp = [](float _f) -> uint32_t
		{
			_f = std::clamp(_f, -1.0f, 0.9999999f);
			return static_cast<uint32_t>(static_cast<int32_t>(_f * 8388608.0f)) & 0xffffff;
		};
		auto fromDsp = [](uint32_t _w) -> float
		{
			const int32_t s = (_w & 0x800000) ? static_cast<int32_t>(_w | 0xff000000) : static_cast<int32_t>(_w);
			return static_cast<float>(s) / 8388608.0f;
		};

		for (size_t i = 0; i < _frames; ++i)
		{
			if (!m_dspRunning)
			{
				// the DSP is in reset or its boot ROM: only the 8051 runs, the outputs are silent
				m_in.clear();
				m_out.clear();
				runMcu(g_dspPerFrame);
				_out[2 * i] = _out[2 * i + 1] = 0.0f;
				continue;
			}

			m_in.push_back({toDsp(_in[2 * i]), toDsp(_in[2 * i + 1])});
			for (int guard = 0; m_out.empty() && m_dspRunning && guard < 64; ++guard)
				stepDsp(g_dspPerFrame / 2);

			std::array<uint32_t, 2> fr{0, 0};
			if (!m_out.empty()) { fr = m_out.front(); m_out.pop_front(); }
			_out[2 * i] = fromDsp(fr[0]);
			_out[2 * i + 1] = fromDsp(fr[1]);
		}
	}

	void Machine::run(const double _seconds)
	{
		const auto frames = static_cast<size_t>(_seconds * SampleRate);
		std::vector<float> in(2 * 256, 0.0f), out(2 * 256);
		for (size_t done = 0; done < frames; done += 256)
			process(in.data(), out.data(), std::min<size_t>(256, frames - done));
	}
}
