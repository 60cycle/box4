#include "mcs51.h"

#include <algorithm>

namespace mcs51
{
	namespace
	{
		// machine cycles per opcode, from the MCS-51 instruction set tables
		constexpr uint8_t g_cycles[256] =
		{
		//	0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f
			1, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,	// 0
			2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,	// 1
			2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,	// 2
			2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,	// 3
			2, 2, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,	// 4
			2, 2, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,	// 5
			2, 2, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,	// 6
			2, 2, 2, 2, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,	// 7
			2, 2, 2, 2, 4, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,	// 8
			2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,	// 9
			2, 2, 1, 2, 4, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,	// a
			2, 2, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,	// b
			2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,	// c
			2, 2, 1, 1, 1, 2, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2,	// d
			2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,	// e
			2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,	// f
		};
	}

	Cpu::Cpu(std::vector<uint8_t> _code) : m_code(std::move(_code)), m_xram(65536, 0)
	{
		m_code.resize(65536, 0xff);
		reset();
	}

	void Cpu::reset()
	{
		m_sfr.fill(0);
		sfr(SP) = 0x07;
		sfr(P0) = sfr(P1) = sfr(P2) = sfr(P3) = 0xff;
		m_pc = 0;
		m_inService = -1;
		m_serviceDepth = 0;
		m_timerSync = m_cycles;
		m_timerEvent = ~0ull;
		for (int p = 0; p < 4; ++p)
			if (m_latchWritten) m_latchWritten(p, 0xff);
	}

	uint8_t Cpu::readDirect(const uint8_t _a, const bool _rmw)
	{
		if (_a < 0x80)
			return m_iram[_a];
		if (_a == PSW)
		{
			// P: parity of the accumulator, kept up to date on read
			uint8_t a = acc(), p = 0;
			while (a) { p ^= a & 1; a >>= 1; }
			psw() = static_cast<uint8_t>((psw() & 0xfe) | p);
		}
		const int port = sfrPort(_a);
		if (port >= 0 && !_rmw)
		{
			const uint8_t ext = m_extPins ? m_extPins(port) : 0xff;
			const uint8_t driven = m_drivenPins ? m_drivenPins(port) : 0;
			return static_cast<uint8_t>((sfr(_a) | driven) & ext);
		}
		if (timerSfr(_a))
			timersSync();
		return sfr(_a);
	}

	void Cpu::writeDirect(const uint8_t _a, const uint8_t _v)
	{
		if (_a < 0x80)
		{
			m_iram[_a] = _v;
			return;
		}
		if (timerSfr(_a))
		{
			// the timers have counted up to here with what they had, and count on from here with what is written
			timersSync();
			sfr(_a) = _v;
			timersSchedule();
			return;
		}
		sfr(_a) = _v;
		const int port = sfrPort(_a);
		if (port >= 0 && m_latchWritten)
			m_latchWritten(port, _v);
	}

	bool Cpu::readBit(const uint8_t _bit, const bool _rmw)
	{
		const uint8_t a = _bit < 0x80 ? static_cast<uint8_t>(0x20 + (_bit >> 3)) : static_cast<uint8_t>(_bit & 0xf8);
		return (readDirect(a, _rmw) >> (_bit & 7)) & 1;
	}

	void Cpu::writeBit(const uint8_t _bit, const bool _v)
	{
		const uint8_t a = _bit < 0x80 ? static_cast<uint8_t>(0x20 + (_bit >> 3)) : static_cast<uint8_t>(_bit & 0xf8);
		const uint8_t m = static_cast<uint8_t>(1 << (_bit & 7));
		const uint8_t old = readDirect(a, true);
		writeDirect(a, static_cast<uint8_t>(_v ? (old | m) : (old & ~m)));
	}

	void Cpu::add(const uint8_t _v, const bool _carry)
	{
		const int a = acc(), c = _carry ? 1 : 0;
		const int r = a + _v + c;
		setCy(r > 0xff);
		setAc(((a & 0xf) + (_v & 0xf) + c) > 0xf);
		setOv((~(a ^ _v) & (a ^ r) & 0x80) != 0);
		acc() = static_cast<uint8_t>(r);
	}

	void Cpu::subb(const uint8_t _v)
	{
		const int a = acc(), c = cy() ? 1 : 0;
		const int r = a - _v - c;
		setCy(r < 0);
		setAc(((a & 0xf) - (_v & 0xf) - c) < 0);
		setOv(((a ^ _v) & (a ^ r) & 0x80) != 0);
		acc() = static_cast<uint8_t>(r);
	}

