# Performance log

Branch `perf/refactor`, started from `efc0964` (v0.5.0). Every attempt is listed here, kept or not, with the
numbers it was judged on. Priorities, in this order: CPU time per second of audio (average, worst block), memory
taken on the audio thread and memory in all, load time, binary size.

## Method

- **Correctness**: `fw4test ~/.config/Box4/roms` passes (exit 0, 65 checks), and the lines of
  `plugin/test/renders.sha256` stay as they are: `tools/bench.py render` compares the 13 lines of the fixed renders
  (the three pedals on their own with what they play, show and keep, and four renders through the plugin at other
  rates and block sizes), and every benchmark run compares the 6 hashes of what it played. The reference was
  written from the unchanged tree; three runs of it gave the same hashes, at different processors. Three of the 13
  lines (`-clocks`) are the instruction counts the emulation stopped at, apart from what is heard and shown since
  attempt 1 moved one of them (see there): they are compared and reported, and each build's full output was also
  compared with the build before it, clocks included.
- **Beside the benchmark** (scratch tools, not in the repository): a harness around `dl4::Machine` alone that reads
  the instruction counter around each part of the loop, for exact counts per audio frame; a tool that changes
  models back to back and prints the time, cycles and page faults of the heaviest blocks; for the rewrites of the
  8051 core (10 and 11) a fuzzer that runs the old and the new core side by side on random code and pins and
  compares the cycle count, the PC, the registers, both RAMs and the pins after each instruction (60 million
  instructions, all 256 opcodes, every timer mode). They found things and told how large a change could be; no change was kept on them.
- **Profiles** (`perf record`, cycles, user mode): samples pile up on the instruction after a return from generated
  code and on loads that follow stores, so shares of single functions are rough. Counts came from the harness and
  decisions from the benchmark.
- **Benchmark**: `tools/bench.py ab OLD NEW -n 7 --cpu 6`: 7 runs of each build by turns, each run 114 s of audio
  through `Fw4Processor::processBlock` at 48 kHz in blocks of 64 (three units, 16 models each, knobs, presets,
  pedal, unit change, then 15 project loads). A build is the folder `plugin/build-perf/bench`, copied to
  `plugin/build-perf/variants/NAME` when it is kept.
- **The number a change is judged on**: "quiet" CPU time, the sum of every block's least time over the 7 runs, in
  ms per second of audio. Quiet cycles are looked at beside it, and the instruction count, which is the same in
  every run to five digits.
- **Machine**: Ryzen 7 7700X, Linux 7.0, GCC 15.2, `-O3`, a desktop that is in use (other builds and benchmarks ran
  the whole time). Only Linux was built and measured.

### Noise floor

Unchanged build against itself, 7 runs each by turns:

| | median of the runs | quiet ms/s | quiet cycles/s | quiet worst block |
|---|---|---|---|---|
| no guard, session 1 | +6.00 % | +0.62 % | | −2.26 % |
| guard, session 1 | −0.20 % | −0.18 % | +0.32 % | +0.75 % |
| guard, session 2 | −0.82 % | −0.06 % | −0.14 % | −0.07 % |

Without the guard the runs of one build spread over 17 % (81 to 97 ms/s) at the same instruction count: whatever
the scheduler put on the core's other hardware thread slowed a run by up to 40 % (measured: 62 ms/s with that
thread idle, 94 ms/s with it busy). The guard (a program that only waits, tied to that thread) costs a constant
fifth, and the runs then spread over 5 %, which is the clock rate following the load of the other cores. Between
sessions the quiet time still moves by about 1 % (98.9 to 99.9 ms/s), so builds are only compared within one
session.

Floors used, from the largest differences seen with the guard, rounded up:

| metric | floor |
|---|---|
| quiet ms/s, all | 0.5 % |
| quiet ms/s of one class with 16 s or more of audio (a model playing, model changes) | 0.5 % |
| quiet ms/s of the short classes (project load, knobs, presets, pedal, unit change) | 1.5 % |
| quiet worst block | 1 % |
| load time (quiet CPU ms) | 3 % |
| allocations, binary size | exact |

A change is kept when the metric it aims at gains more than its floor and no metric of a higher priority loses
more than its floor. Anything else is reverted.

Learned on the way, and applied from the attempt named:

- time and cycles are read together, and a comparison is run again when they disagree or the result is near the
  floor (from 7);
- the time to `dlopen` a library is only compared by turns, 41 times each: single sessions gave 1.7 to 3.0 ms for
  the same file (from 9);
- the worst block is read in cycles as well as in µs: its time contains the kernel's (page faults), its cycles do
  not (from 11);
- **where the linker puts the code moves the time by up to 2 %** at the same instruction count, which the floors
  above do not contain, since they come from one build run twice. A change in time without a change in
  instructions is not counted as the change's (from 14, see there and 16).

## Baseline (unchanged build, guard on cpu 14, benchmark on cpu 6)

| | |
|---|---|
| CPU ms per s of audio, quiet | 98.9 to 99.9 (four sets of 7 runs) |
| CPU ms per s of audio, median of the runs | 103.0 to 105.0 |
| the same without the guard, quiet | 80.3 to 80.8 |
| a model playing (16 models in a row, 1 s each), quiet | 101.3 to 102.5 |
| after a project load, quiet | 82.1 to 83.6 |
| 0.5 s after a model change, quiet | 97.0 to 98.0 |
| by unit, quiet | DL4 110.4 to 111.8, MM4 111.7 to 113.2, FM4 74.4 to 75.5 |
| cycles per s of audio, quiet | 474.6 M to 477.1 M |
| instructions per s of audio | 1166.7 M |
| worst block, quiet | 5.15 to 5.19 ms (a block is 1.33 ms of audio); 3.95 to 4.05 ms without the guard |
| allocations on the audio thread | 1692.7 per s of audio (1471.7 while a model plays), 2508.5 KiB per s |
| memory | 64 540 KiB RSS with one unit, 45 734 KiB of it heap; 116 708 KiB peak in the run |
| new instance to sound | 131 ms CPU (quiet 125 to 129) |
| project load to sound | 116 to 122 ms CPU (quiet 111 to 114) |
| VST3 `Box4.so` | 8 962 248 bytes, 7 395 744 stripped; `dlopen` 2.3 ms |
| Standalone `Box4` | 8 985 576 bytes, 7 293 136 stripped |

## Profile of the unchanged build

`perf record -e cycles:u` over one benchmark run, with `DSP56K_PERF_JIT=1` for the names of the JIT's blocks.
Shares of the audio thread:

