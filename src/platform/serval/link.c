/* Copyright (c) 2026 Steven Gann
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "link.h"

#include <mgba/core/core.h>
#include <mgba/core/version.h>
#include <mgba/internal/arm/arm.h>
#include <mgba/internal/gba/gba.h>

mLOG_DEFINE_CATEGORY(SERVAL_LINK, "Serval link", "serval.link");

// The protocol (Serval Engine's docs/debug-link.md).
#define PROTO_MAJOR 1
#define PROTO_MINOR 0
#define KIND_FORK 1
#define CAPABILITIES 7 // raw memory, machine pause, logs

#define HEADER 6 // length u16, type u8, flags u8, seq u16
#define FLAG_REPLY 1
#define FLAG_ERROR 2
#define PAYLOAD_MAX (SERVAL_LINK_FRAME_MAX - HEADER)

enum {
	MSG_HELLO = 0x01,
	MSG_READ_MEM = 0x02,
	MSG_WRITE_MEM = 0x03,
	MSG_MACHINE_PAUSE = 0x04,
	MSG_MACHINE_RESUME = 0x05,
	MSG_LOG = 0x20,
	MSG_GAME_RESET = 0x21,
	MSG_AGENT_FOUND = 0x22,
	MSG_AGENT_FIRST = 0x40 // 0x40-0xFF: the agent's, carried unread
};

enum {
	ERR_UNSUPPORTED = 1,
	ERR_BAD_REQUEST = 2,
	ERR_NO_AGENT = 3,
	ERR_NO_SUCH = 8
};

#define MEM_LENGTH_MAX 1016

// Mailbox v1: in EWRAM (or IWRAM), 4-byte aligned, little-endian.
#define MAILBOX_MAGIC 0x4B4C5653 // "SVLK"
#define MAILBOX_VERSION 1
#define ENDPOINT_MAGIC 0x454C5653 // "SVLE"
#define OFF_MAGIC 0
#define OFF_VERSION 4
#define OFF_SIZE 6
#define OFF_ENDPOINT 8
#define OFF_IN_LEN 12
#define OFF_OUT_LEN 14
#define OFF_STATE 16
#define OFF_IN 20
#define OFF_OUT 1044
#define IN_SIZE 1024
#define OUT_SIZE 2048
#define MAILBOX_SIZE 3092
#define STATE_RUNNING 0

#define SENDING_MAX 0x100000 // a debugger that reads nothing for this long is gone

static void _disconnect(struct ServalLink* link, const char* why);

// --- Emulated memory ------------------------------------------------------

static uint32_t _read8(struct ServalLink* link, uint32_t address) {
	return link->core->rawRead8(link->core, address, -1);
}

static uint32_t _read16(struct ServalLink* link, uint32_t address) {
	return _read8(link, address) | _read8(link, address + 1) << 8;
}

static uint32_t _read32(struct ServalLink* link, uint32_t address) {
	return _read16(link, address) | _read16(link, address + 2) << 16;
}

static void _write8(struct ServalLink* link, uint32_t address, uint8_t value) {
	link->core->rawWrite8(link->core, address, -1, value);
}

static void _write16(struct ServalLink* link, uint32_t address, uint16_t value) {
	_write8(link, address, (uint8_t) value);
	_write8(link, address + 1, (uint8_t) (value >> 8));
}

static void _write32(struct ServalLink* link, uint32_t address, uint32_t value) {
	_write16(link, address, (uint16_t) value);
	_write16(link, address + 2, (uint16_t) (value >> 16));
}

static bool _cpuHalted(struct ServalLink* link) {
	struct ARMCore* cpu = link->core->cpu;
	return cpu->halted;
}

// --- Sending ---------------------------------------------------------------

static void _flush(struct ServalLink* link) {
	size_t sent = 0;
	while (link->connected && sent < link->sendingLength) {
		ssize_t n = SocketSend(link->socket, link->sending + sent, link->sendingLength - sent);
		if (n < 0) {
			if (!SocketWouldBlock()) {
				_disconnect(link, "the connection broke");
			}
			break;
		}
		sent += (size_t) n;
	}
	if (!link->connected) {
		link->sendingLength = 0;
		return;
	}
	memmove(link->sending, link->sending + sent, link->sendingLength - sent);
	link->sendingLength -= sent;
}

static void _queueBytes(struct ServalLink* link, const uint8_t* bytes, size_t size) {
	if (!link->connected) {
		return;
	}
	if (link->sendingLength + size > link->sendingCapacity) {
		size_t capacity = link->sendingCapacity * 2;
		while (capacity < link->sendingLength + size) {
			capacity *= 2;
		}
		if (capacity > SENDING_MAX) {
			_disconnect(link, "the debugger reads nothing");
			return;
		}
		link->sending = realloc(link->sending, capacity);
		link->sendingCapacity = capacity;
	}
	memcpy(link->sending + link->sendingLength, bytes, size);
	link->sendingLength += size;
}

// A frame's header in front of a payload of n bytes.
static size_t _frame(uint8_t* frame, unsigned type, unsigned flags, unsigned seq, size_t n) {
	size_t length = 4 + n;
	frame[0] = (uint8_t) length;
	frame[1] = (uint8_t) (length >> 8);
	frame[2] = (uint8_t) type;
	frame[3] = (uint8_t) flags;
	frame[4] = (uint8_t) seq;
	frame[5] = (uint8_t) (seq >> 8);
	return HEADER + n;
}

static void _send(struct ServalLink* link, unsigned type, unsigned flags, unsigned seq, const uint8_t* payload, size_t n) {
	uint8_t frame[SERVAL_LINK_FRAME_MAX];
	if (n > PAYLOAD_MAX) {
		n = PAYLOAD_MAX;
	}
	if (n) {
		memcpy(frame + HEADER, payload, n);
	}
	_queueBytes(link, frame, _frame(frame, type, flags, seq, n));
}

static void _reply(struct ServalLink* link, unsigned type, unsigned seq, const uint8_t* payload, size_t n) {
	_send(link, type, FLAG_REPLY, seq, payload, n);
}

// An error reply: code u8, text str.
static void _fail(struct ServalLink* link, unsigned type, unsigned seq, unsigned code, const char* text) {
	uint8_t payload[2 + 255];
	size_t length = strlen(text);
	if (length > 255) {
		length = 255;
	}
	payload[0] = (uint8_t) code;
	payload[1] = (uint8_t) length;
	memcpy(payload + 2, text, length);
	_send(link, type, FLAG_REPLY | FLAG_ERROR, seq, payload, 2 + length);
}

static size_t _putString(uint8_t* at, const char* text) {
	size_t length = strlen(text);
	if (length > 255) {
		length = 255;
	}
	at[0] = (uint8_t) length;
	size_t i;
	for (i = 0; i < length; ++i) {
		uint8_t c = (uint8_t) text[i];
		at[1 + i] = c >= 0x20 && c < 0x7F ? c : '?'; // a str is ASCII
	}
	return 1 + length;
}

// --- The agent -------------------------------------------------------------

// Frames queued for an agent that is gone get NO_AGENT (every request gets a
// reply); the agent's events and replies from the debugger are dropped.
static void _dropQueue(struct ServalLink* link, const char* why) {
	size_t at = 0;
	while (at + HEADER <= link->queueLength) {
		const uint8_t* frame = link->queue + at;
		size_t size = 2 + (frame[0] | frame[1] << 8);
		unsigned seq = frame[4] | frame[5] << 8;
		if (!(frame[3] & FLAG_REPLY) && seq) {
			_fail(link, frame[2], seq, ERR_NO_AGENT, why);
		}
		at += size;
	}
	link->queueLength = 0;
}

// The agent is gone (the game started again, the core reset): GAME_RESET if
// the debugger knew it.
static void _agentGone(struct ServalLink* link) {
	_dropQueue(link, "the game restarted: send AGENT_INFO again after AGENT_FOUND");
	if (link->agentFound && link->handshaken) {
		_send(link, MSG_GAME_RESET, 0, 0, NULL, 0);
	}
	link->agentFound = false;
	link->agentParked = false;
}

// SVLE in the mailbox, then AGENT_FOUND: only at a safe point, where the
// agent isn't starting (zeroing its mailbox).
static void _found(struct ServalLink* link) {
	if (!link->handshaken || !link->mailbox || link->agentFound) {
		return;
	}
	_write32(link, link->mailbox + OFF_ENDPOINT, ENDPOINT_MAGIC);
	_send(link, MSG_AGENT_FOUND, 0, 0, NULL, 0);
	link->agentFound = true;
}

// Whole frames from the queue into an empty inbox, then in_len. Only at a
// safe point: during a ring, with the core stopped after a parked agent's
// ring, or with the CPU halted (waiting for an interrupt): never while the
// agent might be between reading in_len and zeroing it.
static bool _deliver(struct ServalLink* link) {
	if (!link->agentFound || link->machinePaused || !link->queueLength) {
		return false;
	}
	if (_read16(link, link->mailbox + OFF_IN_LEN)) {
		return false;
	}
	size_t n = 0;
	while (n + HEADER <= link->queueLength) {
		size_t size = 2 + (link->queue[n] | link->queue[n + 1] << 8);
		if (n + size > IN_SIZE) {
			break;
		}
		n += size;
	}
	if (!n) {
		return false;
	}
	size_t i;
	for (i = 0; i < n; ++i) {
		_write8(link, link->mailbox + OFF_IN + (uint32_t) i, link->queue[i]);
	}
	_write16(link, link->mailbox + OFF_IN_LEN, (uint16_t) n);
	memmove(link->queue, link->queue + n, link->queueLength - n);
	link->queueLength -= n;
	return true;
}

static bool _atSafePoint(struct ServalLink* link) {
	_found(link);
	return _deliver(link);
}

// Stops the core after the current instruction (or the current event), until
// _paused() lets it go.
static void _pause(struct ServalLink* link) {
	if (link->d.isPaused || !link->d.p) {
		return;
	}
	struct mDebuggerEntryInfo info;
	memset(&info, 0, sizeof(info));
	info.target = &link->d;
	mDebuggerEnter(link->d.p, DEBUGGER_ENTER_MANUAL, &info);
}

static bool _mailboxValid(struct ServalLink* link, uint32_t address) {
	const char* problem = NULL;
	bool ewram = address >= GBA_BASE_EWRAM && address + MAILBOX_SIZE <= GBA_BASE_EWRAM + GBA_SIZE_EWRAM;
	bool iwram = address >= GBA_BASE_IWRAM && address + MAILBOX_SIZE <= GBA_BASE_IWRAM + GBA_SIZE_IWRAM;
	if ((address & 3) || !(ewram || iwram)) {
		problem = "not a 4-byte aligned address in EWRAM or IWRAM";
	} else if (_read32(link, address + OFF_MAGIC) != MAILBOX_MAGIC) {
		problem = "no SVLK there";
	} else if (_read16(link, address + OFF_VERSION) != MAILBOX_VERSION) {
		problem = "a mailbox version other than 1";
	} else if (_read16(link, address + OFF_SIZE) < MAILBOX_SIZE) {
		problem = "a mailbox smaller than v1's";
	}
	if (problem && !link->warnedMailbox) {
		mLOG(SERVAL_LINK, WARN, "the doorbell rang with 0x%08X: %s (ignored)", address, problem);
		link->warnedMailbox = true;
	}
	return !problem;
}

// The doorbell, during the agent's write: the agent's frames to the debugger,
// the debugger's into the inbox, and the core stopped if the agent waits.
static void _ring(struct GBAServalLinkPort* port, uint32_t address) {
	struct ServalLink* link = port->context;
	if (!_mailboxValid(link, address)) {
		return;
	}
	link->inRing = true;
	if (address != link->mailbox || (link->agentFound && _read32(link, address + OFF_ENDPOINT) != ENDPOINT_MAGIC)) {
		// A new agent (its SVLE gone: it started again).
		if (link->mailbox) {
			_agentGone(link);
		}
		link->mailbox = address;
	}
	unsigned out = _read16(link, address + OFF_OUT_LEN);
	if (out > OUT_SIZE) {
		mLOG(SERVAL_LINK, WARN, "the agent's out_len is %u, past the outbox (dropped)", out);
		out = 0;
	}
	if (out && link->handshaken) {
		uint8_t bytes[OUT_SIZE];
		unsigned i;
		for (i = 0; i < out; ++i) {
			bytes[i] = (uint8_t) _read8(link, address + OFF_OUT + i);
		}
		_queueBytes(link, bytes, out);
	}
	_write16(link, address + OFF_OUT_LEN, 0);
	bool delivered = _atSafePoint(link);
	if (_read8(link, address + OFF_STATE) != STATE_RUNNING && link->agentFound && !delivered) {
		link->agentParked = true;
		_pause(link);
	} else {
		link->agentParked = false;
	}
	_flush(link);
	link->inRing = false;
}

// --- The debugger's frames -------------------------------------------------

static void _readMem(struct ServalLink* link, unsigned seq, const uint8_t* p, size_t n) {
	if (n < 6) {
		_fail(link, MSG_READ_MEM, seq, ERR_BAD_REQUEST, "the payload is too short");
		return;
	}
	uint32_t address = p[0] | p[1] << 8 | p[2] << 16 | (uint32_t) p[3] << 24;
	unsigned length = p[4] | p[5] << 8;
	if (!length || length > MEM_LENGTH_MAX) {
		_fail(link, MSG_READ_MEM, seq, ERR_BAD_REQUEST, "READ_MEM's length is 1 to 1016");
		return;
	}
	if (address + (uint64_t) length > 0x100000000ULL) {
		_fail(link, MSG_READ_MEM, seq, ERR_BAD_REQUEST, "READ_MEM runs past the end of the address space");
		return;
	}
	uint8_t bytes[MEM_LENGTH_MAX];
	unsigned i;
	for (i = 0; i < length; ++i) {
		bytes[i] = (uint8_t) _read8(link, address + i);
	}
	_reply(link, MSG_READ_MEM, seq, bytes, length);
}

// Memory as the debugger's patch (EWRAM, IWRAM, palette RAM, VRAM, OAM, the
// ROM, SRAM); the I/O registers as the CPU's stores, so that they act.
static void _writeMem(struct ServalLink* link, unsigned seq, const uint8_t* p, size_t n) {
	if (n < 5) {
		_fail(link, MSG_WRITE_MEM, seq, ERR_BAD_REQUEST, "WRITE_MEM needs an address and at least a byte");
		return;
	}
	uint32_t address = p[0] | p[1] << 8 | p[2] << 16 | (uint32_t) p[3] << 24;
	const uint8_t* bytes = p + 4;
	size_t length = n - 4;
	if (address + (uint64_t) length > 0x100000000ULL) {
		_fail(link, MSG_WRITE_MEM, seq, ERR_BAD_REQUEST, "WRITE_MEM runs past the end of the address space");
		return;
	}
	uint32_t linkStart = GBA_BASE_IO | GBA_REG_SERVAL_LINK_PRESENCE;
	uint32_t linkEnd = GBA_BASE_IO | GBA_REG_SERVAL_LINK_END;
	if (address < linkEnd && address + length > linkStart) {
		_fail(link, MSG_WRITE_MEM, seq, ERR_NO_SUCH, "the debug link's registers can't be written over the link");
		return;
	}
	size_t i = 0;
	while (i < length) {
		uint32_t at = address + (uint32_t) i;
		if ((at >> 24) == (GBA_BASE_IO >> 24)) {
			if (!(at & 1) && i + 1 < length) {
				link->core->busWrite16(link->core, at, (uint16_t) (bytes[i] | bytes[i + 1] << 8));
				i += 2;
			} else {
				link->core->busWrite8(link->core, at, bytes[i]);
				++i;
			}
		} else {
			_write8(link, at, bytes[i]);
			++i;
		}
	}
	_reply(link, MSG_WRITE_MEM, seq, NULL, 0);
}

static void _hello(struct ServalLink* link, const uint8_t* p, size_t n) {
	if (n < 3 || p[0] != PROTO_MAJOR) {
		_disconnect(link, "the debugger's HELLO isn't protocol 1.x");
		return;
	}
	link->handshaken = true;
	mLOG(SERVAL_LINK, INFO, "the debugger answered HELLO (protocol %u.%u)", p[0], p[1]);
	// The LOG lines from before it, in order.
	size_t i;
	for (i = 0; i < link->earlyCount; ++i) {
		const uint8_t* frame = link->early[(link->earlyFirst + i) % SERVAL_LINK_EARLY_LOGS];
		_queueBytes(link, frame, 2 + (frame[0] | frame[1] << 8));
	}
	link->earlyCount = 0;
	link->earlyFirst = 0;
	// AGENT_FOUND waits for a safe point: a ring, or the CPU halted.
}

static void _handle(struct ServalLink* link, const uint8_t* frame, size_t size) {
	unsigned type = frame[2];
	unsigned flags = frame[3];
	unsigned seq = frame[4] | frame[5] << 8;
	const uint8_t* payload = frame + HEADER;
	size_t n = size - HEADER;
	if (!link->handshaken) {
		if (type != MSG_HELLO) {
			_disconnect(link, "a frame before the debugger's HELLO");
			return;
		}
		_hello(link, payload, n);
		return;
	}
	bool request = !(flags & FLAG_REPLY) && seq;
	if (type >= MSG_AGENT_FIRST) {
		if (!link->mailbox) {
			if (request) {
				_fail(link, type, seq, ERR_NO_AGENT, "no agent has rung: a release build, an engine without the agent, "
				                                     "or a game that hasn't started");
			}
			return;
		}
		memcpy(link->queue + link->queueLength, frame, size);
		link->queueLength += size;
		return;
	}
	if (!request) {
		return; // a HELLO again, an event: nothing to answer
	}
	switch (type) {
	case MSG_READ_MEM:
		_readMem(link, seq, payload, n);
		break;
	case MSG_WRITE_MEM:
		_writeMem(link, seq, payload, n);
		break;
	case MSG_MACHINE_PAUSE:
		link->machinePaused = true;
		_reply(link, type, seq, NULL, 0);
		_pause(link);
		break;
	case MSG_MACHINE_RESUME:
		link->machinePaused = false;
		_reply(link, type, seq, NULL, 0);
		break;
	default:
		_fail(link, type, seq, ERR_UNSUPPORTED, "this endpoint doesn't support the request");
		break;
	}
}

// Reads what the debugger sent and handles each whole frame, as long as the
// queue has room for another (otherwise the rest waits in the socket).
static void _receive(struct ServalLink* link) {
	while (link->connected && SERVAL_LINK_QUEUE_SIZE - link->queueLength >= SERVAL_LINK_FRAME_MAX) {
		size_t at = 0;
		while (link->receivedLength - at >= 2) {
			size_t length = link->received[at] | link->received[at + 1] << 8;
			if (length < 4 || length > SERVAL_LINK_FRAME_MAX - 2) {
				_disconnect(link, "a broken frame from the debugger");
				return;
			}
			if (link->receivedLength - at < 2 + length) {
				break;
			}
			_handle(link, link->received + at, 2 + length);
			if (!link->connected) {
				return;
			}
			at += 2 + length;
			if (SERVAL_LINK_QUEUE_SIZE - link->queueLength < SERVAL_LINK_FRAME_MAX) {
				break;
			}
		}
		memmove(link->received, link->received + at, link->receivedLength - at);
		link->receivedLength -= at;
		if (SERVAL_LINK_QUEUE_SIZE - link->queueLength < SERVAL_LINK_FRAME_MAX) {
			break;
		}
		ssize_t got = SocketRecv(link->socket, link->received + link->receivedLength,
		                         sizeof(link->received) - link->receivedLength);
		if (got == 0) {
			_disconnect(link, "the debugger closed the connection");
			return;
		}
		if (got < 0) {
			if (!SocketWouldBlock()) {
				_disconnect(link, "the connection broke");
			}
			return;
		}
		link->receivedLength += (size_t) got;
	}
}

static void _disconnect(struct ServalLink* link, const char* why) {
	if (!link->connected) {
		return;
	}
	link->connected = false; // first: what is logged below isn't sent
	SocketClose(link->socket);
	link->socket = INVALID_SOCKET;
	mLOG(SERVAL_LINK, WARN, "the debugger is gone (%s): the game runs on", why);
	link->handshaken = false;
	link->sendingLength = 0;
	link->receivedLength = 0;
	link->queueLength = 0;
	link->earlyCount = 0;
	// The agent detaches when SVLE goes (and a parked game runs on).
	if (link->mailbox && link->agentFound) {
		_write32(link, link->mailbox + OFF_ENDPOINT, 0);
	}
	link->agentFound = false;
	link->agentParked = false;
	link->machinePaused = false;
}

// --- The debugger module and the core's callbacks ----------------------------

static void _service(struct ServalLink* link) {
	_receive(link);
	_flush(link);
}

// The core is stopped (a parked agent, MACHINE_PAUSE): wait for the debugger.
static void _paused(struct mDebuggerModule* module, int32_t timeoutMs) {
	struct ServalLink* link = (struct ServalLink*) module;
	if (link->connected && (link->machinePaused || link->agentParked)) {
		Socket reads[1] = { link->socket };
		Socket writes[1] = { link->socket };
		SocketPoll(1, reads, link->sendingLength ? writes : NULL, NULL, timeoutMs);
		_service(link);
		if (link->agentParked && !link->machinePaused && _atSafePoint(link)) {
			link->agentParked = false;
		}
		_flush(link);
	}
	module->isPaused = link->connected && (link->machinePaused || link->agentParked);
}

static void _frameEnded(void* context) {
	struct ServalLink* link = context;
	if (!link->connected) {
		return;
	}
	_service(link);
	if (_cpuHalted(link)) {
		_atSafePoint(link);
	}
	_flush(link);
}

// --- The log -----------------------------------------------------------------

static void _log(struct mLogger* logger, int category, enum mLogLevel level, const char* format, va_list args) {
	struct ServalLink* link = (struct ServalLink*) ((uint8_t*) logger - offsetof(struct ServalLink, logger));
	bool game = category == _mLOG_CAT_GBA_DEBUG;
	struct mLogFilter* filter = link->next ? link->next->filter : NULL;
	if (link->connected && (game || !filter || mLogFilterTest(filter, category, level))) {
		char text[256];
		va_list copy;
		va_copy(copy, args);
		size_t at = 0;
		if (!game) {
			at = (size_t) snprintf(text, sizeof(text), "%s: ", mLogCategoryName(category));
			if (at >= sizeof(text)) {
				at = sizeof(text) - 1;
			}
		}
		vsnprintf(text + at, sizeof(text) - at, format, copy);
		va_end(copy);
		uint8_t frame[SERVAL_LINK_LOG_FRAME_MAX];
		uint8_t* p = frame + HEADER;
		p[0] = level & (mLOG_FATAL | mLOG_ERROR) ? 2 : level & mLOG_WARN ? 1 : 0;
		p[1] = !game ? 2 : (level & mLOG_WARN) && !strncmp(text, "serval: ", 8) ? 1 : 0;
		uint32_t frameCount = link->core->frameCounter(link->core);
		p[2] = (uint8_t) frameCount;
		p[3] = (uint8_t) (frameCount >> 8);
		p[4] = (uint8_t) (frameCount >> 16);
		p[5] = (uint8_t) (frameCount >> 24);
		size_t size = _frame(frame, MSG_LOG, 0, 0, 6 + _putString(p + 6, text));
		if (link->handshaken) {
			_queueBytes(link, frame, size);
		} else {
			// Before the handshake: kept, the last 256, and sent after it.
			if (link->earlyCount == SERVAL_LINK_EARLY_LOGS) {
				link->earlyFirst = (link->earlyFirst + 1) % SERVAL_LINK_EARLY_LOGS;
				--link->earlyCount;
			}
			memcpy(link->early[(link->earlyFirst + link->earlyCount) % SERVAL_LINK_EARLY_LOGS], frame, size);
			++link->earlyCount;
		}
	}
	if (link->next) {
		link->next->log(link->next, category, level, format, args);
	}
}

struct mLogger* ServalLinkLogger(struct ServalLink* link, struct mLogger* next) {
	link->next = next;
	link->logger.log = _log;
	link->logger.filter = NULL; // every message reaches _log: the game's lines go to the debugger whatever the filter
	return &link->logger;
}

// --- Setting up ----------------------------------------------------------------

struct ServalLink* ServalLinkCreate(struct mCore* core) {
	struct ServalLink* link = calloc(1, sizeof(*link));
	link->core = core;
	link->socket = INVALID_SOCKET;
	link->d.type = DEBUGGER_CUSTOM;
	link->d.paused = _paused;
	GBAServalLinkPortInit(&link->port);
	link->port.ring = _ring;
	link->port.context = link;
	link->sendingCapacity = 0x1000;
	link->sending = malloc(link->sendingCapacity);
	return link;
}

void ServalLinkDestroy(struct ServalLink* link) {
	if (link->connected) {
		SocketClose(link->socket);
	}
	free(link->sending);
	free(link);
}

bool ServalLinkConnect(struct ServalLink* link, const char* hostPort, const char* token) {
	const char* colon = strrchr(hostPort, ':');
	if (!colon || colon == hostPort || !colon[1]) {
		mLOG(SERVAL_LINK, ERROR, "--link wants HOST:PORT, not %s", hostPort);
		return false;
	}
	char* end;
	long port = strtol(colon + 1, &end, 10);
	if (*end || port <= 0 || port > 65535) {
		mLOG(SERVAL_LINK, ERROR, "--link: no port in %s", hostPort);
		return false;
	}
	char host[256];
	size_t hostLength = (size_t) (colon - hostPort);
	if (hostPort[0] == '[' && hostLength >= 2 && hostPort[hostLength - 1] == ']') { // [::1]:PORT
		++hostPort;
		hostLength -= 2;
	}
	if (hostLength >= sizeof(host)) {
		mLOG(SERVAL_LINK, ERROR, "--link: the host is too long");
		return false;
	}
	memcpy(host, hostPort, hostLength);
	host[hostLength] = '\0';
	if (strlen(token) > 255) {
		mLOG(SERVAL_LINK, ERROR, "--link-token: at most 255 characters");
		return false;
	}
	strncpy(link->token, token, sizeof(link->token) - 1);

	SocketSubsystemInit();
	struct Address address;
	memset(&address, 0, sizeof(address));
	if (SocketResolveHost(host, &address)) {
		mLOG(SERVAL_LINK, ERROR, "--link: can't resolve %s", host);
		return false;
	}
	Socket socket = SocketConnectTCP((int) port, &address);
	if (SOCKET_FAILED(socket)) {
		mLOG(SERVAL_LINK, ERROR, "can't connect to the debugger at %s:%ld", host, port);
		return false;
	}
	SocketSetTCPPush(socket, 1); // TCP_NODELAY: small requests and replies
	SocketSetBlocking(socket, false);
	link->socket = socket;
	link->connected = true;

	// HELLO: proto_major, proto_minor, kind, version str, token str, capabilities u32.
	uint8_t payload[3 + 256 + 256 + 4];
	size_t n = 0;
	payload[n++] = PROTO_MAJOR;
	payload[n++] = PROTO_MINOR;
	payload[n++] = KIND_FORK;
	char version[256];
	snprintf(version, sizeof(version), "%s (mGBA %s)", SERVAL_EMU_VERSION, projectVersion);
	n += _putString(payload + n, version);
	n += _putString(payload + n, link->token);
	payload[n++] = CAPABILITIES;
	payload[n++] = 0;
	payload[n++] = 0;
	payload[n++] = 0;
	_send(link, MSG_HELLO, 0, 0, payload, n);
	_flush(link);
	return link->connected;
}

bool ServalLinkAttach(struct ServalLink* link, struct mDebugger* debugger) {
	if (link->core->platform(link->core) != mPLATFORM_GBA) {
		mLOG(SERVAL_LINK, ERROR, "the debug link needs a GBA game");
		return false;
	}
	if (!GBAServalLinkAttach(link->core->board, &link->port)) {
		mLOG(SERVAL_LINK, ERROR, "the CPU's component slot for the debug link is taken");
		return false;
	}
	struct mCoreCallbacks callbacks;
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.context = link;
	callbacks.videoFrameEnded = _frameEnded;
	link->core->addCoreCallbacks(link->core, &callbacks);
	mDebuggerAttachModule(debugger, &link->d);
	return true;
}

void ServalLinkReset(struct ServalLink* link) {
	GBAServalLinkPortReset(&link->port);
	if (link->mailbox) {
		_agentGone(link);
		link->mailbox = 0;
	}
	link->warnedMailbox = false;
	_flush(link);
}
