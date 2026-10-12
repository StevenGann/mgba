# serval-emu: what it is made of

serval-emu is mGBA (Mozilla Public License 2.0, `LICENSE`; its source, with the
changes the `serval` branch makes, at https://github.com/StevenGann/mgba) built
with `src/platform/serval/options.cmake`. Besides mGBA's own code it contains,
or loads, only the libraries below, each under a permissive licence. None is
under the GPL or the LGPL: the build turns off every optional dependency that
is (FFmpeg, libelf, libedit) and Qt.

| Component | How | Licence |
| --- | --- | --- |
| mGBA | Compiled in (libmgba, statically) | MPL 2.0 (`LICENSE`) |
| SDL 2 | A shared library beside serval-emu (macOS, Windows) or the system's (Linux) | zlib (below) |
| zlib | The system's (Linux, macOS), a DLL beside it (Windows) | zlib (below) |
| minizip (zlib's contrib, mGBA's copy) | Compiled in: ZIP archives | zlib (below) |
| libpng (mGBA's copy) | Compiled in: screenshots | libpng (`libpng.txt`) |
| inih (mGBA's copy) | Compiled in: mGBA's configuration | BSD 3-clause (`inih.txt`) |
| The C runtime | The system's (glibc, libSystem; on Windows the UCRT and MinGW-w64's runtime DLLs beside it) | The system's |

## SDL 2

```
Copyright (C) 1997-2025 Sam Lantinga <slouken@libsdl.org>

This software is provided 'as-is', without any express or implied
warranty.  In no event will the authors be held liable for any damages
arising from the use of this software.

Permission is granted to anyone to use this software for any purpose,
including commercial applications, and to alter it and redistribute it
freely, subject to the following restrictions:

1. The origin of this software must not be misrepresented; you must not
   claim that you wrote the original software. If you use this software
   in a product, an acknowledgment in the product documentation would be
   appreciated but is not required.
2. Altered source versions must be plainly marked as such, and must not be
   misrepresented as being the original software.
3. This notice may not be removed or altered from any source distribution.
```

## zlib and minizip

zlib: Copyright (C) 1995-2022 Jean-loup Gailly and Mark Adler. minizip:
Copyright (C) 1998-2010 Gilles Vollant; Zip64 changes Copyright (C) 2007-2008
Even Rouault and (C) 2009-2010 Mathias Svensson. Both under the zlib licence:

```
This software is provided 'as-is', without any express or implied
warranty.  In no event will the authors be held liable for any damages
arising from the use of this software.

Permission is granted to anyone to use this software for any purpose,
including commercial applications, and to alter it and redistribute it
freely, subject to the following restrictions:

1. The origin of this software must not be misrepresented; you must not
   claim that you wrote the original software. If you use this software
   in a product, an acknowledgment in the product documentation would be
   appreciated but is not required.
2. Altered source versions must be plainly marked as such, and must not be
   misrepresented as being the original software.
3. This notice may not be removed or altered from any source distribution.
```

## libpng and inih

Their licences are beside this file in a package (`libpng.txt`, `inih.txt`),
copied from `src/third-party/libpng/LICENSE` and
`src/third-party/inih/LICENSE.txt`.