| share | what |
|---|---|
| 37.8 % | the loop around the DSP: `Machine::stepDsp` 22.8 %, `Machine::waitingInstructions` 9.9 %, `dspExecNop` 4.7 % |
| 14.2 % | the DSP's own code (JIT blocks) |
| 13.1 % | peripherals and interrupts (`Peripherals56362::exec`, ESAI, timers, DMA) |
| 11.0 % | the 8051 interpreter |
| 8.5 % | the JIT's trampoline |
| 5.3 % | JIT mode checks (`JitDspMode::initialize`, `checkModeChange`) |
| 3.5 % | coupling of the 8051 (`syncMcu`, `runMcu`) |
| 2.2 % | the plugin (`processBlock`, resampler) |
| 0.5 % | JIT compiling |

Counted per audio frame with an instrumented copy of `machine.cpp` (not in the repo):

| | turns of the loop in `stepDsp` | of them `exec()` |
|---|---|---|
| DL4, the model of preset A after start | 59 | 49 (34 in the audio interrupt, 15 at the wait) |
| DL4 model 6 after 1 turn of the selector | 93 | 82 |
| DL4 model 6 after 12 turns | 211 | 200 |
| MM4 model 5 after 1 turn | 120 | 109 |
| MM4 model 5 after 12 turns | 203 | 192 |
| FM4 model 4 after 1 or 12 turns | 79 | 67 |

So the cost is not the DSP's arithmetic but how often the emulator is entered and left: a block of DSP code per
turn, and the DL4 and MM4, which load an overlay into program memory for each model, run in ever shorter blocks
the more models have been loaded (the JIT marks every program word that was written as volatile, for good).

In `stepDsp` itself 31 % of the samples sit on one 16-byte load (`fastForward` adds to the instruction and the
cycle counter with one SSE instruction, right after the JIT wrote the two as 8-byte stores), and
`waitingInstructions` is called through the PLT on every turn.

## Attempts

Each line: what was expected, what was measured (new against previous kept build, 7 runs each by turns, guard on),
and what became of it.

### 1. No volatile program memory (`cfg.trackVolatilePMemory = false`): not kept on its own

Expected: the per sample code stays in whole blocks after a model's overlay was loaded, 30 % off a model playing
on DL4 and MM4, nothing on the FM4; a model change may cost more.

| against the unchanged build | |
|---|---|
| quiet ms/s, all | 97.55 → 76.91, **−21.2 %** |
| a model playing | 100.12 → 76.23, −23.9 % |
| DL4 / MM4 / FM4 | −21.1 % / −35.2 % / −0.1 % |
| instructions | 1166.7 M → 986.0 M per s, −15.5 % |
| worst block, quiet | 5055 → 6152 µs, **+21.7 %** |
| worst block at a preset switch | 2588 → 5746 µs |

Audio: the same to the bit in all 16 renders. The state hash of the DL4 on its own changed, and a trace of old
against new showed why: every chunk of 64 frames has the same samples, LEDs, settings and at the end the same
EEPROM, but the DSP's instruction count at the end of a chunk is up to 101 higher and the 8051's cycle count 1
(for a moment up to 392, while a command is sent). Blocks end elsewhere, so the peripherals, which run between
blocks, run some instructions later. The clocks were taken out of the state hash into lines of their own
(the commit "keep the emulator's clocks apart from what the pedal shows", reference written again from the
unchanged code).

The average gains a fifth, the worst block loses a fifth: with tracking on, later loads of a model were built from
cached single instruction blocks, with it off the whole routine is compiled again every time (a DL4 model that
costs 4.2 ms each time it is selected, where it cost 1 ms from the second time on). Both are first priority, so
this was not kept alone. A profile of 200 model changes in a row: the JIT's optimizer and the instruction queries
it makes are 14 % of everything, the code generator under 1 %.

### 2. No JIT optimizer (`cfg.enableOptimizer = false`), on top of 1: kept together with 1

Expected: the block with a model change costs a fraction, a model playing a few percent more.

| | against attempt 1 | 1 and 2 against the unchanged build |
|---|---|---|
| quiet ms/s, all | 77.02 → 77.57, +0.72 % | 99.25 → 78.70, **−20.7 %** |
| a model playing | +1.40 % | 101.82 → 78.41, −23.0 % |
| 0.5 s after a model change | −0.30 % | 97.37 → 75.95, −22.0 % |
| after a project load | +0.65 % | 82.89 → 78.50, −5.3 % |
| DL4 / MM4 / FM4 | +0.9 % / +0.2 % / +1.0 % | −21.0 % / −34.9 % / +1.0 % |
| quiet cycles, all | +0.24 % | 477.2 M → 378.1 M, −20.8 % |
| worst block, quiet | 6020 → 1509 µs, −74.9 % | 5134 → 1528 µs, **−70.2 %** |
| worst block while a model plays | −38 % | 629 → 240 µs |
| worst block at a preset switch | −75 % | 2589 → 1480 µs |
| worst block after a project load | −57 % | 235 → 310 µs |
| allocations per s of audio | 0 | 1692.7 → 1566.6, bytes −44.6 % |
| load, quiet CPU ms (new / project) | −2.5 % / −3.2 % | 129.7 → 125.1 / 115.0 → 108.2 |

Renders the same (clocks of the DL4 as in 1), `fw4test` passes. The optimizer was worth 0.7 % of the average and
cost three quarters of the worst block. Kept as one change with 1: each alone loses on one of the two first
priority numbers, together they gain on both. The FM4, which loads no overlays, pays 1 % for the optimizer.
Late in a session an MM4 model change is no cheaper than before (about 1.9 ms, without the guard), the big gain
is in the first changes of a session, which were the worst blocks.

Profile after 1 and 2 (shares of the audio thread): the loop around the DSP 29.2 % (`stepDsp` 20.4 %,
`waitingInstructions` 6.0 %, `dspExecNop` 2.3 %), the DSP's code 17.9 %, peripherals and interrupts 15.3 %, the 8051
13.2 %, JIT mode checks 6.7 %, trampoline 5.8 %, coupling of the 8051 4.1 %, the plugin 2.8 %, JIT compiling 0.3 %.

### 3. `fastForward` without the 16-byte load: reverted

45 % of the samples of `stepDsp` (9 % of the audio thread) were on the instruction after one 16-byte load of the
DSP's instruction and cycle counters, which the JIT's code had just written as two 8-byte stores: a load that cannot
be forwarded from the store buffer. Expected: 3 to 6 % off, by adding to the two counters apart (the cycles before
the DSP runs again).

| against 2 | |
|---|---|
| quiet ms/s, all | 79.60 → 79.53, −0.09 % |
| quiet cycles, all | 376.1 M → 379.8 M, +0.98 % |
| instructions | +0.41 % |
| worst block, quiet | 1542 → 1517 µs, −1.6 % |

Below the floor, and the cycles say worse. The samples sat on that load because it was where the processor waited
for the work before it to finish, not because the load itself was the cost.

### 4. Hidden visibility for the pedal and the emulator libraries: kept

