# Third-party notices

The program in `Driv3rVita.vpk` contains these libraries. Each keeps its own license. The full texts are in
[third_party/licenses](third_party/licenses).

| Library | What for | License | Text |
|---|---|---|---|
| [vitaGL](https://github.com/Rinnegatamante/vitaGL), commit cdbba42, **changed** | drawing | LGPL 3.0 | `vitaGL-COPYING.LESSER.txt`, `GPL-3.0.txt` |
| [vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK) | compiling shaders | LGPL 3.0 or later | the same two |
| [SceShaccCgExt](https://github.com/bythos14/SceShaccCgExt) | shader compiler extensions | LGPL 2.1 | `SceShaccCgExt-LICENSE.txt` |
| [FFmpeg](https://ffmpeg.org) 7.1, Bink decoder only | movies | LGPL 2.1 or later | `FFmpeg-COPYING.LGPLv2.1.txt` |
| [pthread-embedded](https://github.com/vitasdk/pthread-embedded), **changed** | threads | LGPL 2.1 | `pthread-embedded-COPYING.LIB.txt` |
| [math-neon](https://github.com/Rinnegatamante/math-neon) | maths | MIT | `math-neon-LICENSE.txt` |
| [taiHEN](https://github.com/yifanlu/taiHEN) (link stubs) | system calls | MIT | `taiHEN-LICENSE.txt` |
| [zlib](https://zlib.net) | checksums | zlib | `zlib-LICENSE.txt` |
| [newlib](https://github.com/vitasdk/newlib) | C library | BSD and similar | `newlib-COPYING.NEWLIB.txt`, `newlib-COPYING.LIBGLOSS.txt` |
| libgcc, libstdc++ (GCC) | compiler run-time | GPL 3.0 with the runtime exception | `GPL-3.0.txt`, `gcc-runtime-exception.txt` |
| [pcrecomp](https://github.com/sp00nznet/pcrecomp) by sp00nz | translation tools and Windows layer | MIT | `pcrecomp-LICENSE.txt` |

## Work the port's own code builds on

- `source/src/runtime/widescreen.c` is a port of the Driv3r fix in
  [WidescreenFixesPack](https://github.com/ThirteenAG/WidescreenFixesPack) by ThirteenAG, under the GPL 3.0 (text: `GPL-3.0.txt`).
  Changed in 2026 for the translated European 1.0 program.
- `source/run_lift.py` goes back to a script of [redalert2-recomp](https://github.com/sp00nznet/redalert2-recomp) by sp00nz, MIT
  (text: `redalert2-recomp-LICENSE.txt`).
- `source/pcrecomp-changes.patch` changes pcrecomp by sp00nz, MIT (text: `pcrecomp-LICENSE.txt`).
- `source/src/runtime/fx.c` and `source/src/d3d9gl/shader.c` were checked against how [Wine](https://www.winehq.org) (LGPL 2.1 or
  later) does the same work, and the shader translator also against Valve's [ToGL](https://github.com/ValveSoftware/ToGL).

## The LGPL libraries

The port's own source code is under the GPL 3.0 ([LICENSE_SCOPE.md](LICENSE_SCOPE.md)). That takes away none of the rights the
licenses above give you: you may change these libraries, link the program with your changed versions for your own use, and
examine the program to debug such changes. Our changes to vitaGL are under the LGPL 3.0 like vitaGL itself, and our change to
pthread-embedded is under the LGPL 2.1 like that library.

**Files for relinking, on request.** If you received this release (v0.1.0-alpha), you can ask for the files needed to relink
its program with your changed version of the LGPL libraries: the port's compiled object files, the linker settings and a
short guide. Open an issue at https://github.com/elmnt22/vita-driv3r/issues. The offer covers this release and what is in
it, and is valid for at least three years from the day of the release. The files are not part of the download.

- vitaGL: our changes are in [third_party/driv3r-changes.patch](third_party/driv3r-changes.patch), for commit cdbba42.
- FFmpeg: unchanged source; how it was built is in [third_party/CONFIGURE.md](third_party/CONFIGURE.md).
- pthread-embedded: as it comes with VitaSDK, except for one function, `sem_post`. Our changed version is in
  [third_party/pthread-embedded-sem_post.c](third_party/pthread-embedded-sem_post.c), under the LGPL 2.1 like the library.
- vitaShaRK and SceShaccCgExt: as they come with VitaSDK.
