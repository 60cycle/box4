<p align="center">
  <a href="https://github.com/60cycle"><picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/60-cycle-logo-light.svg">
    <img src="docs/60-cycle-logo-dark.svg" alt="60 Cycle" width="200">
  </picture></a>
</p>

<h1 align="center">Box4</h1>

<p align="center">
  <b>Runs the original DL4, MM4 and FM4 firmware on an emulated 8051 + DSP56300.</b><br>
  VST3, Audio Unit and standalone app for Windows, macOS and Linux. Bring your own firmware.
</p>

<p align="center">
  <a href="https://github.com/60cycle/box4/releases/latest"><img src="https://img.shields.io/github/v/release/60cycle/box4?color=b87718" alt="Latest release"></a>
  <a href="#legal"><img src="https://img.shields.io/badge/license-AGPL--3.0-b87718" alt="License: AGPL-3.0"></a>
  <a href="https://ko-fi.com/patrickiel"><img src="https://img.shields.io/badge/Ko--fi-support-b87718?logo=ko-fi&logoColor=white" alt="Support on Ko-fi"></a>
</p>

An audio plugin (VST3, Audio Unit on macOS, and standalone app) that runs the original firmware of three classic 4-button stompboxes: a delay, a modulation and a filter pedal. It doesn't model the sound; it runs the pedal's own program, so the sound is the pedal's.

You supply the firmware: the image read from your pedal's EPROM chip. The plugin contains none.

https://github.com/user-attachments/assets/b45ee04c-2ee2-4128-a9f6-e96d081a50ad

<p>
  <img src="docs/dl4.png" alt="The delay face" width="32%">
  <img src="docs/mm4.png" alt="The modulation face" width="32%">
  <img src="docs/fm4.png" alt="The filter face" width="32%">
</p>

## What it needs

- **Windows** 10 or 11, 64-bit. Nothing else has to be installed.
- **macOS** 10.15 or later, on Apple Silicon or Intel.
- **Linux** on x86-64 with glibc 2.35 or later: Ubuntu 22.04, Debian 12, Fedora 36 or anything newer.
- A host that loads VST3 plugins or, on macOS, Audio Units (Logic, GarageBand), or the standalone app.
- Any processor these systems run on is fast enough: one instance takes about a twentieth of one core of a current desktop processor, and a few times that on an old laptop.

The pedal's face is drawn by the system's web view: WebView2 on Windows (part of Windows 11, and on nearly every Windows 10), WebKitGTK on Linux (`libwebkit2gtk-4.1` or `-4.0`). Where it is missing the plugin still works, with a plainer window.

## Install

Copy `Box4.vst3` to your VST3 folder:
- Linux: `~/.vst3`
- Windows: `C:\Program Files\Common Files\VST3`
- macOS: `~/Library/Audio/Plug-Ins/VST3`

For Logic, GarageBand and other hosts that load Audio Units, copy `Box4.component` to `~/Library/Audio/Plug-Ins/Components` instead. They find it the next time they start.

Or run the standalone `Box4` app.

macOS blocks downloads that are not signed with a paid Apple developer certificate, and Box4 is not. Allow it once in the Terminal, after copying it:

```
xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/VST3/Box4.vst3
```

For the Audio Unit and the app, the same with the path to `Box4.component` or `Box4.app`.

## Add your firmware

Open the plugin and drag the image onto it, or click **Choose files…**. Later, **Add firmware…** in the settings (the button at the top right) adds more.
- A single `.bin`, a whole folder or a `.zip` all work; the plugin finds the images inside.
- Each file is checked by SHA-256. Only these images are accepted:

  | Pedal | Version | SHA-256 |
  |---|---|---|
  | DL4 | 1.03 | `821eac30cd04b05d3a76b717f95bbb8f06892deb25b7aec285296ce27872ab07` |
  | MM4 | 1.0 | `fc4a5eeb00133c732254fc5883f1489b7beda0c385bd28ab1825a36a502cadc3` |
  | FM4 | 1.0 | `278b4cd6dbe9c27699845f8d4220b8a797449465c32def7467184fc72575d04c` |

