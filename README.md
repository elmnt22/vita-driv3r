# Driv3r — Vita Edition

A native PlayStation Vita port of **Driv3r** (2004) that runs the PC game's
own data on the console: Miami, Nice and Istanbul, the missions, Take a
Ride, the cars, menus, HUD, music and movies.

The goal is to play like the PC game. Its program was translated to C ahead of
time and compiled for the Vita, and the busiest parts are being rewritten by
hand to behave the same. There is no emulation while you play. Graphics, sound,
controls, movies and files go through new Vita code.

> **Status: alpha (v0.1.0-alpha).** This is a test build. Expect crashes,
> glitches and frame drops. **No mission has been played to its end on the Vita
> yet.** Please report problems with your log file (see
> [Reporting problems](#reporting-problems)).

> **No game data is included.** You need your own legally owned copy of
> Driv3r for PC. This project is not affiliated with, authorized or endorsed
> by Atari, Reflections Interactive or Ubisoft.

> **This repository holds releases only.** If you share the port, please link to this page, so
> people get the newest build and the right instructions. See
> [License](#license).

Disclosure: Whilst I know a bit of programming and coding, I used AI to help accelerate areas of this port that otherwise would have taken me forever. AI used was Claude Opus.

---

## Contents

- [What works](#what-works)
- [What you need](#what-you-need)
- [What's in the download](#whats-in-the-download)
- [Installation](#installation)
- [Controls](#controls)
- [Settings](#settings)
- [Known issues](#known-issues)
- [Reporting problems](#reporting-problems)
- [Credits](#credits)
- [License](#license)

---

## What works

Seen working on a real Vita:

- **The three cities** in Take a Ride, by day, with traffic, pedestrians and
  police.
- **The missions load and start**, every one of them, with their cutscenes. How
  they play to the end is not tested.
- **Menus, HUD, music, speech, sound effects and movies** from your own files.
- **Widescreen** at the Vita's 960x544.
- **Vita controls**, in a car and on foot, which you can change in a text file.
- **Profile and replay names** typed on the Vita's own keyboard.
- **Cheats** listed in the menu, without codes.

What doesn't work well, or hasn't been tested, is under
[Known issues](#known-issues).

---

## What you need

### PC side

- **Your own copy of Driv3r for PC, European release, version 1.0.** The port is
  made from one `Driv3r.exe` only: **exactly 4,136,960 bytes** (CRC32
  `9B258660`). It needs that file on the Vita and won't start with another one.
  The prep tool tells you whether yours is supported.
  The disc and download versions have not been compared, so run the check before
  you copy anything.
- The official **European Update** is recommended for the data files: that is
  what the port was tested with. The update may replace `Driv3r.exe`, so **keep
  a copy of the original exe before you update** and use that copy.
- A PC with Windows 10 or 11 for the prep tool. It is optional; you can also
  copy the files by hand.

### Vita side

- A **PS Vita** with **HENkaku / Ensō**. PS TV has not been tested.
- **VitaShell**, to install the VPK and copy files.
- **`libshacccg.suprx`** in `ur0:data/libshacccg.suprx`. The renderer
  compiles shaders on the console and needs it. Extract it with
  **ShaRKBR33D** if you don't have it.
- About **5 GB** free on the memory card for the game data, plus some room
  for the shader cache and saves.

---

## What's in the download

`Driv3rVitaPrep.zip` is the prep tool for your PC. It holds no game files.

`Driv3rVita.vpk` contains:

- the port's program. It includes the game's original program code, translated
  for the Vita, together with the port's own code and the
  [libraries](#credits) it uses;
- shader sources translated from the game's own shaders;
- the icon and LiveArea pictures, which use artwork of the game.

It does **not** contain the game's movies, music, sounds, textures, models,
cities or missions. Those come from your own copy, and the port doesn't run
without them.

---

## Installation

### 1. Install the VPK

Download **`Driv3rVita.vpk`** from the
[Releases](https://github.com/elmnt22/vita-driv3r/releases) page and install it
with VitaShell. It shows up as **Driv3r** (title ID `DRVR00003`).

### 2. Check and copy the game

- **With the prep tool:** download **`Driv3rVitaPrep.zip`** from the same page,
  unpack the whole zip into a folder and start `Driv3r Vita Prep.exe`. Windows
  may warn you, because the program isn't signed. It only reads your game folder.
  1. **Game:** choose the folder Driv3r is installed in. The tool checks whether
     your `Driv3r.exe` is the supported version, and whether files are missing or
     damaged.
  2. **Vita:** choose where the files go. For the memory card, connect the Vita
     and switch on USB mode in VitaShell (SELECT). Wi-Fi works too, but is slower,
     or pick a folder on the PC and copy it over yourself.
  3. **Copy:** it copies what the port needs to `data/driv3r` and checks it. Saves
     and settings already on the card stay as they are. If it is stopped, start it
     again and it goes on from there.
- **By hand:** copy the contents of your Driv3r folder (the one with
  `Driv3r.exe`, `Cities`, `FMV`, `Territory` and so on) to
  **`ux0:data/driv3r/`**. **Include `Driv3r.exe`.** The `.dll` files are not
  used. USB mode is much faster than FTP for the 4.8 GB.

### 3. Play

Start **Driv3r** from the LiveArea. The **first start takes longer**: the Vita
prepares the shaders behind a progress screen, about a minute in our tests.
Later starts reuse them.

If a message about `Driv3r.exe` or missing game files appears, run the prep
tool on your PC folder. The details are in `ux0:data/driv3r/log.txt`.

---

## Controls

### Driving

| Vita | Action |
|---|---|
| Left stick / D-pad | Steer (bikes: up/down shifts weight) |
| Cross | Accelerate |
| Square | Brake / reverse |
| Triangle | Handbrake |
| Circle | Burnout |
| L | Exit vehicle |
| R | Horn / bail / shoot |
| Right stick left / right / down | Look left / right / behind |
| Select | Change camera |
| Start | Pause / map |

### On foot

| Vita | Action |
|---|---|
| Left stick | Move |
| Right stick | Aim |
| Cross | Jump |
| Square | Change weapon |
| Circle | Reload |
| Triangle | Gun out / away |
| R | Fire |
| L | Crouch / roll |

### Menus

| Vita | Action |
|---|---|
| D-pad | Move |
| Cross | Select |
| Circle or Start | Back |

Names for profiles and replays are typed on the Vita's own keyboard. If you
close it without a name, the pad types instead: up and down pick the letter,
right adds one, left removes one, Cross accepts.

The bindings are written to `ux0:data/driv3r/controls.ini` on first start
and can be edited there.

---

## Settings

- **`ux0:data/driv3r/controls.ini`**: the pad bindings (see above).
- **`ux0:data/driv3r/widescreen.ini`**: widescreen options, and `SkipIntro`
  (1 skips the logos at the start).
- **Cheats**: every cheat is listed under **Options > Cheats** and can be
  switched on or off without codes. Note that some cheats, such as
  Immunity, stop the police from chasing you.

---

## Known issues

- Frame rate drops below 30 FPS in busy scenes, especially in Istanbul.
- The game stands still for a moment (0.2 to 0.4 seconds) when you open the
  pause menu or restart.
- No mission has been played to its end on the Vita, so the story may stop
  somewhere. Most testing so far was in Take a Ride.
- Long sessions have not been tested; the longest recorded one is about
  10 minutes. Save often.
- Standby (the power button during play) has not been tested.
- Night drives, boats and motorbikes have hardly been tried on the Vita, or not
  at all.
- PS TV has not been tested.
- Only the one European v1.0 `Driv3r.exe` is accepted.
- The prep tool has been tested with pretend memory cards and Wi-Fi servers on a
  PC, not yet with a real Vita.
- If you stop a Wi-Fi copy, one unfinished file ending in `.part` stays on the
  card until you carry on with the copy.
- No online play.

---

## Reporting problems

Open an [issue](https://github.com/elmnt22/vita-driv3r/issues) and attach:

- `ux0:data/driv3r/log.txt`
- `ux0:data/driv3r/crash.txt`, if the game crashed (written when the
  kubridge plugin is installed)
- the release version, and what you were doing when it happened

---

## Credits

- **Driv3r** © 2004 Atari Interactive, Inc. Developed by Reflections
  Interactive. All trademarks belong to their owners.
- Port by **@tbgports**. Official downloads: <https://github.com/elmnt22>.
- Built with [pcrecomp](https://github.com/sp00nznet/pcrecomp) by sp00nz (MIT).
- Libraries in the VPK:
  [vitaGL](https://github.com/Rinnegatamante/vitaGL) (changed) and
  [vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK) by Rinnegatamante
  (LGPL 3.0), [SceShaccCgExt](https://github.com/bythos14/SceShaccCgExt) by
  bythos14 (LGPL 2.1), [FFmpeg](https://ffmpeg.org) for the movies (LGPL 2.1 or
  later), [pthread-embedded](https://github.com/vitasdk/pthread-embedded)
  (LGPL 2.1), math-neon by Lachlan Tychsen-Smith (MIT),
  [taiHEN](https://github.com/yifanlu/taiHEN) by yifanlu (MIT),
  [zlib](https://zlib.net) (zlib license) and
  [newlib](https://github.com/vitasdk/newlib) (BSD and similar).
- [VitaSDK](https://vitasdk.org), VitaShell and HENkaku / Ensō by TheFloW, Team
  molecule and contributors, ShaRKBR33D, and the Vita homebrew community.

The full third-party notices are in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

Our changes to vitaGL are in
[third_party/driv3r-changes.patch](third_party/driv3r-changes.patch), and the
FFmpeg settings in [third_party/CONFIGURE.md](third_party/CONFIGURE.md).
Players don't need either.

---

## License

The port's own parts are released under the
**[PolyForm Strict License 1.0.0](https://polyformproject.org/licenses/strict/1.0.0)**
(see [LICENSE.md](LICENSE.md)). In plain words: you may use them for
noncommercial purposes, such as playing at home. **Commercial use, changed
versions and passing on copies are not allowed**; share the link to this page
instead. The license gives no rights to the game itself.

Open-source libraries inside the VPK keep their own licenses, and our license
takes away none of the rights those give you, such as changing the LGPL
libraries; see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). If you received
this release (v0.1.0-alpha), you can ask for the files needed to relink it with
your changed version of those libraries: open an
[issue](https://github.com/elmnt22/vita-driv3r/issues). The offer is valid for at
least three years from the day of the release.