`fw4core`, `dsp56kEmu`, `dsp56kBase` and `asmjit` were compiled with the default visibility, so inside the plugin's
shared object every call between two of their functions went through the PLT and none could be inlined
(`waitingInstructions`, `Cpu::interrupts`, `calcAddressingMode` show as `@plt` in the profile). Expected: 3 to 6 %.

| against 2 | |
|---|---|
| quiet ms/s, all | 76.49 → 63.31, **−17.2 %** |
| a model playing / model change / project load | −17.6 % / −16.9 % / −17.4 % |
| DL4 / MM4 / FM4 | −22.4 % / −14.4 % / −13.9 % |
| quiet cycles, all | 377.9 M → 312.4 M, −17.3 % |
| instructions | 985.8 M → 869.3 M per s, −11.8 % |
| worst block, quiet | 1482 → 1231 µs, −17.0 % |
| load, quiet CPU ms (new / project) | 121.9 → 105.0 / 105.3 → 89.0 |
| VST3 `Box4.so` | 8 962 248 → 8 672 416 bytes (stripped 7 395 744 → 7 103 168), `dlopen` 2.30 → 1.74 ms |
| Standalone `Box4` | 8 985 576 → 9 070 240 bytes (stripped 7 293 136 → 7 375 056): more is inlined |

Renders the same, `fw4test` passes. Three times what was expected.

Profile after 4 (shares of the audio thread): the loop around the DSP 32.5 % (`stepDsp`, now inlined in
`Machine::process`, 23.0 %, `waitingInstructions` 6.6 %, the interrupt function 2.6 %), the DSP's code 19.8 %, the
8051 11.7 %, peripherals and interrupts 11.0 %, trampoline 7.9 %, JIT mode checks 5.8 %, coupling of the 8051 3.4 %,
the plugin 3.1 %.

The samples inside the loop sit on loads of what the generated code has just stored (attempt 3 was one of them), and
they move with every change, so from here on a scratch harness counts instead: the pedal alone, with the processor's
instruction counter read around each part of the loop. Per audio frame, DL4 with a delay model, 19 500 instructions:

| part | instructions per frame | |
|---|---|---|
| generated code with the way into it and back | 10 700 | 25 entries, 19 of them in the audio interrupt |
| the DSP's peripherals while it waits | 2 550 | 10 runs of 255 |
| the 8051 | 2 520 | 15.7 instructions of 161 |
| the test whether the DSP waits | 1 300 | 34 calls of 38 |
| the loop itself, sample conversion, the harness | 2 400 | |

Branch mispredictions are 0.6 % of all branches (most of them the 8051's opcode switch), instructions per cycle 2.8:
no single stall, the time goes with the instruction count.

### 5. The peripherals called directly while the DSP waits: kept

The DSP's main program waits in a jump onto itself. Its turns are counted up to the one before which the peripherals
run; for that one the emulator was entered, which calls the peripherals and runs the one jump in generated code, ten
times a frame. Now `stepDsp` calls the peripherals itself and counts the turn. Expected: 550 instructions a frame
less on the harness (2.8 %), half of that in time.

| against 4 | |
|---|---|
| quiet ms/s, all | 63.92 → 62.99, **−1.46 %** |
| a model playing / model change / project load | −1.49 % / −1.71 % / −1.52 % |
| DL4 / MM4 / FM4 | −1.2 % / −1.3 % / −1.9 % |
| quiet cycles, all | 312.5 M → 307.6 M, −1.56 % |
| instructions | 869.3 M → 842.7 M per s, −3.06 % |
| worst block, quiet | 1259 → 1232 µs, −2.2 % |

Renders the same, all lines, the clocks too: the emulation is at the same instruction at every point.
`fw4test` passes.

### 6. The 8051's interrupt test ends early when nothing asks: kept

`Cpu::interrupts()` runs before every instruction of the 8051 and built a table of the four sources each time, then
went through it for both priority levels. Now it returns as soon as none of the four request flags is set. Expected
from the harness: 416 instructions a frame less (2.2 to 2.5 %).

| against 5 | |
|---|---|
| quiet ms/s, all | 64.90 → 61.98, **−4.51 %** |
| a model playing / model change / project load | −4.1 % / −4.5 % / −5.4 % |
| DL4 / MM4 / FM4 | −4.6 % / −4.1 % / −4.8 % |
| quiet cycles, all | 305.4 M → 291.2 M, −4.66 % |
| instructions | 842.7 M → 823.2 M per s, −2.32 % |
| worst block, quiet | 1282 → 1177 µs, −8.2 % |
| load, quiet CPU ms (new / project) | 108.1 → 102.6 / 92.1 → 86.5 |

Twice the share in time that it had in instructions: the table was written to the stack and read back at once.
Renders the same, clocks included; `fw4test` passes.

Looked at on the harness only, not built into the plugin:

- the 8051's timers adding all cycles of an instruction at once instead of one by one: 13 instructions a frame
  (0.07 %), dropped.
- the wait test inline in `stepDsp` instead of a call per turn, and the two turns a frame where the peripherals are
  due right after the audio interrupt called directly as in 5: DL4 +0.3 %, MM4 −0.3 %, FM4 −1.2 % instructions,
  dropped.

Profile after 6 (shares of the audio thread): the loop around the DSP 27.1 %, the DSP's code 22.0 %, peripherals
and interrupts 15.9 % (spread over twenty functions, none above 2.2 %), the 8051 11.3 %, trampoline 5.5 %, JIT mode
checks 5.2 %, coupling of the 8051 4.7 %, the plugin 3.1 %.

### 7. Frame queues that keep their memory: kept, for the allocations

The frames between `process()` and the DSP's audio port went through two `std::deque`, each of which takes a block
of memory and gives one back every 64 frames: two allocations per audio block, on the audio thread. A queue over a
vector that only grows does the same (it is one or two frames deep). Expected: no allocation while a model plays,
no change in time.

| against 6 | first session | second session |
|---|---|---|
| allocations per s of audio, all | 1566.6 → 100.5, **−93.6 %** | the same |
| while a model plays | 1465.5 → 0.65 | the same |
| 0.5 s after a model change / presets / after a project load | 391 / 204 / 25 per s (the JIT building blocks) | |
| allocated bytes per s of audio | 1390 → 657 KiB, −52.7 % | the same |
| quiet ms/s, all | 59.78 → 60.16, +0.63 % | 61.85 → 60.77, −1.75 % |
| quiet cycles, all | 290.4 M → 287.4 M, −1.04 % | 291.7 M → 287.4 M, −1.45 % |
| median of runs ms/s | −1.50 % | −1.53 % |
| instructions | 823.16 M → 823.18 M | the same |
| worst block, quiet | +1.2 % | −0.6 % |

Renders the same, clocks included; `fw4test` passes. Kept on the allocations. The time did not get worse: the first
session said +0.63 % in time and −1.04 % in cycles for the same instructions, so it was run again.

That first session also showed that the quiet time is less steady than the two sessions of the noise floor made it
look: it takes each block's fastest run, and a run at a moment when the clock rate is higher wins. The cycle count
does not move with the clock rate. From here on a change is judged on quiet time and quiet cycles together, and the
comparison is repeated when the two disagree.

Looked at on the harness only: the table of the 8051's interrupt sources as constant data instead of built on the
stack (after 6 it is built only when a source asks): the same instructions, cycles +0.7 % (noise), dropped.

### 8. The JIT remembers the modes of the last register sets (dsp56300 patch): kept in its second form

`Jit::checkModeChange` works the JIT's mode out from the eight M registers and the SR, 97 instructions, six times a
frame, and it comes out the same nearly every time. Counted on the harness: two sets of registers cover all calls
on the three pedals. The last four sets are kept with their mode. Expected: 300 instructions a frame less, 1.5 %.

First form, the eight registers compared with `memcmp`:

| against 7 | |
|---|---|
| quiet ms/s, all | 61.64 → 62.14, +0.80 % |
| quiet cycles, all | 286.3 M → 288.1 M, +0.64 % |
| instructions | 823.2 M → 804.1 M per s, −2.32 % |

Fewer instructions and more time. The compiler turns the compare into 8-byte loads, each over two registers, and
the generated code has often just written one of them with a 4-byte store: such a load waits until the store has
left the store buffer. Reverted to try the second form: each register read on its own, their 16 bits that count
packed into two 64-bit keys.

| against 7 | |
|---|---|
| quiet ms/s, all | 60.17 → 58.80, **−2.27 %** |
| a model playing / model change / project load | −2.6 % / −2.6 % / −1.2 % |
| DL4 / MM4 / FM4 | −2.8 % / −2.6 % / −1.4 % |
| quiet cycles, all | 287.3 M → 282.2 M, −1.77 % |
| instructions | 823.2 M → 807.6 M per s, −1.89 % |
| worst block, quiet | 1222 → 1167 µs, −4.5 % |

Renders the same, clocks included; `fw4test` passes. The patch file was written again from the checkout and applies
to a clean dsp56300 at 5694221.

Profile after 8 (shares of the audio thread): the DSP's code 27.3 %, the loop around the DSP 23.6 %, peripherals and
interrupts 17.5 %, the 8051 11.7 %, trampoline 5.1 %, coupling of the 8051 4.2 %, JIT mode checks 3.0 %, the plugin
2.7 %. Counted on the harness, per frame of an FM4 model (15 600 instructions): generated code with the way in and
out 7 600 in 36 entries, peripherals at the wait 2 800 in 10 runs, the 8051 2 100 (15.7 instructions of 133, where
the simplest opcode takes 100), the wait test 1 500, the loop itself 1 400. No part stands out any more.

### 9. The pedal and the emulator optimised at link time: kept

The plugin's own code and JUCE are built with `-flto` (JUCE's recommended flags), the four static libraries of the
pedal and the emulator (`fw4core`, `dsp56kEmu`, `dsp56kBase`, `asmjit`) were not, so nothing of the emulator could
be inlined into the pedal's loop, nor the pedal's callbacks into the emulator. Expected: 1 to 3 % in time, and a
smaller binary.

