# Local changes to dsp56300

`dsp56300-dl4.patch` applies to dsp56300 at commit 5694221 (GPLv3, https://github.com/dsp56300/dsp56300).
Apply with `git -C third_party/dsp56300 apply ../../sim/patches/dsp56300-dl4.patch`.

1. `SHI::setCallbackPoll` (shi.h/.cpp): a host hook, called when the DSP reads HCSR while its receive FIFO is
   empty. The DL4 busy-waits for the next SPI word inside its SHI interrupt, a long interrupt during which the
   emulator runs no peripherals; the hook lets the host (the emulated 8051) clock the word in.
2. `SHI::exchange(word, raiseInterrupt = true)`: a word delivered while the DSP polls must not raise the receive
   interrupt again. The emulator queues it as an event and would serve it after the word has been taken.
3. `DmaChannel::setDCR` (dma.cpp): writing the same DCR again with DE set finishes the pending DE-triggered transfer
   and starts the next. The DL4 moves one delay-line word per DCR write inside its audio interrupt.
4. `Jit::checkModeChange` (jit.cpp/.h): the JIT keeps the last four sets of the registers its mode is made of (the
   M registers and some bits of the SR) with the mode that came out of them, and works the mode out only for a set
   it has not seen. The pedals check the mode six times per sample and go between two sets. The registers are read
   one by one on purpose, see the comment there. After code that wrote the SR and no M register it compares the SR's
   bits only, and a block that may change the mode jumps to the check at its end instead of being wrapped in a
   function of its own.
5. `Peripherals56362(…, _audioRingBuffers = true)` (peripherals.h/.cpp, esai.h/.cpp, esxi.h, audio.cpp,
   dsp56kBase/ringbuffer.h): with `false` the ESAI is made without its two rings of audio frames. They are 42 MB,
   filled with zeros when the peripherals are made, and a host that sets the ESAI's two frame callbacks itself, as
   the pedal does, never uses them. The default keeps them.
6. `JitBlockChain` (jitblockchain.cpp): the two tables that each JIT mode keeps over program memory are mapped in
   blocks of 64 KB instead of 16384 entries (128 KB and 256 KB). A block is filled when it is first used, on the
   thread that runs the DSP: with the large blocks a new mode cost some 225 page faults in one audio block.
7. The interpreter's opcode cache (dsp.cpp), 3 MB, is made when the interpreter first runs. The JIT never needs it.
8. DMA (dma.cpp/.h, memory.cpp/.h): a DE-triggered single word that is moved again and again, as the DL4 does for its
   delay line, takes a short path.
9. Peripheral registers (peripherals.h/.cpp, jitmem.cpp): generated code that knows the address calls a function for that
   one register, or stores the value itself where a write does nothing else.
10. Fixes: the CCR is brought up to date in front of a branch of which only one side is linked, and in front of a NORM.
11. Off by default, and not used here: `Dma::setInstantWords`, `JitTrampoline::execUntilStopped` and `stop`, and in
    `JitConfig` `chainLongInterruptBlocks`, `countCycles` and `ccrReadAcrossBranches`. Echo Dock, which has the same
    patch file, turns them on. Some of them rest on what its program does, so for the pedals each would have to be
    checked against the three programs first.


Anything distributed with these changes is GPLv3 and must ship this source.
