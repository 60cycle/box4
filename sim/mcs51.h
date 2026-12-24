#pragma once
// MCS-51 (8051/8052) instruction set core, enough to run the Keil RTX-51 Tiny firmware of the
// DL4 family controllers: 64 KB external code, 256 bytes of internal RAM, timers 0/1, five
// interrupt sources (only timer 0 is used by these firmwares). Port pins are wired through callbacks.

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

namespace mcs51
{
	class Cpu
	{
	public:
		// level of the port's pins as driven by the outside world (1 = released / pulled up)
		using ExternalPins = std::function<uint8_t(int _port)>;
		// pins an outside push-pull output drives harder than the port's own pull-down: they read the outside
		// level even where the latch holds 0 (a mask, 1 = overridden)
		using DrivenPins = std::function<uint8_t(int _port)>;
		// a port latch was written (any instruction that writes P0..P3)
		using LatchWritten = std::function<void(int _port, uint8_t _latch)>;

		explicit Cpu(std::vector<uint8_t> _code);

		void reset();

		// one instruction (or an interrupt entry), returns the machine cycles it took
		int step();

		uint64_t cycles() const { return m_cycles; }
		uint16_t pc() const { return m_pc; }

		void setExternalPins(ExternalPins&& _f) { m_extPins = std::move(_f); }
		void setDrivenPins(DrivenPins&& _f) { m_drivenPins = std::move(_f); }
		void setLatchWritten(LatchWritten&& _f) { m_latchWritten = std::move(_f); }

		uint8_t iram(uint8_t _a) const { return m_iram[_a]; }
		void setIram(uint8_t _a, uint8_t _v) { m_iram[_a] = _v; }
		uint8_t latch(int _port) const { return m_sfr[portSfr(_port) - 0x80]; }

	private:
		enum Sfr : uint8_t
		{
			P0 = 0x80, SP = 0x81, DPL = 0x82, DPH = 0x83, PCON = 0x87, TCON = 0x88, TMOD = 0x89,
			TL0 = 0x8a, TL1 = 0x8b, TH0 = 0x8c, TH1 = 0x8d, P1 = 0x90, SCON = 0x98, SBUF = 0x99,
			P2 = 0xa0, IE = 0xa8, P3 = 0xb0, IP = 0xb8, T2CON = 0xc8, PSW = 0xd0, ACC = 0xe0, B = 0xf0
		};

		static uint8_t portSfr(int _port) { return static_cast<uint8_t>(0x80 + 0x10 * _port); }
		static int sfrPort(uint8_t _a) { return (_a & 0x0f) == 0 && _a >= 0x80 && _a <= 0xb0 ? (_a - 0x80) >> 4 : -1; }

		uint8_t code(uint16_t _a) const { return m_code[_a]; }
		uint8_t fetch() { return m_code[m_pc++]; }

		uint8_t& acc() { return m_sfr[ACC - 0x80]; }
		uint8_t& psw() { return m_sfr[PSW - 0x80]; }
		uint8_t& sfr(uint8_t _a) { return m_sfr[_a - 0x80]; }

		bool cy() const { return m_sfr[PSW - 0x80] & 0x80; }
		void setCy(bool _c) { psw() = static_cast<uint8_t>((psw() & 0x7f) | (_c ? 0x80 : 0)); }
		void setAc(bool _c) { psw() = static_cast<uint8_t>((psw() & 0xbf) | (_c ? 0x40 : 0)); }
		void setOv(bool _c) { psw() = static_cast<uint8_t>((psw() & 0xfb) | (_c ? 0x04 : 0)); }

		uint8_t regAddr(int _n) { return static_cast<uint8_t>((psw() & 0x18) + _n); }
		uint8_t& reg(int _n) { return m_iram[regAddr(_n)]; }

		// direct addressing: below 0x80 internal RAM, above it the SFRs. _rmw: read-modify-write instructions
		// read a port's latch, all others its pins
		uint8_t readDirect(uint8_t _a, bool _rmw = false);
		void writeDirect(uint8_t _a, uint8_t _v);

		bool readBit(uint8_t _bit, bool _rmw = false);
		void writeBit(uint8_t _bit, bool _v);

		uint16_t dptr() const { return static_cast<uint16_t>(m_sfr[DPH - 0x80] << 8 | m_sfr[DPL - 0x80]); }
		void setDptr(uint16_t _v) { m_sfr[DPH - 0x80] = static_cast<uint8_t>(_v >> 8); m_sfr[DPL - 0x80] = static_cast<uint8_t>(_v); }

		void push(uint8_t _v) { m_iram[++sfr(SP)] = _v; }
		uint8_t pop() { return m_iram[sfr(SP)--]; }

		void add(uint8_t _v, bool _carry);
		void subb(uint8_t _v);
		void jumpRel(int8_t _rel) { m_pc = static_cast<uint16_t>(m_pc + _rel); }

		uint8_t& indirect(int _i) { return m_iram[reg(_i)]; }
		uint16_t ajmpTarget(uint8_t _op, uint8_t _lo) const { return static_cast<uint16_t>((m_pc & 0xf800) | ((_op & 0xe0) << 3) | _lo); }

		// TCON, TMOD, TL0, TL1, TH0, TH1: what the timers count in and what they count by
		static bool timerSfr(uint8_t _a) { return _a >= TCON && _a <= TH1; }
		void timersSync();
		void timersSchedule();
		bool interrupts();

		std::vector<uint8_t> m_code;
		std::array<uint8_t, 256> m_iram{};
		std::array<uint8_t, 128> m_sfr{};
		std::vector<uint8_t> m_xram;

		uint16_t m_pc = 0;
		uint64_t m_cycles = 0;
		uint64_t m_timerSync = 0;			// the timer registers are counted up to this machine cycle
		uint64_t m_timerEvent = ~0ull;		// the machine cycle at which a running timer overflows next
		int m_inService = -1;			// priority level being served, -1 none
		std::array<int, 2> m_serviceStack{-1, -1};
		int m_serviceDepth = 0;

		ExternalPins m_extPins;
		DrivenPins m_drivenPins;
		LatchWritten m_latchWritten;
	};
}
