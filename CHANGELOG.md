# Changelog

What changed for people who use Box4, newest first. Each release has one section, `## <version> (<date>)`;
its text becomes the release notes.

## 0.6.1 (2027-01-02)

- Fixed: *Update* in the bar could open the page of an older release when two came out close together. It now always opens the newest one.
- Nothing else changes. Your projects open with the same settings and sound the same.

## 0.6.0 (2027-01-02)

- After 7 days of use, a small note in the corner asks if you'd like to support the project on Ko-fi. *Later* puts it off for 30 days, *No thanks* ends it for good, also in Redbean and Echo Dock.
- The same top bar, settings and About panel as in Redbean and Echo Dock, its siblings from 60 Cycle. The bar keeps its size when you resize the window; only the pedal scales.
- *About Box4* also shows the version, and links to the project, its releases and its issues.
- Nothing changes in the sound, and your projects and stored presets load and play as before.

## 0.5.4 (2026-12-30)

- DL4 Loop Sampler: the echo in front of the looper now plays all the time, as on the pedal. Before, it was cut off while the loop was stopped or none was recorded yet.
- Everything else sounds as in 0.5.3, and your projects and stored presets load as before.

## 0.5.3 (2026-12-29)

- Lower CPU use, measured on Linux: a playing DL4 takes about 11 % less than in 0.5.2, an MM4 or FM4 about 4 % less.
- Each pedal takes about 3 MB less memory and starts a little faster.
- Nothing changes in the sound: on Linux the test renders are the same as in 0.5.2, bit for bit.
- Your projects and stored presets load and play as before.

## 0.5.2 (2026-12-25)

- Windows, standalone app: your MIDI map, the answered MIDI tip, the knob names and how you left the pedals are now still there after a restart. Before, they were lost when the app closed.
- On Windows the plugin now keeps these settings in `Box4.plugin.settings`, next to `Box4.settings`. What it had kept before is taken over.
- Nothing changes on Linux and macOS, and nothing in the sound.

## 0.5.1 (2026-12-25)

- Much lower CPU use. Measured on Linux (Ryzen 7 7700X, 48 kHz, blocks of 64 samples), a playing pedal takes 5 % of one processor core instead of 10 %, and the heaviest moment, when the pedal loads another model, takes 0.9 ms instead of 5.1 ms. On Windows the gain is smaller: in a test in a virtual machine the pedals took about 30 % less processor time. macOS has the same changes, but was not measured.
- Less memory: about 42 MB less for each pedal.
- Pedals start faster: starting one, in a new instance or when a project loads, takes about 40 % less processor time.
- The Linux download is smaller: 4.4 MB instead of 6.8 MB.
- Windows: a host that quits with Box4 still loaded now really ends. Before, its process could stay behind for ever; the standalone app was not affected.
- Nothing changes in the sound: on Linux and on Windows the test renders are the same as in 0.5.0, bit for bit.
- Your projects and stored presets load and play as before.

## 0.5.0 (2026-12-21)

- New: an expression pedal. The treadle beside the pedal rocks from heel to toe. Switched to **Plugged in**, every knob has a heel-down and a toe-down setting and the pedal blends between them, as on the hardware. Its position is a parameter, so the host can automate it.
- New: MIDI. A foot controller works the four switches, the expression pedal and the knobs. Out of the box, CC 80 to 83 or program change 0 to 3 press the switches and CC 11 moves the pedal. The **MIDI** button in the top bar shows what works each control, and a click there learns anything else. The Audio Unit takes no MIDI: use the VST3 for that, or the host's automation.
- New top bar: the three pedals in their colours, a display that says what the pedal is doing and what the switches do, and a settings button. Input, knob names, adding firmware and About are in the settings now. The window is a little less tall.
- New: **Restore factory presets…** in the settings gives the selected pedal its factory presets back. It asks first, and the other pedals keep theirs.
- New: Box4 tells you when a newer version is out, in the top bar. To find out it asks GitHub at most once a day while its window is open, with nothing but the installed version in the request. Nothing is downloaded or installed by itself, and the README says how to turn the check off.
- Knob values now always show.
- Your projects and stored presets load and play as before.

## 0.4.2 (2026-12-20)

