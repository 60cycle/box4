#pragma once
// The whole pedal: the original 8051 firmware on an MCS-51 core, wired to the DSP56364 (on the
// dsp56300 emulator), the serial ADC with the knobs and the footswitch ladder, the Microwire
// EEPROM, the 4-bit model switch and the LED shift register. Works for DL4, MM4 and FM4, which
// share the board design (see NOTES.md for the pin map).

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace mcs51 { class Cpu; }

namespace dsp56k
{
	class DSP;
	class Memory;
	class Peripherals56362;
	class PeripheralsNop;
	class DefaultMemoryValidator;
}

namespace dl4
{
	enum class Product { DL4, MM4, FM4 };

	struct Image
	{
		Product product = Product::DL4;
		std::string name;
		std::vector<uint8_t> bytes;
		uint32_t switchTable = 0;		// 16 x u16: rotary code → model
		uint8_t liveSettings = 0;		// idata: model, then the five knobs (value >> 2) heel down: as the effect runs with no pedal
		uint8_t toeSettings = 0;		// idata: the same, toe down
		uint8_t effectOn = 0;			// idata: 1 while a preset has the effect on (DL4: the mode byte 0x85)
	};

	// reads a 64 KB EPROM image and identifies it by SHA-256. Returns an error message on failure
	std::optional<std::string> loadImage(const std::string& _path, Image& _image);
	// the same for bytes already in memory; _image.bytes takes them over on success
	std::optional<std::string> identifyImage(std::vector<uint8_t> _bytes, Image& _image);

	class Machine
	{
	public:
		static constexpr uint32_t SampleRate = 46875;
		static constexpr int AdcChannels = 8;

		// ADC values for the footswitch ladder (channel 6): state → a value inside its range
		static constexpr uint8_t FootswitchReleased = 255;
		// Expression pedal input (channel 7). An empty jack reads 255 (the firmware takes value >> 2 = 63 for no pedal):
		// the effect plays the heel-down settings, and a knob that moves sets heel and toe alike. Anything lower is a
		// pedal, which the firmware scales by the lowest and highest readings seen since it was plugged in; pulling it
		// out copies the heel-down settings onto the toe-down ones. With a pedal a knob sets the heel-down setting
		// while the pedal is in its lower half, the toe-down one in its upper half (see dumps/NOTES.md)
		static constexpr int ExpressionAdc = 7;
		static constexpr uint8_t ExpressionNone = 255;
		static constexpr uint8_t ExpressionHeel = 0;
		static constexpr uint8_t ExpressionToe = 251;	// the highest reading that is still a pedal

		explicit Machine(const Image& _image);
		~Machine();

		// raw 8 bit ADC reading of a channel (the firmware keeps value >> 2)
		void setAdc(int _channel, uint8_t _value) { m_adc[_channel & 7] = _value; }
		uint8_t adc(int _channel) const { return m_adc[_channel & 7]; }

		// the model knob: by switch code (P1.4-7) or by model index through the firmware's table
		void setSwitchCode(int _code) { m_switchCode = _code & 15; }
		void setModel(int _model);

		// footswitch ladder state (0 = none, 1..10 as in the table at DL4 0x1EDC)
		void setFootswitchState(int _state);

		// stereo in, stereo out, interleaved floats at SampleRate
		void process(const float* _in, float* _out, size_t _frames);

		// run on silence
		void run(double _seconds);

		// Off: every turn of the DSP's waits is run, as the emulator does on its own. Several times slower and the
		// same to the bit, which is what a test compares
		void setSkipWaits(bool _skip) { m_skipWaits = _skip; }

		bool dspRunning() const { return m_dspRunning; }
		uint64_t mcuCycles() const;
		uint64_t dspInstructions() const;
		uint8_t mcuIram(uint8_t _a) const;
		// the settings the firmware runs with: what a preset loaded, or the panel once a control moved
		struct Settings { int model; std::array<uint8_t, 5> knobs; };	// knobs 0..63 in panel order
		Settings liveSettings() const;
		Settings toeSettings() const;		// the toe-down settings, which a pedal blends the others into
		// outputs of the addressable latch (LEDs, bypass switching), bit n = output n
		uint32_t leds() const { return m_leds; }
		// preset LEDs A/B/C are latch outputs 3/2/1, the tap LED (MM4, FM4: preset D) output 0. They can't tell whether the effect is on:
		// once a knob moves away from the preset, the firmware blinks its LED off for ~150 ms every 2 s. Off: the
		// pedal passes the dry signal around the DSP
		bool effectEngaged() const;
		// the DL4's Loop Sampler: always engaged, and the LEDs of A, B and C show the loop's state, not a preset
		bool inLooper() const;
		uint32_t peekX(uint32_t _a) const;
		uint32_t dspPc() const;
		uint16_t mcuPc() const;

