/* Copyright (c) 2026 Steven Gann
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#ifndef GBA_SERVAL_LINK_H
#define GBA_SERVAL_LINK_H

#include <mgba-util/common.h>

CXX_GUARD_START

#include <mgba/core/cpu.h>

// The Serval Engine debug link's registers (SERVAL.md; the protocol is
// Serval Engine's docs/debug-link.md, "Finding the endpoint"), in a range
// hardware ignores, beside mGBA's debug registers. They answer only while a
// port is attached (serval-emu attaches one when started with --link);
// otherwise every access goes on as in stock mGBA, open bus, and a game's
// agent stays dormant.
enum {
	GBA_REG_SERVAL_LINK_PRESENCE = 0xFFF800,
	GBA_REG_SERVAL_LINK_DOORBELL_LO = 0xFFF804,
	GBA_REG_SERVAL_LINK_DOORBELL_HI = 0xFFF806,
	GBA_REG_SERVAL_LINK_END = 0xFFF810
};

#define GBA_SERVAL_LINK_ASK 0x5E41
#define GBA_SERVAL_LINK_ANSWER 0x1A5E

// The port sits in the CPU's first spare component slot.
#define GBA_SERVAL_LINK_SLOT CPU_COMPONENT_MISC_1
#define GBA_SERVAL_LINK_ID 0x53564C45

struct GBA;
struct GBAServalLinkPort {
	struct mCPUComponent d;
	// The doorbell: the game's agent wrote its mailbox's address. Called
	// during the write, on the core's thread, between two instructions'
	// worth of state: the handler may read and write memory, and stop the
	// CPU after this instruction (mDebuggerEnter).
	void (*ring)(struct GBAServalLinkPort*, uint32_t mailbox);
	void* context;

	uint16_t presence; // the last value written to the presence register
	uint16_t doorbellLow; // a 16-bit write's low half, until the high half rings
};

void GBAServalLinkPortInit(struct GBAServalLinkPort* port);
void GBAServalLinkPortReset(struct GBAServalLinkPort* port);
bool GBAServalLinkAttach(struct GBA* gba, struct GBAServalLinkPort* port);
void GBAServalLinkDetach(struct GBA* gba);

// The hooks in io.c: true when the access was the link's (a port attached).
bool GBAServalLinkRead16(struct GBA* gba, uint32_t address, uint16_t* value);
bool GBAServalLinkWrite16(struct GBA* gba, uint32_t address, uint16_t value);
bool GBAServalLinkWrite32(struct GBA* gba, uint32_t address, uint32_t value);

CXX_GUARD_END

#endif
