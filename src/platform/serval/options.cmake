# Copyright (c) 2026 Steven Gann
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.
#
# The configuration serval-emu is built with (SERVAL.md): an initial cache,
#
#     cmake -C src/platform/serval/options.cmake -G Ninja -B build/serval
#     cmake --build build/serval --target serval-emu
#
# The GBA core and the SDL frontend over SDL 2, libmgba linked statically,
# and no optional dependency but zlib (the system's where it has one, else
# mGBA's vendored copy in src/third-party/zlib) and libpng (always mGBA's
# vendored copy, linked statically). Nothing under the LGPL or the GPL: no
# FFmpeg, no libelf, no libedit, no Qt.

set(CMAKE_BUILD_TYPE Release CACHE STRING "")
# CMake 4 refuses the vendored zlib's cmake_minimum_required without it.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "")

# What is built: libmgba (static), the SDL frontends (mgba and serval-emu).
set(BUILD_SERVAL_EMU ON CACHE BOOL "")
set(BUILD_SDL ON CACHE BOOL "")
set(SDL_VERSION "2" CACHE STRING "")
set(BUILD_QT OFF CACHE BOOL "")
set(BUILD_STATIC ON CACHE BOOL "")
set(BUILD_SHARED OFF CACHE BOOL "")
set(BUILD_LIBRETRO OFF CACHE BOOL "")
set(BUILD_HEADLESS OFF CACHE BOOL "")
set(BUILD_PERF OFF CACHE BOOL "")
set(BUILD_TEST OFF CACHE BOOL "")
set(BUILD_SUITE OFF CACHE BOOL "")
set(BUILD_CINEMA OFF CACHE BOOL "")
set(BUILD_EXAMPLE OFF CACHE BOOL "")
set(BUILD_PYTHON OFF CACHE BOOL "")
set(BUILD_DOCGEN OFF CACHE BOOL "")

# The software renderer: no OpenGL.
set(BUILD_GL OFF CACHE BOOL "")
set(BUILD_GLES2 OFF CACHE BOOL "")
set(BUILD_GLES3 OFF CACHE BOOL "")
set(USE_EPOXY OFF CACHE STRING "")

# The GBA core only, with mGBA's debuggers (the GDB stub; the endpoint is a
# debugger module).
set(M_CORE_GBA ON CACHE BOOL "")
set(M_CORE_GB OFF CACHE BOOL "")
set(ENABLE_DEBUGGERS ON CACHE BOOL "")
set(ENABLE_GDB_STUB ON CACHE BOOL "")
set(USE_EDITLINE OFF CACHE BOOL "")

# Optional dependencies: zlib and libpng (screenshots) only. The vendored
# libpng needs find_package(ZLIB), so only PNG's search is turned off.
set(USE_ZLIB ON CACHE BOOL "")
set(USE_PNG ON CACHE BOOL "")
set(CMAKE_DISABLE_FIND_PACKAGE_PNG ON CACHE BOOL "")
set(USE_MINIZIP OFF CACHE BOOL "")
set(USE_LIBZIP OFF CACHE BOOL "")
set(USE_FFMPEG OFF CACHE BOOL "")
set(USE_ELF OFF CACHE BOOL "")
set(USE_SQLITE3 OFF CACHE BOOL "")
set(USE_LZMA OFF CACHE BOOL "")
set(USE_LUA OFF CACHE BOOL "")
set(USE_JSON_C OFF CACHE BOOL "")
set(USE_FREETYPE OFF CACHE BOOL "")
set(USE_DISCORD_RPC OFF CACHE BOOL "")
set(ENABLE_SCRIPTING OFF CACHE BOOL "")