		std::array<uint16_t, 64>& eeprom() { return m_eeprom; }

		// count of SPI words the 8051 sent the DSP, for diagnostics
		uint64_t wordsToDsp() const { return m_wordsToDsp; }

	private:
		uint8_t externalPins(int _port);
		void latchWritten(int _port, uint8_t _latch);
		void sckRise();
		void dspWordReceived(uint32_t _w);
		void eepromBit(bool _di);
		bool hreqHigh() const;
		Settings settingsAt(uint8_t _a) const;

		void syncMcu();
		// the DSP waits for the next word of a command: the 8051 runs ahead of it until it has sent the word
		void runMcuAhead();
		void runMcu(int64_t _dspInstructions);
		void stepDsp(uint32_t _instructions);
		// turns of the wait the DSP is in that can be counted without being run, and which wait: 0 main program, 1 command
		uint64_t waitingInstructions(int& _kind) const;

		Image m_image;
		std::unique_ptr<mcs51::Cpu> m_mcu;

		std::unique_ptr<dsp56k::DefaultMemoryValidator> m_validator;
		std::unique_ptr<dsp56k::Peripherals56362> m_periphX;
		std::unique_ptr<dsp56k::PeripheralsNop> m_periphY;
		std::unique_ptr<dsp56k::Memory> m_mem;
		std::unique_ptr<dsp56k::DSP> m_dsp;

		// clock coupling: DSP instructions not yet matched by 8051 machine cycles
		bool m_skipWaits = true;
		std::array<uint32_t, 2> m_waitCycles{};		// clock cycles of one turn of each wait, 0 = not seen yet
		int64_t m_mcuBudget = 0;
		uint64_t m_lastDspInstr = 0;
		bool m_inPoll = false;
		mutable bool m_hostQuery = false;
		bool m_inSync = false;

		// port latches as last written
		uint8_t m_p1 = 0xff, m_p3 = 0xff;

		// DSP: boot ROM loader state, SPI shift
		bool m_dspRunning = false;
		int m_bootIndex = 0;
		uint32_t m_bootCount = 0, m_bootAddr = 0;
		std::vector<uint32_t> m_bootWords;
		int m_dspBits = 0;
		uint32_t m_dspShiftIn = 0, m_dspShiftOut = 0;
		bool m_dspMiso = true;
		uint64_t m_wordsToDsp = 0;
		uint64_t m_hreqEvents = 0;		// words to the DSP and resets of it: what the 8051 can do to its HREQ line

		// ADC
		std::array<uint8_t, AdcChannels> m_adc{};
		int m_adcEdges = 0;
		int m_adcChannel = 0;
		bool m_adcMiso = true;

		// EEPROM 93C46, 64 x 16
		std::array<uint16_t, 64> m_eeprom{};
		enum class EeState { Start, Command, Read, Write, WriteAll } m_eeState = EeState::Start;
		int m_eeBits = 0;
		uint32_t m_eeShift = 0;
		int m_eeAddr = 0;
		bool m_eeWriteEnabled = false;
		bool m_eeMiso = true;

		// LEDs and switching: 8 outputs of an addressable latch
		uint32_t m_leds = 0;

		int m_switchCode = 0;

		// audio: the frames between process() and the DSP's audio port, a frame or two at a time. A queue that keeps its
		// memory: std::deque took a block of memory and gave one back every 64 frames, on the audio thread
		class FrameQueue
		{
		public:
			using Frame = std::array<uint32_t, 2>;

			bool empty() const { return m_size == 0; }
			void clear() { m_first = m_size = 0; }
			const Frame& front() const { return m_frames[m_first]; }
			void pop_front() { m_first = (m_first + 1) & (m_frames.size() - 1); --m_size; }
			void push_back(const Frame& _frame)
			{
				if (m_size == m_frames.size())
					grow();
				m_frames[(m_first + m_size) & (m_frames.size() - 1)] = _frame;
				++m_size;
			}

		private:
			// only if the DSP stops taking or giving frames while it runs: nothing is dropped, as before
			void grow()
			{
				std::vector<Frame> frames(m_frames.size() * 2);
				for (size_t i = 0; i < m_size; ++i)
					frames[i] = m_frames[(m_first + i) & (m_frames.size() - 1)];
				m_frames.swap(frames);
				m_first = 0;
			}

			std::vector<Frame> m_frames = std::vector<Frame>(64);	// a power of two
			size_t m_first = 0, m_size = 0;
		};
		FrameQueue m_in, m_out;
	};
}
