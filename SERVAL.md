# The `serval` branch: mGBA with the Serval Engine debug link

This branch of [mGBA](https://github.com/mgba-emu/mgba) (forked from its
`master` at `143adf5aa`, 2026-10-11) adds the emulator's end of the **Serval
Engine debug link**, and `serval-emu`, an SDL frontend that carries it. With it
a debugger, the Studio Advance editor's, debugs a Serval
Engine game running in mGBA: pause, frame steps, breakpoints and steps in the
game's Lua scripts, the call stack and locals, globals, entities, memory
viewers, stats, logs and hot reload of scripts.

The protocol (protocol 1.0, mailbox v1) is specified in
[Serval Engine](https://github.com/StevenGann/Serval-Engine)'s
`docs/debug-link.md`. A game's debug build carries the agent that answers the
debugger; this branch carries frames between the debugger and the agent, and
answers its own few messages. Everything else in mGBA is as upstream.

## What it adds

- **Two registers**, beside mGBA's debug registers (`0x04FFF600`-`0x04FFF780`)
  in a range hardware ignores: `0x04FFF800`, presence (the agent writes
  `0x5E41`, reads back `0x1A5E`), and `0x04FFF804`, the doorbell (the agent
  writes its mailbox's address). They answer only when a frontend has attached
  a port (`serval-emu --link`); without one, as in stock mGBA, in the Qt
  frontend or on hardware, they read as open bus and the agent stays dormant.
  `src/gba/serval-link.c`, `include/mgba/internal/gba/serval-link.h`, and a
  hook in `src/gba/io.c`.
- **The endpoint**, `src/platform/serval/link.c`: it dials the debugger over
  TCP (`TCP_NODELAY`), sends `HELLO` (kind 1, its version, the token,
  capabilities 7: raw memory, machine pause, logs), and on each doorbell ring
  sends the agent's frames from its mailbox in EWRAM, hands it the debugger's,
  and stops the core while the agent waits (parked), so a parked game costs no
  host CPU and plays no sound. Its own messages: `READ_MEM` and `WRITE_MEM` of
  any GBA address (memory as a debugger's patch, I/O registers as the CPU's
  stores), `MACHINE_PAUSE` and `MACHINE_RESUME`, `LOG` (mGBA's log: the game's
  `debug_log()` lines and the engine's `serval:` warnings from mGBA's debug
  registers, and the emulator's own messages that pass the log level), and
  the events `AGENT_FOUND` and `GAME_RESET`. When the debugger goes away the
  game runs on, its agent dormant; a reset of the core (or a game that starts
  its agent again) is `GAME_RESET`, then `AGENT_FOUND`.
- **`serval-emu`**, `src/platform/serval/main.c`: mGBA's SDL frontend
  (`src/platform/sdl/main.c`, which it follows) with the debug link, the
  window titled with the game, the software renderer, and a loop that sleeps
  until the core posts a frame (mGBA's SDL loop polls, a host core's worth).

### How the endpoint works

It is one of mGBA's debugger modules (`mDebuggerModule`), so it runs on the
core's thread and stops the core the way mGBA's debuggers do: a ring whose
mailbox says the agent is parked, with no request waiting, enters the module
(`mDebuggerEnter`); the CPU stops after the store, and the module's `paused`
waits on the socket (`select`, 50 ms at a time, so mGBA's own pause, reset and
quit still go through). A request for the agent is written into its inbox,
and the core runs until the agent's next ring. With no breakpoint of mGBA's
set, the core runs its normal loop: while the game runs the module costs a
socket read a frame (serval-emu ran `fireflies` headless at about 4% of a host
core, and 0.0% to 0.3% parked).

While the game runs, the endpoint reads the socket at each frame's end (its
own replies come within a frame) and hands the agent requests only where it
can't be in the middle of reading its inbox: during a ring, while the core is
stopped after a parked agent's ring, or at a frame's end with the CPU halted
(Serval Engine's `frame_end()` waits for VBlank there). The mailbox's
`endpoint` field gets `SVLE` at such a point too.

## Building serval-emu

Needs CMake (3.12 or later), Ninja (or another generator), a C11 compiler,
SDL 2 (tested with 2.32.10) and zlib:

```sh
cmake -C src/platform/serval/options.cmake -G Ninja -B build/serval \
      -DCMAKE_PREFIX_PATH=/path/to/SDL2    # where SDL 2 is, if not the system's
cmake --build build/serval --target serval-emu
build/serval/serval-emu --version
python3 src/platform/serval/link-smoke.py build/serval/serval-emu   # the endpoint, without a game
```

`options.cmake` is the configuration CI builds: the GBA core and the SDL
frontend over SDL 2, libmgba linked statically, the software renderer (no
OpenGL), mGBA's debuggers (the GDB stub, `-g`, stays for debugging C at the
ARM level), and no optional dependency but zlib and libpng (mGBA's vendored
copy, for screenshots). The build also makes mGBA's own SDL frontend (`mgba`)
unless only `serval-emu` is asked for. `BUILD_SERVAL_EMU=OFF` leaves it out of
any configuration; it needs `ENABLE_DEBUGGERS` and SDL 2 or later.

On Linux without system SDL 2 or zlib development packages, build them from
source into a prefix (SDL 2's CMake: `-DSDL_X11=OFF -DSDL_WAYLAND=OFF` if
their headers are missing too, which leaves only SDL's dummy and offscreen
drivers: enough for tests) and name the prefixes in `CMAKE_PREFIX_PATH`.

`.github/workflows/serval-emu.yml` builds it for Linux, macOS and Windows
(MSYS2's UCRT64), runs the smoke test on Linux, and keeps each build as an
artifact with SDL 2 beside it (macOS, Windows), this file and the licences.

## Running it

```sh
serval-emu --link 127.0.0.1:PORT --link-token TOKEN [mGBA's options] game.gba
```

| Option | |
| --- | --- |
| `--link HOST:PORT` | Dial the debugger listening there (it listens on 127.0.0.1 only). serval-emu exits with an error if it can't connect |
| `--link-token TOKEN` | The session's token, sent in `HELLO` (the debugger refuses another) |
| `--scale N`, `-1` to `-8`, `-f`, `-g`, `-b`, `-C`, `-l`, ... | mGBA's SDL frontend's options, as `serval-emu --help` lists them |
| `--shot FRAME:FILE.png` | For tests: save the screen after FRAME frames (repeatable) |
| `--keys FRAME:KEYS:LENGTH,...` | For tests: hold buttons for LENGTH frames from FRAME, with Serval Engine's web test mode's letters (`A B s S R L U D r l`) |
| `SIGUSR1` | For tests (not on Windows): reset the game, as mGBA's reset key does |

Without `--link` serval-emu is mGBA's SDL frontend, and a Serval game's agent
stays dormant. Under SDL's dummy video driver (`SDL_VIDEODRIVER=dummy`, with
`SDL_AUDIODRIVER=dummy`: no window, no sound) it draws into a buffer of its
own, which `--shot` saves.

Serval Engine's `tools/svlink.py --tcp ROM.gba` is a debugger for it (its
reference client), and its CTest `svlink_emu_e2e` (opt-in with `SERVAL_EMU`
naming a built serval-emu) runs a whole debugging session against it.

**A restriction to games built with Studio Advance** (Studio Advance's
"Emulator restriction", a product decision not made) would go in
`src/platform/serval/main.c`'s `_run()`, after the ROM is loaded and before
anything runs; serval-emu loads any GBA ROM.

## Licence

mGBA is under the Mozilla Public License 2.0 (`LICENSE`), and so is
everything this branch adds or changes: each new file carries the MPL 2.0
header. The MPL wants the source of modified files published: this branch is
public. serval-emu links nothing under the GPL or the LGPL;
`src/platform/serval/THIRD-PARTY.md` lists what it contains and loads (SDL 2,
zlib and minizip under the zlib licence, libpng, inih under BSD 3-clause) with
their notices, and ships with it.

**mGBA's files this branch changes** (each change marked `Serval:`):

| File | Change |
| --- | --- |
| `src/gba/io.c` | The registers' hook: one block each in `GBAIOWrite()`, `GBAIOWrite32()` and `GBAIORead()`, and an include |
| `src/gba/CMakeLists.txt` | `serval-link.c` in libmgba's GBA sources |
| `src/platform/sdl/CMakeLists.txt` | Includes `src/platform/serval/serval-emu.cmake` at its end |

**New files:** `SERVAL.md`, `.github/workflows/serval-emu.yml`,
`include/mgba/internal/gba/serval-link.h`, `src/gba/serval-link.c`, and in
`src/platform/serval/`: `link.c`, `link.h`, `main.c` (from
`src/platform/sdl/main.c`, whose copyright it keeps), `serval-emu.cmake`,
`options.cmake`, `link-smoke.py`, `THIRD-PARTY.md`.
