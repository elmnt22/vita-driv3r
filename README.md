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

> **The port's own source code is here too**, in [source](source), under the GPL 3.0. The game's code isn't, so the
> folder doesn't build the whole game. If you share the port, please link to this page, so people get the newest build
> and the right instructions. See [License](#license).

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

- **Your own copy of Driv3r for PC, European release, version 1.0.** The port
  needs its `Driv3r.exe` on the Vita, unchanged, and accepts two forms of it:
  - **6,365,184 bytes** (CRC32 `1A82EDA7`): as the original disc installs it
  - **4,136,960 bytes** (CRC32 `9B258660`)

  Any other `Driv3r.exe` is refused. The prep tool tells you whether yours is
  supported.
- The official **European Update** is **optional**: a plain install from the disc
  is enough. Most testing on the Vita was done with the updated game files. The
  update **replaces `Driv3r.exe` with one the port can't use** (13,324,288
  bytes). If you want its game files anyway, first copy the original to
  `Driv3r 1.0.exe` in the same folder: the prep tool finds it there and copies
  it to the Vita as `Driv3r.exe`. Already updated? Install the game from the disc
  again, without the update, and use that folder.
- A PC with Windows 10 or 11 for the prep tool. It is optional; you can also
  copy the files by hand.

### Vita side

- A **PS Vita** with **HENkaku / Ensō**. PS TV has not been tested.
- **VitaShell**, to install the VPK and copy files.
- **`libshacccg.suprx`** in `ur0:data/libshacccg.suprx`. The renderer
  compiles shaders on the console and needs it. Extract it with
  **ShaRKBR33D** if you don't have it.
- About **5.5 GB** free on the memory card: 5.1 GB for the game data, plus some
  room for the shader cache and saves.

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
  1. **Game:** choose the folder Driv3r is installed in. The tool can't read ISO
     files: install the game on your PC first. The tool checks whether
     your `Driv3r.exe` is the supported version, and whether files are missing or
     damaged.
  2. **Vita:** choose where the files go. For the memory card, connect the Vita
     and switch on USB mode in VitaShell (SELECT). For Wi-Fi, allow about
     half an hour to an hour (28 minutes in our test). Or pick a folder on the PC and copy it over yourself.
  3. **Copy:** it copies what the port needs to `data/driv3r` and checks it. Saves
     and settings already on the card stay as they are. If it is stopped, start it
     again and it goes on from there.
- **By hand:** copy the contents of your Driv3r folder (the one with
  `Driv3r.exe`, `Cities`, `FMV`, `Territory` and so on) to
  **`ux0:data/driv3r/`**. **Include `Driv3r.exe`.** The `.dll` files are not
  used. It is 5.1 GB.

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

- Frame rate: the target is 30 FPS, and most of our test drives stay close to
  it. It dips in busy places, most of all in Nice, and in the first seconds
  after a start.
- Controls: while driving, a button press shows on the screen after about 0.1
  seconds (measured on one Vita).
- In the first bright flash of an explosion, the edge of the fire against a car
  looks coarse. That keeps the game fluid.
- The game stands still for a moment (0.2 to 1.6 seconds) now and then: when
  you open the pause menu, restart, or when a mission ends.
- The game's gamma (brightness) setting has no effect.
- No mission has been played to its end on the Vita, so the story may stop
  somewhere. Most testing so far was in Take a Ride.
- Long sessions have not been tested; the longest recorded one is about
  16 minutes. Save often.
- Standby (the power button during play) and being arrested have not been
  tested.
- Dusk and night have been tried on the Vita only for a few minutes, in Miami. Boats and motorbikes have hardly
  been tried there, or not at all.
- PS TV has not been tested.
- Only the European v1.0 `Driv3r.exe` is accepted, in the two forms listed under
  [What you need](#what-you-need).
- The files of a plain install have only been tried briefly on the Vita: a few
  minutes each in Miami, Nice and Istanbul. The missions haven't been tried there
  with those files.
- The prep tool has copied the whole game to a real Vita over Wi-Fi (28 minutes
  in our test). Copying over USB has only been tested with a pretend Vita on a PC.
- If you stop a Wi-Fi copy, one unfinished file ending in `.part` stays on the
  card until you carry on with the copy.
- No online play.

---

## Reporting problems

The game writes a log every time you play. You don't have to switch anything on.

1. **Don't start the game again yet.** Every start writes a new log over the old
   one.
2. In VitaShell, go to `ux0:data/driv3r/` and copy **`log.txt`** to your PC, over
   USB or FTP. If there is a **`crash.txt`** that isn't empty, take that too. It
   is only written when the kubridge plugin is installed.
3. Open an [issue](https://github.com/elmnt22/vita-driv3r/issues/new/choose),
   fill in the form and drag the files in.

While you drive, the log is saved about once a minute. If something looks or
sounds wrong but the game still runs, open the pause menu before you close the
game, or the last minute may be missing.

The log holds technical details about the game: speed, memory, and the game
files it read. Please don't upload game files or your save folder.

---

## Credits

- **Driv3r** © 2004 Atari Interactive, Inc. Developed by Reflections
  Interactive. All trademarks belong to their owners.
- Port by **@tbgports**. Official downloads: <https://github.com/elmnt22>.
- Built with [pcrecomp](https://github.com/sp00nznet/pcrecomp) by sp00nz (MIT).
- Widescreen support ported from ThirteenAG's Driv3r fix in
  [WidescreenFixesPack](https://github.com/ThirteenAG/WidescreenFixesPack) (GPL 3.0).
- Libraries in the VPK:
  [vitaGL](https://github.com/Rinnegatamante/vitaGL) (changed) and
  [vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK) by Rinnegatamante
  (LGPL 3.0), [SceShaccCgExt](https://github.com/bythos14/SceShaccCgExt) by
  bythos14 (LGPL 2.1), [FFmpeg](https://ffmpeg.org) for the movies (LGPL 2.1 or
  later), [pthread-embedded](https://github.com/vitasdk/pthread-embedded)
  (changed, LGPL 2.1), math-neon by Lachlan Tychsen-Smith (MIT),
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

The port's own source code, in [source](source), is released under the
**[GNU General Public License 3.0](LICENSE)**. In plain words: you may use, change and
share it, also commercially, as long as you share your version's source code under the
same license and keep the credit. [LICENSE_SCOPE.md](LICENSE_SCOPE.md) has the details.

The license doesn't cover the game: its code, shaders and artwork inside the VPK belong
to their owners and are **not** in this repository. The window of the prep tool stays
under the [PolyForm Strict License 1.0.0](https://polyformproject.org/licenses/strict/1.0.0).
The v0.1.0-alpha downloads were packed before this change and still contain the older
license text.

Open-source libraries inside the VPK keep their own licenses, and our license
takes away none of the rights those give you, such as changing the LGPL
libraries; see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). If you received
this release (v0.1.0-alpha), you can ask for the files needed to relink it with
your changed version of those libraries: open an
[issue](https://github.com/elmnt22/vita-driv3r/issues). The offer is valid for at
least three years from the day of the release.
