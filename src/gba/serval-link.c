/* Copyright (c) 2026 Steven Gann
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include <mgba/internal/gba/serval-link.h>

#include <mgba/internal/arm/arm.h>
#include <mgba/internal/gba/gba.h>

// The Serval Engine debug link's two registers (Serval Engine's
// docs/debug-link.md, "Finding the endpoint"):
//
//   0x04FFF800  u16  presence: the agent writes 0x5E41, and reads back 0x1A5E
//   0x04FFF802  u16  reserved
//   0x04FFF804  u32  doorbell: the agent writes its mailbox's address, and
//                    the port handles the ring during the write
//   0x04FFF808       reserved, to 0x04FFF80F
//
// With no port attached none of this answers: io.c goes on as before.

static void _portInit(void* cpu, struct mCPUComponent* component) {
	UNUSED(cpu);
	UNUSED(component);
}

void GBAServalLinkPortInit(struct GBAServalLinkPort* port) {
	memset(port, 0, sizeof(*port));
	port->d.id = GBA_SERVAL_LINK_ID;
	port->d.init = _portInit;
	port->d.deinit = NULL;
}

void GBAServalLinkPortReset(struct GBAServalLinkPort* port) {
	port->presence = 0;
	port->doorbellLow = 0;
}

bool GBAServalLinkAttach(struct GBA* gba, struct GBAServalLinkPort* port) {
	struct ARMCore* cpu = gba->cpu;
	if (!cpu->components || cpu->numComponents <= GBA_SERVAL_LINK_SLOT) {
		return false;
	}
	if (cpu->components[GBA_SERVAL_LINK_SLOT]) {
		return false;
	}
	cpu->components[GBA_SERVAL_LINK_SLOT] = &port->d;
	ARMHotplugAttach(cpu, GBA_SERVAL_LINK_SLOT);
	return true;
}

void GBAServalLinkDetach(struct GBA* gba) {
	struct ARMCore* cpu = gba->cpu;
	if (!cpu->components || cpu->numComponents <= GBA_SERVAL_LINK_SLOT) {
		return;
	}
	struct mCPUComponent* component = cpu->components[GBA_SERVAL_LINK_SLOT];
	if (component && component->id == GBA_SERVAL_LINK_ID) {
		cpu->components[GBA_SERVAL_LINK_SLOT] = NULL;
	}
}

static struct GBAServalLinkPort* _port(struct GBA* gba, uint32_t address) {
	if (address < GBA_REG_SERVAL_LINK_PRESENCE || address >= GBA_REG_SERVAL_LINK_END) {
		return NULL;
	}
	struct ARMCore* cpu = gba->cpu;
	if (!cpu->components || cpu->numComponents <= GBA_SERVAL_LINK_SLOT) {
		return NULL;
	}
	struct mCPUComponent* component = cpu->components[GBA_SERVAL_LINK_SLOT];
	if (!component || component->id != GBA_SERVAL_LINK_ID) {
		return NULL;
	}
	return (struct GBAServalLinkPort*) component;
}

bool GBAServalLinkRead16(struct GBA* gba, uint32_t address, uint16_t* value) {
	struct GBAServalLinkPort* port = _port(gba, address);
	if (!port || address != GBA_REG_SERVAL_LINK_PRESENCE || port->presence != GBA_SERVAL_LINK_ASK) {
		// Unasked, and the other registers: open bus, as without the port.
		return false;
	}
	*value = GBA_SERVAL_LINK_ANSWER;
	return true;
}

bool GBAServalLinkWrite16(struct GBA* gba, uint32_t address, uint16_t value) {
	struct GBAServalLinkPort* port = _port(gba, address);
	if (!port) {
		return false;
	}
	switch (address) {
	case GBA_REG_SERVAL_LINK_PRESENCE:
		port->presence = value;
		break;
	case GBA_REG_SERVAL_LINK_DOORBELL_LO:
		port->doorbellLow = value;
		break;
	case GBA_REG_SERVAL_LINK_DOORBELL_HI:
		if (port->ring) {
			port->ring(port, port->doorbellLow | ((uint32_t) value << 16));
		}
		break;
	default: // reserved: ignored
		break;
	}
	return true;
}

bool GBAServalLinkWrite32(struct GBA* gba, uint32_t address, uint32_t value) {
	struct GBAServalLinkPort* port = _port(gba, address);
	if (!port) {
		return false;
	}
	switch (address) {
	case GBA_REG_SERVAL_LINK_PRESENCE:
		port->presence = (uint16_t) value;
		break;
	case GBA_REG_SERVAL_LINK_DOORBELL_LO:
		if (port->ring) {
			port->ring(port, value);
		}
		break;
	default: // reserved: ignored
		break;
	}
	return true;
}