| against 8 | |
|---|---|
| quiet ms/s, all | 58.87 → 55.96, **−4.95 %** |
| a model playing / model change / project load | −5.1 % / −5.4 % / −3.8 % |
| DL4 / MM4 / FM4 | −4.7 % / −5.0 % / −5.2 % |
| quiet cycles, all | 280.9 M → 272.9 M, −2.84 % |
| instructions | 807.6 M → 773.6 M per s, −4.21 % |
| worst block, quiet | 1195 → 1133 µs, −5.2 % |
| worst block while a model plays / after a project load | 185 → 168 µs / 234 → 205 µs |
| load, quiet CPU ms (new / project) | 97.3 → 93.6 / 81.5 → 78.0 |
| VST3 `Box4.so` | 8 672 416 → 8 204 160 bytes (stripped 7 103 168 → 6 720 040) |
| Standalone `Box4` | 9 070 240 → 8 603 472 bytes (stripped 7 375 056 → 6 992 088) |
| dlopen of the benchmark's library, by turns, 41 times each | 2.81 → 2.78 ms (median), no change |

Renders the same, clocks included; `fw4test` passes, VST3 and Standalone build. Only the Linux build could be made
here: on Windows and macOS the same property turns on `/GL` + `/LTCG` and `-flto`, behind `check_ipo_supported`.

The dlopen time that `bench.py sizes` prints is wall time of single runs and differs between sessions by more than
between builds (1.7 ms one day, 3.0 ms another, for the same library): from here on it is compared by turns too.

Profile after 9 (shares of the audio thread): the DSP's code 27.5 %, the loop around the DSP 20.8 %, peripherals and
interrupts 16.0 %, the 8051 14.3 %, trampoline 5.9 %, JIT mode checks and run wrappers 4.3 %, coupling of the 8051
4.2 %, the plugin 2.8 %.

Counted on the harness, the 8051 by opcode: 15.7 instructions per frame at 132 instructions of the computer each,
and the simplest (`CLR A`) takes 100. The fixed part of a step: 28 for the call that counts the timers, about 35 for
the frame of `step()` (a stack protector and the closures of three lambdas, written to the stack every time), 22
for the dispatch, a second jump table for the opcodes that name a register.

### 10. The 8051's timers counted when something looks: kept

`Cpu::timers()` ran after every instruction and counted each machine cycle into TL/TH. Now the registers stay as
they are until an instruction reads or writes one of the six timer registers, or until the cycle at which a running
timer overflows (known in advance), and are then brought up to date in one go. Expected from the harness: 3 to 4 %
fewer instructions, 5.8 % fewer cycles.

Checked apart from the renders: the old core and the new one side by side on random code with random pins, 60
million steps in 3000 rounds (all 256 opcodes, 241 000 interrupt entries, the timers in all four modes and started
close to their overflow): the same cycles, PC, RAM, registers, pins asked and latches written after every step.
Four bugs planted in the new core to test the test were each found within 18 000 steps.

| against 9 | |
|---|---|
| quiet ms/s, all | 58.34 → 56.20, **−3.67 %** |
| a model playing / model change / project load | −3.9 % / −3.7 % / −3.8 % |
| DL4 / MM4 / FM4 | −4.3 % / −2.8 % / −3.8 % |
| quiet cycles, all | 272.3 M → 258.9 M, −4.90 % |
| instructions | 773.6 M → 750.8 M per s, −2.95 % |
| worst block, quiet | 1214 → 1178 µs, −3.0 % (in cycles −11.1 %) |
| load, quiet CPU ms (new / project) | 98.1 → 92.6 / 82.2 → 79.8 |

