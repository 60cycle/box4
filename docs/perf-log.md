# Performance log

Branch `perf/refactor`, started from `efc0964` (v0.5.0). Every attempt is listed here, kept or not, with the
numbers it was judged on. Priorities, in this order: CPU time per second of audio (average, worst block), memory
taken on the audio thread and memory in all, load time, binary size.

## Method

- **Correctness**: `fw4test ~/.config/Box4/roms` passes (exit 0), and every hash in `plugin/test/renders.sha256`
  stays as it is. `tools/bench.py render` compares the 10 fixed renders, and every benchmark run compares the 6
  hashes of what it played. The reference was written from the unchanged tree; three runs of it gave the same
  hashes, at different processors.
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
| memory | 64.5 MB RSS with one unit, 45.7 MB of it heap; 116.7 MB peak in the run |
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

