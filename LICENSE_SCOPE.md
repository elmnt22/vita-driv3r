# What the license covers

Copyright (c) 2026 @tbgports (https://github.com/elmnt22)

The port's own source code, in the folder [source](source), is free software: you can redistribute it and/or modify it
under the terms of the **GNU General Public License, version 3**, as published by the Free Software Foundation. The full
text is in [LICENSE](LICENSE). It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without
even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

## Exceptions inside `source`

- `source/pcrecomp-changes.patch` changes [pcrecomp](https://github.com/sp00nznet/pcrecomp) by sp00nz and is under
  pcrecomp's own MIT license.
- `source/src/runtime/widescreen.c` is a port of ThirteenAG's Driv3r fix from
  [WidescreenFixesPack](https://github.com/ThirteenAG/WidescreenFixesPack) (GPL 3.0).
- Other work the code builds on is listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Additional permission (GNU GPL version 3, section 7)

If you modify this program, or any covered work, by linking or combining it with the program code of the game Driv3r
(also in translated form) or with Sony's system libraries and shader compiler for the PlayStation Vita, @tbgports, as
copyright holder of the port's own code, gives you permission to convey the resulting work as far as that code is
concerned. This can't and doesn't give you any right to the game's or Sony's code, or to code by others.

## Additional terms (GNU GPL version 3, section 7 b, c and e)

- Keep the copyright notices and the credit to @tbgports in the source files and in the legal notices.
- Mark changed versions as changed, and don't present them as the original or as made by @tbgports.
- The name @tbgports and its logo are not licensed for use as the name or logo of changed versions.

## What the GPL does not cover

- **The game.** Driv3r, its program code, data, names, shaders and artwork belong to their owners. That includes the parts
  of its program that are translated for the Vita inside `Driv3rVita.vpk`. They are not in this repository, and nothing
  here grants any right to them. You need your own legal copy of the game.
- **The VPK as a whole**, because it contains those parts.
- **The window of the prep tool** (`Driv3r Vita Prep.exe`), which other ports use too. It stays under the
  [PolyForm Strict License 1.0.0](https://polyformproject.org/licenses/strict/1.0.0), as its zip says. The Driv3r part of
  the tool is in `source/prep`, under the GPL.
- **Third-party libraries**, which keep their own licenses.

The downloads of v0.1.0-alpha were packed before this change and still name the PolyForm Strict License for all of the
port's own parts. For the code in `source`, the GPL applies.

This is an unofficial, fan-made port. It is not affiliated with or endorsed by the owners of the game.