	/*	The timers count machine cycles. They are not counted after each instruction: the registers stay as they are
		until an instruction reads or writes one of them, or until the cycle at which a running timer overflows, and are
		then brought up to the cycle count in one go. Each of these moments sees what counting one by one gives.
	*/
	void Cpu::timersSync()
	{
		const uint64_t n = m_cycles - m_timerSync;
		m_timerSync = m_cycles;
		if (n)
		{
			const uint8_t tmod = sfr(TMOD);
			for (int t = 0; t < 2; ++t)
			{
				if (!(sfr(TCON) & (t ? 0x40 : 0x10)))	// TR0 / TR1
					continue;
				uint8_t& tl = sfr(t ? TL1 : TL0);
				uint8_t& th = sfr(t ? TH1 : TH0);
				const uint8_t tf = t ? 0x80 : 0x20;
				switch ((tmod >> (4 * t)) & 3)
				{
				case 0:
					{
						// 13 bit: TL counts 0..31
						const uint64_t v = (static_cast<uint64_t>(th) << 5 | (tl & 0x1f)) + n;
						if (v > 0x1fff) sfr(TCON) |= tf;
						tl = static_cast<uint8_t>(v & 0x1f);
						th = static_cast<uint8_t>(v >> 5);
						break;
					}
				case 1:
					{
						const uint64_t v = (static_cast<uint64_t>(th) << 8 | tl) + n;
						if (v > 0xffff) sfr(TCON) |= tf;
						tl = static_cast<uint8_t>(v);
						th = static_cast<uint8_t>(v >> 8);
						break;
					}
				case 2:
					{
						// 8 bit, TL starts again at TH
						const uint64_t first = 0x100u - tl;
						if (n < first)
						{
							tl = static_cast<uint8_t>(tl + n);
						}
						else
						{
							sfr(TCON) |= tf;
							tl = static_cast<uint8_t>(th + (n - first) % (0x100u - th));
						}
						break;
					}
				default:
					break;
				}
			}
		}
		timersSchedule();
	}

	void Cpu::timersSchedule()
	{
		// from registers that are counted up to m_timerSync
		const uint8_t tmod = sfr(TMOD), tcon = sfr(TCON);
		uint64_t counts = ~0ull;
		for (int t = 0; t < 2; ++t)
		{
			if (!(tcon & (t ? 0x40 : 0x10)))
				continue;
			const uint32_t tl = sfr(t ? TL1 : TL0), th = sfr(t ? TH1 : TH0);
			switch ((tmod >> (4 * t)) & 3)
			{
			case 0: counts = std::min<uint64_t>(counts, 0x2000u - (th << 5 | (tl & 0x1f))); break;
			case 1: counts = std::min<uint64_t>(counts, 0x10000u - (th << 8 | tl)); break;
			case 2: counts = std::min<uint64_t>(counts, 0x100u - tl); break;
			default: break;
			}
		}
		m_timerEvent = counts == ~0ull ? ~0ull : m_timerSync + counts;
	}

	bool Cpu::interrupts()
	{
		const uint8_t ie = sfr(IE);
		if (!(ie & 0x80))
			return false;
		const uint8_t tcon = sfr(TCON);
		// Nothing asks (IE0, TF0, IE1, TF1), which is the case before nearly every instruction: the table below
		// was built and gone through each time
		if (!(tcon & 0xaa))
			return false;
		// the request flag in TCON (cleared on vectoring: timers and edge triggered inputs), the enable bit in IE and
		// IP, the vector
		struct Src { uint8_t flag; uint8_t enable; uint16_t vector; };
		static constexpr Src srcs[] =
		{
			{0x02, 0x01, 0x03},	// IE0
			{0x20, 0x02, 0x0b},	// TF0
			{0x08, 0x04, 0x13},	// IE1
			{0x80, 0x08, 0x1b},	// TF1
		};
		for (int level = 1; level >= 0; --level)
		{
			if (m_inService >= level)
				break;
			for (int i = 0; i < 4; ++i)
			{
				const auto& s = srcs[i];
				const int prio = (sfr(IP) & s.enable) ? 1 : 0;
				if (prio != level || !(tcon & s.flag) || !(ie & s.enable))
					continue;
				sfr(TCON) &= static_cast<uint8_t>(~s.flag);
				push(static_cast<uint8_t>(m_pc));
				push(static_cast<uint8_t>(m_pc >> 8));
				m_serviceStack[m_serviceDepth++ & 1] = m_inService;
				m_inService = level;
				m_pc = s.vector;
				return true;
			}
		}
		return false;
	}

// the eight opcodes of a row that name a register, R0..R7 in their low three bits
#define MCS51_RN(_row) \
	case _row + 0x08: case _row + 0x09: case _row + 0x0a: case _row + 0x0b: \
	case _row + 0x0c: case _row + 0x0d: case _row + 0x0e: case _row + 0x0f
// a row of the arithmetic and logic operations on A, by operand: #imm, direct, @R0/@R1, R0..R7
#define MCS51_ALU(_row, _do) \
	case _row + 0x04: { const uint8_t v = fetch(); _do; break; } \
	case _row + 0x05: { const uint8_t v = readDirect(fetch()); _do; break; } \
	case _row + 0x06: case _row + 0x07: { const uint8_t v = indirect(op & 1); _do; break; } \
	MCS51_RN(_row): { const uint8_t v = reg(op & 7); _do; break; }