Renders the same, clocks included; `fw4test` passes.

### 11. The 8051's step without closures and with one jump table: kept, a small gain

`Cpu::step()` wrote the closures of three lambdas to the stack before every instruction, which also gave it a stack
protector, and the opcodes that name a register (a third of what the firmware runs) went through a second switch.
The lambdas are member functions now and every opcode has its own case in one switch. Expected from the harness:
2 % fewer instructions, 2.4 % fewer cycles.

| against 10 | first session | second session |
|---|---|---|
| quiet ms/s, all | 55.22 → 54.72, −0.91 % | 54.79 → 54.22, −1.05 % |
| DL4 / MM4 / FM4 | −1.6 % / −0.3 % / −0.8 % | −1.0 % / −1.5 % / −0.7 % |
| quiet cycles, all | 258.9 M → 257.4 M, −0.57 % | 259.9 M → 257.7 M, −0.84 % |
| instructions | 750.8 M → 735.6 M per s, −2.02 % | the same |
| worst block, quiet, in µs | 1196 → 1135, −5.1 % | 1170 → 1219, +4.2 % |
| worst block, quiet, in cycles | −2.2 % | −1.9 % |

Half of what the harness promised: its build has no link-time optimisation, which had done part of this already.
Run twice because the first result was close to the noise floor; both sessions are above it. Renders the same,
clocks included; `fw4test` passes; the side-by-side run against the old core (60 million steps) was made with this
code.

The worst block in µs went opposite ways in the two sessions while its cycles agree: one block of 1.2 ms is timed
less steadily than the noise floor of 1 % says, which was measured on a block of 5 ms. From here on the worst
block is read in cycles first.

Profile after 11 (shares of the audio thread, from the profile after 10 with the 8051 lower): the DSP's code 28 %,
the loop around the DSP 21.5 %, peripherals and interrupts 15.7 %, the 8051 under 12 %, trampoline 6.4 %, coupling
of the 8051 4.5 %, JIT mode checks 3.7 %, the plugin 3.3 %.

