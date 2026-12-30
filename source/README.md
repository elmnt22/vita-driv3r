# Source code of the port

This is the code written for the Vita port, as used in **v0.1.0-alpha**, under the GPL 3.0 (see
[LICENSE_SCOPE.md](../LICENSE_SCOPE.md)).

**You can't build the whole game from this folder.** Everything that is the game's own code, or was made from it, is left
out, because it isn't ours to share:

- the game's program, translated to C (`src/recomp/gen`). `run_lift.py` made it from an own copy of the game, with function
  lists from our own analysis that aren't included either;
- functions of the game rewritten by hand: `tick_*.c`, `tick_native.h`, `render.c`, `rthread.c`, `hle.c` and their small
  headers;
- the shaders translated from the game's (`vita/shaders`);
- `disc_exe.c` and `disc_exe.h`, which load the disc version of `Driv3r.exe`, with a table from the game;
- the pictures: the logo, the LiveArea and the error screens.

Some files here refer to those. `vita/CMakeLists.txt` lists them too, so it shows how the program is put together but stops
without them.

## What is here

| Folder or file | What it is |
|---|---|
| `src/d3d9gl` | Direct3D 9 on OpenGL (vitaGL), with the shader translator and the drawing thread |
| `src/dx` | DirectSound 8 and DirectInput 8 for the Vita |
| `src/runtime` | start-up, threads, effects (D3DX), menus and names on the pad, controls, widescreen, crash log |
| `run_lift.py`, `lift_native.py` | the scripts that translate the PC program to C, on pcrecomp |
| `pcrecomp-changes.patch` | our changes to [pcrecomp](https://github.com/sp00nznet/pcrecomp), for commit a72bdcf (MIT) |
| `tools` | generators and shader tools |
| `prep` | the Driv3r part of the prep tool (C#) |
| `vita` | the build files |

The changes to vitaGL and pthread-embedded, and the FFmpeg settings, are in [third_party](../third_party).

`src/runtime/frame_queue.c` and `lag_measure.c` are included by `rthread.c`.