	int Cpu::step()
	{
		// a running timer has overflowed: its flag has to be there for the interrupt test
		if (m_cycles >= m_timerEvent)
			timersSync();

		if (interrupts())
		{
			m_cycles += 2;
			return 2;
		}

		const uint8_t op = fetch();
		const int cyc = g_cycles[op];

		switch (op)
		{
		case 0x00: break;	// NOP
		case 0x01: case 0x21: case 0x41: case 0x61: case 0x81: case 0xa1: case 0xc1: case 0xe1:
			{ const uint8_t a = fetch(); m_pc = ajmpTarget(op, a); break; }
		case 0x11: case 0x31: case 0x51: case 0x71: case 0x91: case 0xb1: case 0xd1: case 0xf1:
			{ const uint8_t a = fetch(); push(static_cast<uint8_t>(m_pc)); push(static_cast<uint8_t>(m_pc >> 8)); m_pc = ajmpTarget(op, a); break; }
		case 0x02: { const uint8_t h = fetch(), l = fetch(); m_pc = static_cast<uint16_t>(h << 8 | l); break; }
		case 0x12: { const uint8_t h = fetch(), l = fetch(); push(static_cast<uint8_t>(m_pc)); push(static_cast<uint8_t>(m_pc >> 8)); m_pc = static_cast<uint16_t>(h << 8 | l); break; }
		case 0x22: { const uint8_t h = pop(), l = pop(); m_pc = static_cast<uint16_t>(h << 8 | l); break; }
		case 0x32:
			{
				const uint8_t h = pop(), l = pop(); m_pc = static_cast<uint16_t>(h << 8 | l);
				m_inService = m_serviceDepth > 0 ? m_serviceStack[--m_serviceDepth & 1] : -1;
				break;
			}
		case 0x03: acc() = static_cast<uint8_t>(acc() >> 1 | acc() << 7); break;	// RR
		case 0x13: { const bool c = acc() & 1; acc() = static_cast<uint8_t>(acc() >> 1 | (cy() ? 0x80 : 0)); setCy(c); break; }	// RRC
		case 0x23: acc() = static_cast<uint8_t>(acc() << 1 | acc() >> 7); break;	// RL
		case 0x33: { const bool c = acc() & 0x80; acc() = static_cast<uint8_t>(acc() << 1 | (cy() ? 1 : 0)); setCy(c); break; }	// RLC

		case 0x04: ++acc(); break;
		case 0x05: { const uint8_t a = fetch(); writeDirect(a, static_cast<uint8_t>(readDirect(a, true) + 1)); break; }
		case 0x06: ++indirect(0); break;
		case 0x07: ++indirect(1); break;
		case 0x14: --acc(); break;
		case 0x15: { const uint8_t a = fetch(); writeDirect(a, static_cast<uint8_t>(readDirect(a, true) - 1)); break; }
		case 0x16: --indirect(0); break;
		case 0x17: --indirect(1); break;

		case 0x10: { const uint8_t b = fetch(); const auto rel = static_cast<int8_t>(fetch()); if (readBit(b, true)) { writeBit(b, false); jumpRel(rel); } break; }	// JBC
		case 0x20: { const uint8_t b = fetch(); const auto rel = static_cast<int8_t>(fetch()); if (readBit(b)) jumpRel(rel); break; }	// JB
		case 0x30: { const uint8_t b = fetch(); const auto rel = static_cast<int8_t>(fetch()); if (!readBit(b)) jumpRel(rel); break; }	// JNB
		case 0x40: { const auto rel = static_cast<int8_t>(fetch()); if (cy()) jumpRel(rel); break; }
		case 0x50: { const auto rel = static_cast<int8_t>(fetch()); if (!cy()) jumpRel(rel); break; }
		case 0x60: { const auto rel = static_cast<int8_t>(fetch()); if (!acc()) jumpRel(rel); break; }
		case 0x70: { const auto rel = static_cast<int8_t>(fetch()); if (acc()) jumpRel(rel); break; }
		case 0x80: { const auto rel = static_cast<int8_t>(fetch()); jumpRel(rel); break; }
		case 0x73: m_pc = static_cast<uint16_t>(dptr() + acc()); break;	// JMP @A+DPTR

		case 0x42: { const uint8_t a = fetch(); writeDirect(a, readDirect(a, true) | acc()); break; }
		case 0x43: { const uint8_t a = fetch(); const uint8_t v = fetch(); writeDirect(a, readDirect(a, true) | v); break; }
		case 0x52: { const uint8_t a = fetch(); writeDirect(a, readDirect(a, true) & acc()); break; }
		case 0x53: { const uint8_t a = fetch(); const uint8_t v = fetch(); writeDirect(a, readDirect(a, true) & v); break; }
		case 0x62: { const uint8_t a = fetch(); writeDirect(a, readDirect(a, true) ^ acc()); break; }
		case 0x63: { const uint8_t a = fetch(); const uint8_t v = fetch(); writeDirect(a, readDirect(a, true) ^ v); break; }

		case 0x72: { const uint8_t b = fetch(); setCy(cy() || readBit(b)); break; }		// ORL C,bit
		case 0xa0: { const uint8_t b = fetch(); setCy(cy() || !readBit(b)); break; }	// ORL C,/bit
		case 0x82: { const uint8_t b = fetch(); setCy(cy() && readBit(b)); break; }		// ANL C,bit
		case 0xb0: { const uint8_t b = fetch(); setCy(cy() && !readBit(b)); break; }	// ANL C,/bit

		case 0x74: acc() = fetch(); break;
		case 0x75: { const uint8_t a = fetch(); writeDirect(a, fetch()); break; }
		case 0x76: indirect(0) = fetch(); break;
		case 0x77: indirect(1) = fetch(); break;

		case 0x83: { const uint16_t base = m_pc; acc() = code(static_cast<uint16_t>(base + acc())); break; }	// MOVC A,@A+PC
		case 0x93: acc() = code(static_cast<uint16_t>(dptr() + acc())); break;						// MOVC A,@A+DPTR
		case 0x84:	// DIV AB
			{
				const uint8_t b = sfr(B);
				setCy(false);
				if (!b) { setOv(true); break; }
				const uint8_t a = acc();
				acc() = static_cast<uint8_t>(a / b); sfr(B) = static_cast<uint8_t>(a % b); setOv(false);
				break;
			}
		case 0xa4:	// MUL AB
			{
				const unsigned r = acc() * sfr(B);
				acc() = static_cast<uint8_t>(r); sfr(B) = static_cast<uint8_t>(r >> 8);
				setCy(false); setOv(r > 0xff);
				break;
			}
		case 0x85: { const uint8_t src = fetch(); const uint8_t dst = fetch(); writeDirect(dst, readDirect(src)); break; }	// MOV dir,dir (src first)
		case 0x86: { const uint8_t a = fetch(); writeDirect(a, indirect(0)); break; }
		case 0x87: { const uint8_t a = fetch(); writeDirect(a, indirect(1)); break; }
		case 0x90: { const uint8_t h = fetch(), l = fetch(); setDptr(static_cast<uint16_t>(h << 8 | l)); break; }
		case 0x92: { const uint8_t b = fetch(); writeBit(b, cy()); break; }	// MOV bit,C
		case 0xa2: { const uint8_t b = fetch(); setCy(readBit(b)); break; }	// MOV C,bit
		case 0xa3: setDptr(static_cast<uint16_t>(dptr() + 1)); break;
		case 0xa5: break;	// reserved
		case 0xa6: indirect(0) = readDirect(fetch()); break;
		case 0xa7: indirect(1) = readDirect(fetch()); break;
		case 0xb2: { const uint8_t b = fetch(); writeBit(b, !readBit(b, true)); break; }	// CPL bit
		case 0xb3: setCy(!cy()); break;
		case 0xc2: { const uint8_t b = fetch(); writeBit(b, false); break; }
		case 0xc3: setCy(false); break;
		case 0xd2: { const uint8_t b = fetch(); writeBit(b, true); break; }
		case 0xd3: setCy(true); break;

		case 0xb4: case 0xb5: case 0xb6: case 0xb7:	// CJNE A,#/A,dir/@Ri,#
			{
				uint8_t x, y;
				if (op == 0xb4) { x = acc(); y = fetch(); }
				else if (op == 0xb5) { x = acc(); y = readDirect(fetch()); }
				else { x = indirect(op & 1); y = fetch(); }
				const auto rel = static_cast<int8_t>(fetch());
				setCy(x < y);
				if (x != y) jumpRel(rel);
				break;
			}
		case 0xc0: push(readDirect(fetch())); break;
		case 0xd0: { const uint8_t a = fetch(); const uint8_t v = pop(); writeDirect(a, v); break; }
		case 0xc4: acc() = static_cast<uint8_t>(acc() << 4 | acc() >> 4); break;
		case 0xc5: { const uint8_t a = fetch(); const uint8_t v = readDirect(a, true); writeDirect(a, acc()); acc() = v; break; }
		case 0xc6: case 0xc7: { auto& m = indirect(op & 1); std::swap(m, acc()); break; }
		case 0xd4:	// DA A
			{
				unsigned a = acc();
				bool c = cy();
				if ((a & 0x0f) > 9 || (psw() & 0x40)) { a += 6; if (a > 0xff) c = true; }
				if (((a >> 4) & 0x0f) > 9 || c) { a += 0x60; c = true; }
				acc() = static_cast<uint8_t>(a);
				setCy(c || a > 0xff);
				break;
			}
		case 0xd5: { const uint8_t a = fetch(); const auto rel = static_cast<int8_t>(fetch()); const uint8_t v = static_cast<uint8_t>(readDirect(a, true) - 1); writeDirect(a, v); if (v) jumpRel(rel); break; }
		case 0xd6: case 0xd7: { auto& m = indirect(op & 1); const uint8_t a = acc(); acc() = static_cast<uint8_t>((a & 0xf0) | (m & 0x0f)); m = static_cast<uint8_t>((m & 0xf0) | (a & 0x0f)); break; }
		case 0xe0: acc() = m_xram[dptr()]; break;
		case 0xe2: case 0xe3: acc() = m_xram[static_cast<uint16_t>(sfr(P2) << 8 | reg(op & 1))]; break;
		case 0xf0: m_xram[dptr()] = acc(); break;
		case 0xf2: case 0xf3: m_xram[static_cast<uint16_t>(sfr(P2) << 8 | reg(op & 1))] = acc(); break;
		case 0xe4: acc() = 0; break;
		case 0xe5: acc() = readDirect(fetch()); break;
		case 0xe6: case 0xe7: acc() = indirect(op & 1); break;
		case 0xf4: acc() = static_cast<uint8_t>(~acc()); break;
		case 0xf5: writeDirect(fetch(), acc()); break;
		case 0xf6: case 0xf7: indirect(op & 1) = acc(); break;

		MCS51_RN(0x00): ++reg(op & 7); break;				// INC Rn
		MCS51_RN(0x10): --reg(op & 7); break;				// DEC Rn
		MCS51_ALU(0x20, add(v, false))						// ADD
		MCS51_ALU(0x30, add(v, cy()))						// ADDC
		MCS51_ALU(0x40, acc() |= v)							// ORL A,x
		MCS51_ALU(0x50, acc() &= v)							// ANL A,x
		MCS51_ALU(0x60, acc() ^= v)							// XRL A,x
		MCS51_RN(0x70): reg(op & 7) = fetch(); break;		// MOV Rn,#
		MCS51_RN(0x80): writeDirect(fetch(), reg(op & 7)); break;	// MOV dir,Rn
		MCS51_ALU(0x90, subb(v))							// SUBB
		MCS51_RN(0xa0): reg(op & 7) = readDirect(fetch()); break;	// MOV Rn,dir
		MCS51_RN(0xb0):										// CJNE Rn,#
			{
				const uint8_t x = reg(op & 7), y = fetch();
				const auto rel = static_cast<int8_t>(fetch());
				setCy(x < y);
				if (x != y) jumpRel(rel);
				break;
			}
		MCS51_RN(0xc0): std::swap(reg(op & 7), acc()); break;	// XCH A,Rn
		MCS51_RN(0xd0): { const auto rel = static_cast<int8_t>(fetch()); if (--reg(op & 7)) jumpRel(rel); break; }	// DJNZ Rn
		MCS51_RN(0xe0): acc() = reg(op & 7); break;			// MOV A,Rn
		MCS51_RN(0xf0): reg(op & 7) = acc(); break;			// MOV Rn,A
		}

		m_cycles += cyc;
		return cyc;
	}

#undef MCS51_ALU
#undef MCS51_RN
}
