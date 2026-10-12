# Copyright (c) 2026 Steven Gann
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.
#
# serval-emu (SERVAL.md): mGBA's SDL frontend with the Serval Engine debug
# link. Included at the end of src/platform/sdl/CMakeLists.txt, in its scope:
# its SDL sources and libraries, with serval-emu's own main.c and the
# endpoint, link.c. The registers' hook is in libmgba (src/gba/serval-link.c).

set(BUILD_SERVAL_EMU ON CACHE BOOL "Build serval-emu, the SDL frontend with the Serval Engine debug link")
if(NOT BUILD_SERVAL_EMU)
	return()
endif()
if(NOT ENABLE_DEBUGGERS OR NOT M_CORE_GBA OR SDL_VERSION VERSION_LESS "2")
	message(STATUS "serval-emu needs ENABLE_DEBUGGERS, the GBA core and SDL 2 or later: not built")
	return()
endif()

add_executable(serval-emu WIN32
	${CMAKE_CURRENT_SOURCE_DIR}/sdl-audio.c
	${CMAKE_CURRENT_SOURCE_DIR}/sdl-events.c
	${CMAKE_CURRENT_SOURCE_DIR}/sw-sdl2.c
	${CMAKE_CURRENT_LIST_DIR}/link.c
	${CMAKE_CURRENT_LIST_DIR}/main.c)
set_target_properties(serval-emu PROPERTIES
	COMPILE_DEFINITIONS "${FEATURE_DEFINES};${FUNCTION_DEFINES};${OS_DEFINES}"
	RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_link_libraries(serval-emu ${BINARY_NAME} ${PLATFORM_LIBRARY})
# Installed beside the SDL library it was built with (SERVAL.md, "Building").
if(APPLE)
	set_target_properties(serval-emu PROPERTIES INSTALL_RPATH "@executable_path")
elseif(UNIX)
	set_target_properties(serval-emu PROPERTIES INSTALL_RPATH "$ORIGIN")
endif()
install(TARGETS serval-emu DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT serval-emu)