Looked at on the harness only: asking the DSP's five peripheral devices only when the first of them is due, instead
of on each of the ten peripheral runs a frame (the pedal's own callback asks for those, every 200 instructions).
A rough version that trusts the delay each device returned: 2.7 to 4.3 % fewer instructions, audio and clocks the
same on the three pedals. Not made: that delay is not what a device would return later in every case (the DAX after
a frame returns a full period where its next frame is due earlier), so an exact version has to know of each of the
five devices until when it does nothing, a patch across five files of the emulator for 2 to 3 %. Left as the next
candidate of that size.

What the heaviest audio blocks are made of, measured with a scratch tool that changes models back to back:

- most of a model change's heavy blocks (450 to 600 µs, one or more per change) are the 8051 running ahead of the
  DSP inside a command (`runMcuAhead`): 35 000 to 54 000 of its instructions in one block, 50 to 83 % of the
  block's time;
- the heaviest of all are the blocks in which the JIT builds a model's code again, and of those the ones in which
  the DSP enters a mode it has not been in: 225 to 235 page faults in one block, at about 3.5 µs each in the
  kernel. `perf record -e page-faults` puts 91 % of the faults of model changes in the two tables each JIT mode
  gets (attempt 13).

### 12. The 8051 running ahead asks for its HREQ line only after a word: kept, for the heavy blocks

While the 8051 runs ahead of the DSP, `runMcuAhead` asked the DSP's host port for the HREQ line after every 8051
instruction: a call into the emulator, and from there one through a `std::function` back into the pedal. The line
can only change there when a word of the 8051 itself arrives at the DSP or when it resets the DSP, since the DSP
stands still meanwhile. Now it is asked again only after one of those. Expected: nothing on average (the 8051 runs
ahead only inside commands), 15 % in the blocks where it does.

| against 11 | first session | second session |
|---|---|---|
| quiet ms/s, all | 53.66 → 53.54, −0.23 % | 53.6 → 53.8, +0.41 % |
| quiet cycles, all | +0.02 % | −0.07 % |
| worst block, quiet, in cycles | 3800 k → 3489 k, **−8.2 %** | 3875 k → 3562 k, **−8.1 %** |
| worst block, quiet, in µs | 1152 → 1157, +0.4 % | 1147 → 1178, +2.7 % |
| worst block of the presets | 783 → 742 µs, −5.3 % | 788 → 718 µs, −9.0 % |
| worst block while a model plays | 163 → 148 µs, −9.0 % | 168 → 148 µs, −12.3 % |
| block p99.9 | 248 → 235 µs, −5.2 % | 246.2 → 245.6 µs, −0.3 % |

No gain on average, as expected, and none in the one worst block in µs: that one is a JIT block, a third of it
kernel time (the cycle counter counts user mode only, which is why its cycles fell and its time did not). Kept for
the heavy blocks it does reach, which both sessions show: those of presets and of a playing model 5 to 12 % down.
Renders the same, clocks included; `fw4test` passes.

### 13. Smaller blocks for the JIT's two tables per mode (dsp56300 patch): measured, set aside until after 14

Each JIT mode has two tables over all of program memory, mapped lazily in blocks of 16384 entries (128 KB and
256 KB). A new mode fills the block that stands for all unused ones and the first blocks it uses, on the audio
thread: 225 to 235 page faults in one block. With blocks of 64 KB: the same on average (+0.12 % and +0.20 % in
time), worst block 1203 → 909 µs (−24.4 %) and 1183 → 916 µs (−22.6 %). But CPU from a new instance to sound
+6.3 % and +5.3 %, more than the 3 % floor. By load: one of the three new instances takes 15 ms more (84 → 99 ms),
every other load 1 to 3 % less. 15 ms is what it takes to fault in 42 MB, and the same build takes 71 000 page
faults in one run and 97 000 in the next: the loads were measuring where malloc put 42 MB, which led to 14. Set
aside, to be measured again on top of 14.

### 14. The ESAI without its two rings of audio frames (dsp56300 patch): kept, for memory and load time

`Peripherals56362` makes the ESAI with two ring buffers of 32768 audio frames, 16.9 MB and 25.3 MB, and fills them
with zeros: 10 370 page faults for every pedal that is made. The pedal sets the ESAI's two frame callbacks itself
and never uses the rings. With a new argument the peripherals are made without them (the default keeps them).
Expected: 42 MB less per pedal, 10 ms less per load, nothing while it plays.

| against 12 | first session | second session |
|---|---|---|
| resident memory, one pedal | 64 136 → 22 828 KiB, **−64.4 %** | 64 108 → 22 828 KiB |
| heap, one pedal | 45 732 → 4 508 KiB, **−90.1 %** | the same |
| peak resident memory (two pedals crossfading) | 116 336 → 33 744 KiB, **−71.0 %** | 116 288 → 33 860 KiB |
| CPU from a new instance to sound, quiet | 88.66 → 79.07 ms, **−10.8 %** | 87.90 → 77.77 ms, −11.5 % |
| CPU of a unit change, quiet | 87.81 → 74.50 ms, **−15.2 %** | 87.42 → 73.50 ms, −15.9 % |
| CPU of a project load, quiet | 76.32 → 75.74 ms, −0.8 % | 76.28 → 75.58 ms, −0.9 % |
| quiet ms/s, all | 54.59 → 55.05, **+0.85 %** | 54.42 → 54.85, **+0.80 %** |
| quiet cycles, all | +1.13 % | +1.17 % |
| instructions | the same | the same |
| worst block, quiet | 1198 → 1177 µs | 1153 → 1148 µs |

Memory and load time as expected, but 1 % more CPU time while playing, twice, with the same instructions. Counted
over a whole run: fewer misses of the data cache (150 M → 128 M) and of the data TLB (584 k → 220 k), but more of
the instruction cache (474 M → 568 M fetches from L2, +20 %) and of the op cache (+5.5 %). The hot functions are at
other addresses in the two builds: the linker ordered them differently around the changed constructor.

To tell the change from where its code landed, one binary that keeps or drops the rings by an environment
variable (scratch build), with rings against without, 7 runs each: −0.42 % in time, +0.36 % in cycles, memory
and load time as in the table. So the rings themselves cost or save nothing while the pedal plays.

And the same source in other places: a filler function of 16, 48, 112 and 1040 bytes after the pedal's code
(scratch builds), all by turns, 3 runs each:

| build | quiet ms/s | quiet Mcycles/s |
|---|---|---|
| 12 | 53.59 | 258.51 |
| 14 | 53.91 | 261.59 |
| 14 with the switch | 54.05 | 261.89 |
| 14 + 16 bytes | 54.27 | 262.00 |
| 14 + 48 bytes (lands as + 16) | 53.98 | 261.62 |
| 14 + 112 bytes | 53.74 | 260.47 |
| 14 + 1040 bytes | 54.20 | 263.65 |

**Where the linker puts the code is worth 1 % or more**: 1.2 % in cycles between the fillers alone, and the build
of 12 is another 0.8 % below the best of them. A run fetches code from L2 470 to 570 million times, the
instruction cache of 32 KB does not hold what the pedal runs, and how often depends on which addresses collide.
The noise floor of 0.5 % was found by running one build twice and does not contain this. From here on:

- a change in CPU time while playing counts only above 1.5 % in cycles, or when the instruction count falls with
  it (instructions do not depend on the place of the code);
- of the changes kept so far, 5 (−1.5 %), 7 (−1.0 to −1.75 %, kept for the allocations) and 11 (−0.9 %, with
  −2.0 % instructions) are of the size that placement alone can produce. Their instruction counts fell (5: −3.1 %,
  11: −2.0 %; 7: the same), so 5 and 11 stand on that and 7 stands on its allocations.

Kept: its gains in memory and load time are far above their floors, and the 1 % is not the change's. Renders the
same, clocks included; `fw4test` passes; the patch file applies to a clean dsp56300.

Seen on the way, not changed: the emulator locks its memory areas with `mlock`, and with the usual limit of 8 MiB
exactly one fits, the first 8 MiB of X memory. It is populated when a pedal is made while nothing else is locked
(5 ms in the call under `strace`), every other area fails with ENOMEM. Locking is the emulator's own decision and
works in full where the limit is raised, so it stays.

### 13 again, on top of 14: kept, for the worst block

The same change as in 13, measured against 14, where a load no longer depends on where malloc puts 42 MB:

| against 14 | first session | second session |
|---|---|---|
| worst block, quiet | 1142 → 875 µs, **−23.4 %** | 1192 → 870 µs, **−27.1 %** |
| quiet ms/s, all | 54.39 → 54.21, −0.34 % | 54.38 → 54.08, −0.54 % |
| quiet cycles, all | −0.02 % | +0.06 % |
| instructions | the same | the same |
| worst block of the presets | 724 → 737 µs, +1.8 % | 749 → 743 µs, −0.9 % |
| CPU from a new instance to sound, quiet | 76.83 → 76.40 ms, −0.6 % | 77.40 → 76.51 ms, −1.2 % |
| CPU of a unit change, quiet | 73.32 → 72.84 ms, −0.7 % | 74.18 → 72.47 ms, −2.3 % |
| CPU of a project load, quiet | 74.80 → 73.70 ms, −1.5 % | 74.45 → 74.21 ms, −0.3 % |
| peak resident memory | 33 712 → 32 472 KiB, −3.7 % | 33 672 → 32 508 KiB, −3.5 % |
| allocations per s of audio | 100.46 → 100.88 | the same |

The worst block of the benchmark is the one in which a model change takes the DSP into a new mode, and it loses
a quarter. The worst block in cycles does not move (+1.5 % and −0.3 %): the time was the kernel's, for the page
faults. The load times of 13's first measurement are gone with the rings. 0.4 more allocations per second: the
tables keep a list of their blocks, and there are three times as many. On macOS the emulator does not map these
tables in blocks at all, so nothing changes there. Renders the same, clocks included; `fw4test` passes; the patch
file applies to a clean dsp56300.

Looked at without a change, after 13 and 14: what the emulator's `mlock` costs on a default system. One binary, the
limit for locked memory at 8 MiB (the default here) against 0 (`ulimit -l 0`, no lock succeeds), 5 runs each:

| | limit 8 MiB | limit 0 |
|---|---|---|
| resident memory, one pedal | 22 592 KiB | 14 396 KiB, −36.3 % |
| peak resident memory | 32 452 KiB | 24 316 KiB, −25.1 % |
| CPU from a new instance to sound, quiet | 77.49 ms | 72.20 ms, −6.8 % |
| CPU of a project load, quiet | 74.56 ms | 70.19 ms, −5.9 % |
| quiet ms/s, all | 54.84 | 54.64, −0.36 % (cycles +0.06 %) |
| worst block, quiet | 900 µs | 897 µs |

The one area that fits the limit, the first 8 MiB of X memory, is populated in full when a pedal is made: 8 MiB and
5 ms a pedal, and nothing gained that the benchmark sees, since all other areas run unlocked anyway. Not changed:
locking is the emulator's decision, it works in full where the limit is raised (and on macOS, where there is
none by default), and what it is worth there cannot be measured here. Reported instead.

Profile after 13 and 14, audio thread: the loop around the DSP 24.4 %, the DSP's code 24.1 %, peripherals and
interrupts 15.4 %, the 8051 10.8 %, trampoline 6.1 %, coupling of the 8051 4.9 %, JIT mode checks 4.8 %, the
plugin 3.3 %. The threads that start a pedal: the same functions in the same order (`stepDsp` 27 %, the 8051 14 %,
peripherals), the JIT's compiling under 5 %: a start is 1.35 s of the pedal's own time (the plugin's script of
switch and knob moves) plus 0.15 s to settle, emulated at the speed of everything else. It gets faster with the
emulation, or with a shorter script, which is the plugin's behaviour and not touched.

