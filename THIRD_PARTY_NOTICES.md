# Third-party notices

The program in `Driv3rVita.vpk` contains these libraries. Each keeps its own license. The full texts are in
[third_party/licenses](third_party/licenses).

| Library | What for | License | Text |
|---|---|---|---|
| [vitaGL](https://github.com/Rinnegatamante/vitaGL), commit cdbba42, **changed** | drawing | LGPL 3.0 | `vitaGL-COPYING.LESSER.txt`, `GPL-3.0.txt` |
| [vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK) | compiling shaders | LGPL 3.0 or later | the same two |
| [SceShaccCgExt](https://github.com/bythos14/SceShaccCgExt) | shader compiler extensions | LGPL 2.1 | `SceShaccCgExt-LICENSE.txt` |
| [FFmpeg](https://ffmpeg.org) 7.1, Bink decoder only | movies | LGPL 2.1 or later | `FFmpeg-COPYING.LGPLv2.1.txt` |
| [pthread-embedded](https://github.com/vitasdk/pthread-embedded) | threads | LGPL 2.1 | `pthread-embedded-COPYING.LIB.txt` |
| [math-neon](https://github.com/Rinnegatamante/math-neon) | maths | MIT | `math-neon-LICENSE.txt` |
| [taiHEN](https://github.com/yifanlu/taiHEN) (link stubs) | system calls | MIT | `taiHEN-LICENSE.txt` |
| [zlib](https://zlib.net) | checksums | zlib | `zlib-LICENSE.txt` |
| [newlib](https://github.com/vitasdk/newlib) | C library | BSD and similar | `newlib-COPYING.NEWLIB.txt`, `newlib-COPYING.LIBGLOSS.txt` |
| libgcc, libstdc++ (GCC) | compiler run-time | GPL 3.0 with the runtime exception | `GPL-3.0.txt`, `gcc-runtime-exception.txt` |
| [pcrecomp](https://github.com/sp00nznet/pcrecomp) by sp00nz | translation tools and Windows layer | MIT | `pcrecomp-LICENSE.txt` |

## The LGPL libraries

- vitaGL: our changes are in [third_party/driv3r-changes.patch](third_party/driv3r-changes.patch), for commit cdbba42.
- FFmpeg: unchanged source; how it was built is in [third_party/CONFIGURE.md](third_party/CONFIGURE.md).
- vitaShaRK, SceShaccCgExt and pthread-embedded: as they come with VitaSDK.