- Much lower latency: Box4 now adds about half a millisecond (22 samples at 48 kHz), down from about 6 ms (280 samples). The host is told the new figure, so tracks stay lined up as before.
- CPU use is unchanged.
- Your projects and stored presets load and play as before.

## 0.4.1 (2026-12-19)

- Fixed on macOS: the standalone app heard nothing from any input, audio interfaces included, and never asked for microphone access. It now asks the first time it starts; allow it to play through Box4. The AU and VST3 were not affected.
- Fixed on Linux: the text in the top bar's buttons sat too high in them. It is now centred.
- Hosts now list Box4 under the vendor name 60 Cycle.
- Your projects and stored presets load and play as before.

## 0.4.0 (2026-12-08)

- New: each knob is named for what it does in the selected model, as in the pedal's manual, on all three pedals. TWEAK A and TWEAK B now say what they change, and hovering a knob tells what it does there. The **Names** button in the top bar switches back to the names printed on the pedal; the choice is kept for every instance.
- New: knobs that pick one of a few settings, such as filter type, vowel, waveform or number of steps, now turn from setting to setting, with a mark round the knob for each one and the setting's name under it.
- The wide layout is a little wider, so the longer names stand apart.
- Your projects and stored presets load and play as before.

## 0.3.3 (2026-12-07)

- Fixed: the delay crackled while you turned a knob, any knob on every model. The sound now changes without crackling as you turn.
- Nothing else changes: the modulation and filter pedals, your projects and your stored presets play as before.
- There is no 0.3.2 download: this release takes its place.

## 0.3.2 (2026-12-07)

- Fixed: the delay crackled while you turned a knob, any knob on every model. The sound now changes without crackling as you turn.
- Nothing else changes: the modulation and filter pedals, your projects and your stored presets play as before.

## 0.3.1 (2026-12-07)

- Fixed on macOS: Box4 crashed as soon as a pedal started, in Logic, in other hosts and in the standalone app. It happened right after adding the firmware, and from then on every time the host started. The firmware you added was fine and stays installed: nothing has to be added again.
- Nothing changes on Windows and Linux.

## 0.3.0 (2026-12-07)

- Fixed: the knobs now play exactly as set, on all three pedals. Box4 behaved as if an expression pedal were plugged in and half down, which held every knob back: the delay's Mix fully up stayed about half dry, and Delay Time and the other knobs never reached their full range. Mix fully up is now 100% wet, as on the pedal, and presets play exactly the sound stored in them.
- Your projects and stored presets load as before, but they may sound different now, because they play their real settings.
- New: the **Input** button in the top bar. **Auto** (the default): a signal on one input side only, such as a guitar on one channel, plays on both sides, as with one cable in the pedal's Left/Mono input. Real stereo stays stereo, and nothing is ever taken away. **Stereo**: left and right always stay apart.
- The window can now be resized to any shape; in a narrow window the knobs move under the selector. The pedal's state is now shown under the pedal, next to the switches.

## 0.2.1 (2026-12-06)

- Fixed on Linux: on most systems the Box4 window stayed empty, so there was no pedal and no way to add firmware. The pedal now appears, and nothing extra has to be installed.
- Linux: where WebKitGTK is not installed, Box4 now opens its plainer window instead of an empty one.
- Nothing changes on Windows and macOS.

## 0.2.0 (2026-12-06)

- New on macOS: Box4 is now also an Audio Unit, so it loads in Logic, GarageBand and other hosts that take Audio Units. Copy `Box4.component` from the macOS download to `~/Library/Audio/Plug-Ins/Components`; the README in the download has the details.
- The Audio Unit finds the firmware you already added for the VST3 or the app.
- Nothing changes on Windows and Linux.

## 0.1.0 (2026-12-06)

The first release.

- Runs the original firmware of the DL4 (1.03), MM4 (1.0) and FM4 (1.0) as a VST3 plugin and a standalone app, on Windows, macOS and Linux.
- You add your own firmware image once, by dragging it onto the plugin or with **Add ROMs…**: a `.bin`, a folder or a `.zip`. Every instance and project finds it again.
- Everything works as on the pedal: the model selector, the knobs, presets A, B and C (MM4 and FM4: also D), storing presets, tap tempo and the DL4 Loop Sampler.
- Each pedal keeps its own settings and stored presets. A project saves all three, without the firmware.