The peripherals' devices only when due, looked at again for an exact version, and closed. Of the five devices
only the ESAI's clock has work to do in the pedals, twice a frame, and it is the one that cannot be skipped: it
converts its delay from cycles to instructions with a ratio measured since its last call
(`EsxiClock::instructionsForCycles`), so calling it less often changes what it returns, even if the fixed renders
did not show it in the rough version. The other four, all idle, are what could be skipped safely: under 1.5 % of
the instructions, below what counts since 14.

### 15. The Linux binaries without their table of local symbols: kept, for the size

What the binaries are made of (VST3, 8.2 MB): code 5.0 MB (JUCE 60 %, the HarfBuzz inside it 12 %, the emulator
15 %, asmjit 3 %, the plugin's own code 3 %), symbol table and its strings 1.5 MB, constants 0.5 MB, unwind tables
0.5 MB, relocations 0.3 MB. The symbol table is not loaded when the plugin runs. Now the VST3 and the Standalone
are linked with `--strip-all` on Linux (the exported symbols stay, a host finds `GetPluginFactory` as before).

| | before | after |
|---|---|---|
| VST3 `Box4.so` | 8 204 160 B | 6 724 136 B, **−18.0 %** |
| Standalone `Box4` | 8 603 472 B | 7 000 280 B, **−18.6 %** |
| `dlopen` of the same library with and without the table, 41 times by turns | 2.64 ms | 2.61 ms |

The benchmark's library is the same to the byte, so nothing else can have changed; `fw4test` passes. The price:
a debugger or profiler shows addresses instead of function names in a released binary. If that matters more than
1.5 MB, this commit is the one to drop.

Not tried for size: compiling JUCE for size (`-Os`) could take another 10 to 15 %, but it would also be the code
of the plugin's wrapper on the audio thread, and a build flag per compiler that cannot be checked here on Windows
and macOS.

### 16. JUCE's drawing and widgets built for size on Linux: kept, for the size

After 15 the binaries are code for three quarters, and most of that code is JUCE's software renderer, its text
shaping (HarfBuzz), image codecs and widgets, built with `-O3`. None of it runs on the audio thread, and the
editor is a web view. `juce_graphics`, `juce_gui_basics` and `juce_gui_extra` are now compiled with `-Os`
(Linux only, where it could be measured). Expected: 10 to 15 % smaller, nothing else.

| against 15 (13 for the times) | before | after |
|---|---|---|
| VST3 `Box4.so` | 6 724 136 B | 5 032 616 B, **−25.2 %** |
| Standalone `Box4` | 7 000 280 B | 5 333 304 B, **−23.8 %** |
| code in the VST3 (`.text`) | 5 042 498 B | 3 373 954 B |
| `dlopen`, 41 times by turns | 1.90 ms | 1.88 ms |
| instructions | 734.93 M/s | 734.74 M/s, −0.03 % |
| quiet ms/s, all | 54.63 | 53.41, −2.23 % |
| quiet cycles, all | 261.39 M/s | 256.08 M/s, −2.03 % |
| worst block, quiet | 898 µs | 895 µs |
| resident memory, one pedal | 22 588 KiB | 22 588 KiB |
| CPU from a new instance to sound, quiet | 77.65 ms | 75.41 ms, −2.9 % |

A quarter smaller. The 2 % in time are not a gain of this change: the instructions are the same, the code that
runs was not touched, it only lies elsewhere in a binary that is 1.7 MB shorter. It is the other side of what 14
showed, and it says that the place of the code is worth 2 % rather than 1.2 %. So the rule of 14 is tightened: a
change in time with the same instruction count is the place of the code, whatever its size, unless it shows in
more than one placement.

Renders the same, clocks included; `fw4test` passes; `fw4host` (the project's host test, off-screen under Xvfb
and with a scratch home) scans the new VST3, runs it for 3 s, opens its editor at 921x513 and unloads it.

Looked at for the report only, on the harness (the pedal alone), because it changes what is heard: the 8051 is
brought up to the DSP's time every 200 DSP instructions (`g_execPeriod`), ten times a frame, and with it all the
DSP's peripherals. Every 400 instructions: 8.3 % fewer cycles while a model plays (6.9 to 9.4 % fewer
instructions). Once per audio slot, every 1066: 13.5 % fewer cycles. In both the samples differ (the hash of the
audio, not only the clocks): the 8051's words reach the DSP at other instants. Not made.

## Result

The unchanged build against the final one (the code after 16), 7 runs each by turns in one session, guard on cpu 14,
benchmark on cpu 6:

| | unchanged | final | |
|---|---|---|---|
| **CPU ms per second of audio**, quiet | 98.31 | 52.53 | **−46.6 %** |
| the same, median of the runs | 101.76 | 54.11 | −46.8 % |
| cycles per second of audio | 478.8 M | 255.0 M | −46.8 % |
| instructions per second of audio | 1166.7 M | 734.7 M | −37.0 % |
| while a model plays | 100.71 | 52.07 | −48.3 % |
| DL4 / MM4 / FM4 | 109.4 / 111.4 / 74.1 | 55.9 / 50.0 / 51.6 | −48.9 / −55.1 / −30.3 % |
| **worst block** (64 samples at 48 kHz, 1333 µs long), quiet | 5099 µs | 862 µs | **−83.1 %** |
| worst block while a model plays | 626 µs | 164 µs | −73.7 % |
| worst block at a preset switch | 2598 µs | 728 µs | −72.0 % |
| worst block right after a project load | 222 µs | 230 µs | +3.5 % |
| block time, 99.9th percentile | 407 µs | 233 µs | −42.7 % |
| **allocations** per second of audio, all on the audio thread | 1692.8 | 100.9 | −94.0 % |
| the same while a model plays | 1471.7 | 0.65 | −99.96 % |
| bytes allocated per second of audio | 2508.5 KiB | 657.2 KiB | −73.8 % |
| **resident memory** with one pedal | 64 192 KiB | 22 612 KiB | **−64.8 %** |
| heap of one pedal | 45 734 KiB | 4 509 KiB | −90.1 % |
| peak resident memory (two pedals crossfading) | 116 428 KiB | 32 512 KiB | −72.1 % |
| **load**: CPU from a new instance to sound, quiet | 129.9 ms | 74.2 ms | **−42.9 %** |
| CPU of a project load, quiet | 114.6 ms | 71.6 ms | −37.6 % |
| CPU of a unit change, quiet | 131.3 ms | 70.0 ms | −46.7 % |
| `dlopen` of the benchmark's library, 41 times by turns | 2.30 ms | 2.44 ms | the same (quartiles overlap) |
| **VST3** `Box4.so` | 8 962 248 B | 5 032 616 B | **−43.8 %** |
| Standalone `Box4` | 8 985 576 B | 5 333 304 B | −40.6 % |

