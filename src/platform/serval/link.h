/* Copyright (c) 2026 Steven Gann
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#ifndef SERVAL_LINK_H
#define SERVAL_LINK_H

#include <mgba-util/common.h>

CXX_GUARD_START

#include <mgba/core/interface.h>
#include <mgba/core/log.h>
#include <mgba/debugger/debugger.h>
#include <mgba/internal/gba/serval-link.h>
#include <mgba-util/socket.h>

// The Serval Engine debug link's endpoint (SERVAL.md): the transport between
// a debugger (Studio Advance) and the agent inside a Serval game's debug
// build. Protocol 1.0 and mailbox v1, specified in Serval Engine's
// docs/debug-link.md.
//
// It dials the debugger over TCP, and carries frames between it and the
// agent's mailbox in EWRAM, which the agent rings through the doorbell
// register (serval-link.c). It answers its own messages itself: READ_MEM and
// WRITE_MEM of any GBA address, MACHINE_PAUSE and MACHINE_RESUME, and sends
// LOG (mGBA's log: the game's debug_log() lines and the engine's warnings,
// from mGBA's debug registers, and the emulator's own messages), GAME_RESET
// and AGENT_FOUND. It is a debugger module of mGBA's: while the agent is
// parked it stops the core, so a parked game costs no host CPU and plays no
// sound, and runs it only to hand the agent a request. Everything here runs
// on the core's thread, but ServalLinkConnect().

#define SERVAL_EMU_VERSION "0.1.0"

#define SERVAL_LINK_FRAME_MAX 1024
#define SERVAL_LINK_QUEUE_SIZE 0x4000
#define SERVAL_LINK_EARLY_LOGS 256
#define SERVAL_LINK_LOG_FRAME_MAX (6 + 7 + 255)

struct mCore;
struct ServalLink {
	struct mDebuggerModule d;
	struct GBAServalLinkPort port;
	struct mCore* core;
	struct mLogger logger;
	struct mLogger* next;

	Socket socket;
	bool connected; // the socket is open
	bool handshaken; // the debugger answered HELLO
	char token[256];

	uint32_t mailbox; // the agent's mailbox, once it rang (0: none yet)
	bool agentFound; // SVLE written there and AGENT_FOUND sent
	bool agentParked; // the core stopped after a parked agent's ring
	bool machinePaused; // MACHINE_PAUSE
	bool inRing; // inside the doorbell's write
	bool warnedMailbox;

	uint8_t received[SERVAL_LINK_FRAME_MAX * 4];
	size_t receivedLength;
	uint8_t queue[SERVAL_LINK_QUEUE_SIZE]; // whole frames for the agent, waiting for its inbox
	size_t queueLength;
	uint8_t* sending;
	size_t sendingLength;
	size_t sendingCapacity;

	uint8_t early[SERVAL_LINK_EARLY_LOGS][SERVAL_LINK_LOG_FRAME_MAX]; // LOG before the handshake
	size_t earlyFirst;
	size_t earlyCount;
};

struct ServalLink* ServalLinkCreate(struct mCore* core);
void ServalLinkDestroy(struct ServalLink* link);

// Dials HOST:PORT and sends HELLO with the token; false (and why, logged) if
// it can't. Before the core's thread starts.
bool ServalLinkConnect(struct ServalLink* link, const char* hostPort, const char* token);

// Attaches the registers' port to the core (a GBA core) and the module to the
// debugger (before mDebuggerAttach), and adds the frame callback.
bool ServalLinkAttach(struct ServalLink* link, struct mDebugger* debugger);

// The core was reset: the agent is gone until it rings again (GAME_RESET).
void ServalLinkReset(struct ServalLink* link);

// A logger for the core's thread that sends LOG and passes every message on to next.
struct mLogger* ServalLinkLogger(struct ServalLink* link, struct mLogger* next);

CXX_GUARD_END

#endif