- You only do this once. Accepted images are copied to a private folder on your computer and found again by every instance and project:
  - Linux: `~/.config/Box4/roms`
  - Windows: `%APPDATA%\Box4\roms`
  - macOS: `~/Library/Box4/roms`

### Getting the firmware image (from your own pedal)

The firmware is a 64 KB EPROM (27C512 type, 28-pin, in a socket) on the pedal's main board.

1. Unplug the pedal, open the bottom plate and lift the chip carefully out of its socket. Note which way it faces.
2. Read it with any EPROM programmer (TL866, T48 or similar) as a **27C512** and save the result as a `.bin` file.
3. Put the chip back the same way round.

If the plugin says *unknown image*, the read was probably bad (check the chip type and the pins' contact) or your pedal has a version that hasn't been tested. The message shows the file's SHA-256.

## Using it

1. **Pick the pedal** with the DL4 / MM4 / FM4 buttons at the top left. A pedal with no image yet shows **+**: click it to add one.
2. **Play.** Everything works as on the pedal:
   - Turn the selector to choose a model.
   - Press **A**, **B** or **C** (MM4 and FM4: also **D**) to switch the effect on with that preset. The selector and knobs move to the preset's settings. Press the lit one again to switch the effect off (bypassed signal passes through).
   - Hold a preset switch for 3 seconds to store the sound you hear in that preset. Its LED flashes when it is stored.
   - **Restore factory presets…** in the settings gives the selected pedal its factory presets back, as the pedal's own factory reset does: the presets you stored on it are replaced, the pedal starts again with the effect off, and the knobs stay where they are. The other pedals keep theirs. Box4 asks first; a project saved before still has the old presets.
   - The display at the top says what the pedal is doing (*Preset A*, *Preset A edited*, *Off*) and what the switches do about it.
   - DL4: tap **TAP** for tempo. The MM4 and FM4 have no tap tempo: their fourth switch is preset **D**.
   - DL4 **Loop Sampler** (the last selector position): **A** records, and while the loop plays it overdubs. **B** plays and stops. **C** plays the loop once; while the loop plays, C stops it at the end of the pass. **TAP** switches half speed on and off. Two quick taps on **TAP** (within about 0.3 s) reverse the loop.
   - Each knob: drag up and down, Shift for fine control, double-click for the middle position. Its setting shows under its name; hover it to see what it does in the selected model.
   - **Input**, in the settings (the button at the top right). Stereo in, stereo out, as on the pedal.
     - **Auto** (the default): a signal on one input side only, such as a guitar on the left channel, plays on both sides, as with one cable in the pedal's Left/Mono input. A side counts as empty when it stays below -80 dB for half a second; as soon as both sides play, they stay apart. Nothing is ever taken away from a stereo input.
     - **Stereo**: left and right always stay apart, as they come.
   - **Levels**: with the effect on, the DL4 and MM4 play the dry signal about 5 dB below the bypassed level, even with Mix fully down, as the real pedals do. Their firmware sets the dry level this way, and many owners mod their pedals to make it up. The FM4 plays the dry signal at full level. The DL4's Tube Echo, Tape Echo and Sweep Echo also compress loud signals, as their firmware models it. Line-level sources such as synths lose more on those three: turn them down going into Box4 and make up the level after it.

Each pedal keeps its own settings. When you switch to another pedal and back, the selector, the knobs and the lit preset are as you left them, whether you stored them in a preset or not. The presets stored on each pedal are kept as well.

A project saves all of this for the three pedals, and which one is chosen. It never contains the firmware.

The plugin also remembers how you left the pedals when no project restores them: a new instance, or the standalone app after a restart, starts with the pedal you used last and all three as they were. This is kept in `Box4.settings` (on Windows `Box4.plugin.settings`), in the folder that holds `roms`.

### Expression pedal

The pedals have an expression pedal input, and Box4 has a pedal for it beside the box: the **treadle** on the right.

- **Plugged in** off (the default) is an empty jack. Each knob then sets one setting, as on the pedal with nothing plugged in.
- Drag the treadle to rock the pedal (Shift for fine control), or switch **Plugged in** on. Plugged in, every knob has two settings, one for heel down and one for toe down, and the pedal blends between them. While the treadle is in its lower half the knobs set the heel-down settings, in its upper half the toe-down ones; **HEEL** and **TOE** under the treadle say which, and a click on either takes the treadle to that end.
- To set one up: treadle at heel, set the knobs; rock to toe, set them again. Hold a preset switch for 3 seconds to store both in that preset.
- Pulling the pedal out makes the toe-down settings the same as the heel-down ones, as the pedal's firmware does.
- The knobs show what plays: when the pedal moves, a knob whose heel and toe settings differ turns with it. Take hold of a knob while the treadle is between heel and toe, and the treadle goes to the end whose setting that knob sets (heel from its lower half, toe from its upper half), so that the knob shows what you hear as you turn it.
- The pedal's position is a parameter (**Expression**), so the host can automate it, and so is **Expression Pedal** (plugged in or not). Both are saved with the project, and so are the toe-down settings of each pedal.

### MIDI

A MIDI foot controller can work the four switches, the expression pedal and the knobs. In the standalone app, choose the MIDI input under **Options**; in a DAW, route a MIDI track to Box4. The Audio Unit takes no MIDI: as a MIDI effect, Logic would no longer find it in projects made with earlier versions. Use the VST3 for MIDI there, or the host's automation of the parameters.

Out of the box, on any MIDI channel:

| Control | MIDI |
|---|---|
| Switch A, B, C, TAP / D | CC 80, 81, 82, 83, or program change 0, 1, 2, 3 |
| Expression pedal | CC 11; it plugs the pedal in when it moves |
| Knobs | none |

- **MIDI** in the top bar shows the map: every switch, knob and the treadle shows what works it. Click one, then press the switch or move the control on your MIDI device (Esc cancels); **Done** or Esc ends the map. The light on the button blinks when MIDI comes in, so you can see that your controller reaches Box4.
- **Right-click** a switch, a knob or the treadle for the rest: **Learn MIDI…**, then press the switch or move the control on your MIDI device (Esc cancels). **Forget MIDI** takes it away; **All MIDI back to the defaults** restores the table above.
- **Expression pedal range:** not every MIDI pedal sends all of 0 to 127. Right-click the treadle, choose **Learn MIDI pedal and its range…**, then rock your pedal from heel to toe and back and hold it still; Box4 takes the controller it sends and the lowest and highest values as heel and toe (Enter ends it at once). **Invert** is for a pedal that sends its highest value at heel; **Full range** forgets a learned range. Knobs have **Invert** too.
- A switch's CC is held down while the value is 64 or more and lets go below that, as your foot on the pedal's own switch, so holding it 3 seconds stores a preset. Some foot controllers send one message per press, or on and off on alternate presses: for those, tick **Latching switch** in the menu, and every message is one press. Learning a switch sets this for you: press and let go, and Box4 sees which kind it is.
- The MIDI settings are the same for every instance and project, and are kept in the same settings file.

## Updates

Box4 tells you when a newer version is out: *Update x.y.z* appears in the bar at the top, left of **MIDI**. Click it to open the release page in your browser, and download and install it as the first time. Click × to skip that version; you hear about the next one. Nothing is downloaded or installed by itself.

To find out, Box4 asks GitHub for the latest release, at most once a day and only while its window is open. The request contains nothing but the installed version. What it found is kept in `update.json`, in the folder that holds `roms`. To turn the check off, put `"check": false` in that file, for example `{ "check": false }`. On Linux the check needs libcurl, which nearly every system has; without it there is no check.

## The note about Ko-fi

Box4 is free. Once you have used it on 7 different days, a small note in the corner asks if you'd like to support it on Ko-fi. It comes at most once in 30 days and 3 times in all, and never again after *No thanks* or a visit to Ko-fi. Redbean and Echo Dock share the count and your answer, so you aren't asked by each of them. They are kept in `support.json`, in the folder `60 Cycle` in your application data folder, and nothing is sent anywhere. To turn the note off beforehand, put `{ "ask": false }` in that file.

## Limits

- One instance takes about a twentieth of one core of a current desktop processor, because it runs two emulated processors in real time. Changing the model takes about a millisecond more for a moment; at very small buffer sizes (64 samples) on a slow machine that can be heard as a click.
- Latency is about half a millisecond (22 samples at 48 kHz), reported to the host.
- The MM4 and FM4 model names follow the order printed on the pedals. Which sound sits at which position has not been compared with a real unit.
- The pedals' alternate bypass with trails, a power-up option, cannot be reached. The other one, the factory reset, is **Restore factory presets…** in the settings.

## Building

Requirements: CMake ≥ 3.22, a C++17 compiler, and on Linux the WebKitGTK 4.1, GTK 3 and libcurl development packages.

```
git clone --depth 1 --branch 8.0.15 https://github.com/juce-framework/JUCE third_party/JUCE8
git -C third_party/JUCE8 apply ../../plugin/patches/juce8-linux-webview.patch
git clone https://github.com/dsp56300/dsp56300 third_party/dsp56300
git -C third_party/dsp56300 checkout 5694221
git -C third_party/dsp56300 submodule update --init --recursive
git -C third_party/dsp56300 apply ../../sim/patches/dsp56300-dl4.patch
cmake -S plugin -B plugin/build -DCMAKE_BUILD_TYPE=Release
cmake --build plugin/build --target FW4_All
```

The results are in `plugin/build/FW4_artefacts/Release/`: the VST3 and the standalone app, and on macOS the Audio Unit as well.

## Layout

| Path | Contents |
|---|---|
| `sim/` | The pedal: 8051 controller core, board wiring, and the DSP on the dsp56300 emulator. `pedalsim` is a command-line version. |
| `plugin/` | The JUCE plugin: audio, resampling, ROM library, and the WebView editor. |
| `ui/index.html` | The editor page. Open it in a browser to preview it (`?unit=mm4&demo`). |
| `tools/` | Analysis scripts used while reverse-engineering. |

## Legal

- **License:** Copyright © 2026 Patrick Demichiel. The code here is free software under the GNU General Public License, version 3 or later ([LICENSE](LICENSE)). A built plugin also contains JUCE 8 (AGPLv3) and dsp56300 (GPLv3), so binaries are distributed as a whole under the GNU Affero General Public License, version 3 ([LICENSE-AGPL-3.0](LICENSE-AGPL-3.0)). There is no warranty.
- **Source code:** https://github.com/60cycle/box4. The changes made to dsp56300 are in `sim/patches/`.
- **Third-party components:** listed in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md). If you pass a binary on, include its `licenses` folder; `plugin/collect-licenses.sh <folder>` creates it.
- **Firmware:** none is included or downloaded. The firmware is © its owner; use an image read from a pedal you own.
- **Trademarks:** Line 6, DL4, MM4 and FM4 are trademarks of Yamaha Guitar Group, Inc., named here only to say which firmware the plugin runs. Box4 is an independent project, not affiliated with or endorsed by Yamaha Guitar Group or Line 6. VST is a registered trademark of Steinberg Media Technologies GmbH.

## 60 Cycle

Box4 is part of [60 Cycle](https://github.com/60cycle): free audio plugins and guitar rigs. Its siblings run original firmware too:

- [Redbean](https://github.com/60cycle/redbean): a guitar amp modeler, from the PODxt firmware.
- [Echo Dock](https://github.com/60cycle/echodock): a delay, from the Echo Park DSP program.