What is heard is the same to the bit: the 13 lines of the fixed renders and the 6 hashes of every benchmark run,
except the DL4's `-clocks` line (the instruction count its emulation stops at, see attempt 1). `fw4test` passes
with 65 checks. The one number that did not gain is the worst block right after a project load.

Within the 46.6 %, about 1 % either way is where the linker happened to put the code of the two builds (14, 16).

### Kept, in the order of the commits

| | change | what it was kept on (previous build against it) |
|---|---|---|
| 1+2 | JIT: no volatile program memory, no optimizer | CPU −20.7 %, worst block 5134 → 1528 µs |
| 4 | hidden symbols for the pedal and the emulator | CPU −17.2 % (76.49 → 63.31), worst block −17.0 %, VST3 −3.2 % |
| 5 | peripherals called directly while the DSP waits | CPU −1.5 %, instructions −3.1 % |
| 6 | 8051: interrupt test ends early | CPU −4.5 %, worst block −8.2 % |
| 7 | frame queues that keep their memory | allocations 1566.6 → 100.5 per s (a model playing: 1465.5 → 0.65) |
| 8 | JIT remembers the modes of the last register sets | CPU −2.3 % (60.17 → 58.80), instructions −1.9 % |
| 9 | pedal and emulator optimised at link time | CPU −4.9 % (58.87 → 55.96), instructions −4.2 %, VST3 −5.4 %, load −4 % |
| 10 | 8051: timers counted when something looks | CPU −3.7 % (58.34 → 56.20), instructions −3.0 % |
| 11 | 8051: step without closures, one jump table | CPU −0.9 and −1.05 %, instructions −2.0 % |
| 12 | 8051 running ahead asks for HREQ after a word only | heavy blocks −5 to −12 %, average the same |
| 14 | ESAI without its unused rings of frames | resident memory with one pedal 64 136 → 22 828 KiB, load −10.8 to −15.9 % |
| 13 | JIT's tables per mode in blocks of 64 KB | worst block −23.4 and −27.1 % (1142 → 875 µs) |
| 15 | Linux binaries without local symbols | VST3 −18.0 %, Standalone −18.6 % |
| 16 | JUCE's drawing and widgets built for size (Linux) | VST3 −25.2 %, Standalone −23.8 % |

### Not kept

| | change | numbers | why |
|---|---|---|---|
| 1 alone | no volatile program memory, optimizer still on | CPU −21.2 %, worst block +21.7 % | both first priority; kept only with 2 |
| 3 | `fastForward` without the 16-byte load | time −0.09 %, cycles +0.98 % | no gain |
| 8, first form | mode cache compared with `memcmp` | instructions −2.3 %, time +0.8 % | slower; replaced by the form that was kept |
| harness | 8051 timers adding all cycles at once | 0.07 % | below any floor (superseded by 10) |
| harness | the loop's wait test inlined by hand | instructions +0.3 / −0.3 / −1.2 % (DL4 / MM4 / FM4) | no gain on two of the three |
| harness | the 8051's interrupt table as constant data, alone | cycles +0.7 %, same instructions | noise (became part of 11) |
| harness | peripherals' devices only when due | instructions −2.7 to −4.3 % | not exact: the ESAI clock's delay depends on when it was last called |

### Reported, not made

- **The 8051 synced less often**: −8.3 % cycles at every 400 DSP instructions, −13.5 % at every 1066, on the
  harness. The samples differ. This is the large gain that changes the audio.
- **The emulator's `mlock`**: with the usual limit of 8 MiB it locks and populates exactly one area, 8 MiB and
  5 ms per pedal (resident memory with one pedal 22 592 → 14 396 KiB and load −6 to −7 % with the limit at 0). It
  is the emulator's own safety measure and works in full where the limit is raised, which could not be measured
  here.
- **Profile-guided optimisation** would place the hot code on purpose (worth up to 2 % by 14 and 16, probably
  more through its other effects), but it needs a run with firmware during the build, which the project's
  workflows cannot have.
- Windows and macOS were not built. 4 and 9 change how the pedal and the emulator are compiled on every platform
  (hidden visibility is ignored by MSVC; link-time optimisation is asked for through CMake where the compiler
  supports it); 15 and 16 are for Linux only; 13 has no effect on macOS.

### What still dominates

A second of audio now costs 52.5 ms of this processor. The audio thread, by `perf` (rough per function, see
Method): the DSP's generated code 26 %, the loop around it that tests for the DSP's two waits and calls it block
by block 25 %, the DSP's peripherals and interrupts 16 % (ten runs a frame, because the 8051 is synced that
often), the 8051 10 %, the way into and out of generated code 6 %, the JIT's mode check and run wrappers 4.5 %,
the coupling to the 8051 4.4 %, the plugin's own resampling and `processBlock` 3 %.

The worst block (862 µs) is the one in which a model change makes the JIT build a model's code again: the JIT and
asmjit, in user time. A start of a pedal (74 ms) is 1.5 s of the pedal's own time, emulated at the speed above.
Of the 15 544 KiB that a pedal adds to the process (7068 before it, 22 612 with it), 8192 are the one locked area
and 4509 heap.

## Later: the emulator patch of Echo Dock (2026-12-29, from 0f8a9c0, v0.5.2)

Echo Dock (https://github.com/60cycle/echodock) runs on the same emulator and went on from this patch. Its patch file
is taken over as it is, no code of Box4 changes. What helps here is what is on by default: 4 and 7 to 9 in
`sim/patches/README.md`. Measured as above (`ab`, 7 runs each, `--cpu 6`):

| | before | after | |
|---|---|---|---|
| **CPU per second of audio**, quiet | 52.34 ms | 49.00 ms | **−6.4 %** |
| DL4 / MM4 / FM4, quiet | 55.23 / 49.71 / 52.08 ms | 49.35 / 47.66 / 49.98 ms | −10.6 / −4.1 / −4.0 % |
| cycles, quiet | 255.5 M/s | 239.0 M/s | −6.5 % |
| instructions | 734.7 M/s | 669.8 M/s | −8.8 % |
| worst block, quiet | 866.7 µs | 894.0 µs | +3.2 % (cycles +6.8 %) |
| resident memory with one pedal | 22 584 KiB | 19 488 KiB | −13.7 % |
| load: CPU from a new instance to sound, quiet | 73.1 ms | 68.6 ms | −6.2 % |

Renders the same, except the `-clocks` lines of the DL4 and the MM4 (the instruction count the emulation stops at);
`fw4test` passes. The worst block, a model change in which the JIT builds a model's code again, got a little longer.
It is kept on the average.
