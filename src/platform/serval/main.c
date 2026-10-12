/* Copyright (c) 2013-2015 Jeffrey Pfau
 * Copyright (c) 2026 Steven Gann
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// serval-emu: mGBA's SDL frontend (this file follows src/platform/sdl/main.c)
// with the Serval Engine debug link (link.c; SERVAL.md):
//
//     serval-emu --link 127.0.0.1:PORT --link-token TOKEN [mGBA's options] game.gba
//
// dials the debugger (Studio Advance) and carries the debug link between it
// and the game's agent. It differs from mGBA's SDL frontend in that, and in
// small things a debugger's emulator wants: the window is titled with the
// game, it draws with the software renderer and its loop sleeps until the
// core posts a frame (a stopped core, a parked game, costs no host CPU), and
// --shot saves frames as PNGs. The rest is mGBA's: its options (--scale, -g
// for the GDB stub, ...), keys and configuration.

#include "link.h"

#include "platform/sdl/main.h"

#include <mgba/core/config.h>
#include <mgba/core/core.h>
#include <mgba/core/input.h>
#include <mgba/core/serialize.h>
#include <mgba/core/thread.h>
#include <mgba/core/version.h>
#include <mgba/feature/commandline.h>
#include <mgba/internal/gba/input.h>
#include <mgba-util/vfs.h>

#include <SDL.h>

#include <errno.h>
#include <signal.h>

#ifndef ENABLE_DEBUGGERS
#error "serval-emu's debug link is a debugger module: it needs ENABLE_DEBUGGERS"
#endif

#define PORT "sdl"
#define SHOTS_MAX 64
#define KEYS_MAX 1024

struct ServalShot {
	uint32_t frame;
	const char* path;
};

struct ServalKeys {
	uint32_t from;
	uint32_t to;
	uint32_t mask;
};

struct ServalOptions {
	const char* link;
	const char* token;
	struct ServalShot shots[SHOTS_MAX];
	size_t nShots;
	struct ServalKeys keys[KEYS_MAX];
	size_t nKeys;
};

static const struct mOption _servalLongOptions[] = {
	{ "link", true, '\0' },
	{ "link-token", true, '\0' },
	{ "shot", true, '\0' },
	{ "keys", true, '\0' },
	{ 0 }
};

static const char* const _servalUsage =
	"\nDebug link options (Serval Engine's docs/debug-link.md):\n"
	"  --link HOST:PORT           Dial the debugger listening there (127.0.0.1)\n"
	"  --link-token TOKEN         The session's token, sent in HELLO\n"
	"\nFor tests (as Serval Engine's web pages' test mode):\n"
	"  --shot FRAME:FILE.png      Save the screen after FRAME frames (repeatable)\n"
	"  --keys FRAME:KEYS:LENGTH,...  Hold buttons for LENGTH frames from FRAME\n"
	"                             (A B s S R L U D r l: A, B, Select, Start, R, L,\n"
	"                             up, down, right, left; repeatable)\n"
	"  SIGUSR1                    Resets the game, as mGBA's reset key does";

static struct mStandardLogger _logger;
static struct VFile* _state = NULL;
static struct ServalOptions _serval;
static struct ServalLink* _link = NULL;
static mColor* _headlessBuffer = NULL;

static int _run(struct mSDLRenderer* renderer, struct mArguments* args);
static void _deinit(struct mSDLRenderer* renderer);

static bool _parseServal(struct mSubParser* parser, int option, const char* arg) {
	UNUSED(parser);
	UNUSED(option);
	UNUSED(arg);
	return false;
}

// --keys FRAME:KEYS:LENGTH,...: the web pages' test mode's buttons, with
// mgba-capture's letters.
static bool _parseKeys(struct ServalOptions* opts, const char* arg) {
	static const char letters[] = "ABsSrlUDRL"; // GBA_KEY_A to GBA_KEY_L, in KEYINPUT's order
	while (*arg) {
		char* end;
		unsigned long from = strtoul(arg, &end, 10);
		if (end == arg || *end != ':' || opts->nKeys == KEYS_MAX) {
			return false;
		}
		uint32_t mask = 0;
		for (arg = end + 1; *arg && *arg != ':' && *arg != ','; ++arg) {
			const char* key = strchr(letters, *arg);
			if (!key) {
				return false;
			}
			mask |= 1u << (key - letters);
		}
		unsigned long length = 1;
		if (*arg == ':') {
			length = strtoul(arg + 1, &end, 10);
			if (end == arg + 1) {
				return false;
			}
			arg = end;
		}
		if (*arg == ',') {
			++arg;
		} else if (*arg) {
			return false;
		}
		opts->keys[opts->nKeys].from = (uint32_t) from;
		opts->keys[opts->nKeys].to = (uint32_t) (from + length);
		opts->keys[opts->nKeys].mask = mask;
		++opts->nKeys;
	}
	return true;
}

static bool _parseLongServal(struct mSubParser* parser, const char* option, const char* arg) {
	struct ServalOptions* opts = parser->opts;
	if (strcmp(option, "link") == 0) {
		opts->link = arg;
		return true;
	}
	if (strcmp(option, "link-token") == 0) {
		opts->token = arg;
		return true;
	}
	if (strcmp(option, "keys") == 0) {
		return _parseKeys(opts, arg);
	}
	if (strcmp(option, "shot") == 0) {
		char* end;
		unsigned long frame = strtoul(arg, &end, 10);
		if (end == arg || *end != ':' || !end[1] || !frame || opts->nShots == SHOTS_MAX) {
			return false;
		}
		opts->shots[opts->nShots].frame = (uint32_t) frame;
		opts->shots[opts->nShots].path = end + 1;
		++opts->nShots;
		return true;
	}
	return false;
}

static void _servalSubParserInit(struct mSubParser* parser, struct ServalOptions* opts) {
	memset(parser, 0, sizeof(*parser));
	parser->usage = _servalUsage;
	parser->opts = opts;
	parser->parse = _parseServal;
	parser->parseLong = _parseLongServal;
	parser->longOptions = _servalLongOptions;
}

static void _loadState(struct mCoreThread* thread) {
	mCoreLoadStateNamed(thread->core, _state, SAVESTATE_RTC);
}

static void _setKeys(struct mCore* core, uint32_t frames) {
	uint32_t mask = 0;
	size_t i;
	for (i = 0; i < _serval.nKeys; ++i) {
		if (frames >= _serval.keys[i].from && frames < _serval.keys[i].to) {
			mask |= _serval.keys[i].mask;
		}
	}
	core->setKeys(core, mask);
}

static void _onStart(struct mCoreThread* thread) {
	if (_serval.nKeys) {
		_setKeys(thread->core, 0);
	}
}

// The core was reset (mGBA's reset key): the agent starts again.
static void _onReset(struct mCoreThread* thread) {
	if (_link) {
		ServalLinkReset(_link);
	}
	_onStart(thread);
}

#ifndef _WIN32
// SIGUSR1: the reset key's stand-in for tests, handled by the loop below.
static volatile sig_atomic_t _resetRequested = 0;

static void _requestReset(int signal) {
	UNUSED(signal);
	_resetRequested = 1;
}
#endif

// --keys: the next frame's buttons; --shot: the frame just ended, as a PNG.
static void _onFrame(struct mCoreThread* thread) {
	uint32_t frames = thread->core->frameCounter(thread->core) + 1;
	if (_serval.nKeys) {
		_setKeys(thread->core, frames);
	}
	size_t i;
	for (i = 0; i < _serval.nShots; ++i) {
		if (_serval.shots[i].frame != frames) {
			continue;
		}
		struct VFile* vf = VFileOpen(_serval.shots[i].path, O_CREAT | O_TRUNC | O_WRONLY);
		if (!vf || !mCoreTakeScreenshotVF(thread->core, vf)) {
			printf("serval-emu: can't save frame %u to %s\n", frames, _serval.shots[i].path);
		}
		if (vf) {
			vf->close(vf);
		}
	}
}

// The window's title: the game's (its ROM header's title, else its file's name).
static void _setTitle(struct mSDLRenderer* renderer, const char* path) {
#if SDL_VERSION_ATLEAST(2, 0, 0)
	struct mGameInfo info;
	memset(&info, 0, sizeof(info));
	renderer->core->getGameInfo(renderer->core, &info);
	char name[64];
	if (info.title[0]) {
		strncpy(name, info.title, sizeof(name) - 1);
		name[sizeof(name) - 1] = '\0';
	} else {
		const char* base = strrchr(path, '/');
		const char* back = strrchr(path, '\\');
		if (back && (!base || back > base)) {
			base = back;
		}
		snprintf(name, sizeof(name), "%s", base ? base + 1 : path);
	}
	char title[96];
	snprintf(title, sizeof(title), "%s - serval-emu", name);
	SDL_SetWindowTitle(renderer->window, title);
#else
	UNUSED(renderer);
	UNUSED(path);
#endif
}

#if SDL_VERSION_ATLEAST(2, 0, 0)
// The software renderer's loop (sw-sdl2.c's), but sleeping until the core
// posts a frame, or for at most 10 ms to see to input, instead of polling:
// mGBA's loop costs a host core whether frames come or not.
static void _runloop(struct mSDLRenderer* renderer, void* user) {
	struct mCoreThread* context = user;
	struct mCoreSync* sync = &context->impl->sync;
	SDL_Event event;

	while (mCoreThreadIsActive(context)) {
		while (SDL_PollEvent(&event)) {
			mSDLHandleEvent(context, &renderer->player, &event);
		}
#ifndef _WIN32
		if (_resetRequested) {
			_resetRequested = 0;
			mCoreThreadReset(context);
		}
#endif

		MutexLock(&sync->videoFrameMutex);
		if (!sync->videoFramePending && !sync->videoFrameWait) {
			ConditionWaitTimed(&sync->videoFrameAvailableCond, &sync->videoFrameMutex, 10);
		}
		MutexUnlock(&sync->videoFrameMutex);

		if (mCoreSyncWaitFrameStart(sync) && !_headlessBuffer) {
			SDL_UnlockTexture(renderer->sdlTex);
			SDL_RenderCopy(renderer->sdlRenderer, renderer->sdlTex, 0, 0);
			SDL_RenderPresent(renderer->sdlRenderer);
			int stride;
			SDL_LockTexture(renderer->sdlTex, 0, (void**) &renderer->outputBuffer, &stride);
			renderer->core->setVideoBuffer(renderer->core, renderer->outputBuffer, stride / BYTES_PER_PIXEL);
		}
		mCoreSyncWaitFrameEnd(sync);
	}
}
#endif

int main(int argc, char** argv) {
#ifdef _WIN32
	AttachConsole(ATTACH_PARENT_PROCESS);
	freopen("CONOUT$", "w", stdout);
#else
	signal(SIGPIPE, SIG_IGN); // a debugger gone is the debug link's to see, not a signal
	signal(SIGUSR1, _requestReset);
#endif
	struct mSDLRenderer renderer = {0};

	struct mCoreOptions opts = {
		.useBios = true,
		.rewindEnable = true,
		.rewindBufferCapacity = 600,
		.rewindBufferInterval = 1,
		.audioBuffers = 1024,
		.videoSync = false,
		.audioSync = true,
		.volume = 0x100,
		.logLevel = mLOG_WARN | mLOG_ERROR | mLOG_FATAL,
	};

	struct mArguments args;
	struct mGraphicsOpts graphicsOpts;

	struct mSubParser subparsers[2];
	mSubParserGraphicsInit(&subparsers[0], &graphicsOpts);
	_servalSubParserInit(&subparsers[1], &_serval);
	bool parsed = mArgumentsParse(&args, argc, argv, subparsers, 2);
	if (!args.fname && !args.showVersion) {
		parsed = false;
	}
	if (parsed && _serval.token && !_serval.link) {
		puts("serval-emu: --link-token without --link");
		parsed = false;
	}
	if (!parsed || args.showHelp) {
		usage(argv[0], NULL, NULL, subparsers, 2);
		mArgumentsDeinit(&args);
		return !parsed;
	}
	if (args.showVersion) {
		printf("serval-emu %s (mGBA %s)\n", SERVAL_EMU_VERSION, projectVersion);
		mArgumentsDeinit(&args);
		return 0;
	}

	if (!SDL_OK(SDL_Init(SDL_INIT_VIDEO))) {
		printf("Could not initialize video: %s\n", SDL_GetError());
		mArgumentsDeinit(&args);
		return 1;
	}

	renderer.core = mCoreFind(args.fname);
	if (!renderer.core) {
		printf("Could not run game. Are you sure the file exists and is a compatible game?\n");
		mArgumentsDeinit(&args);
		return 1;
	}

	if (!renderer.core->init(renderer.core)) {
		mArgumentsDeinit(&args);
		return 1;
	}

	renderer.core->baseVideoSize(renderer.core, &renderer.width, &renderer.height);
	renderer.ratio = graphicsOpts.multiplier;
	if (renderer.ratio == 0) {
		renderer.ratio = 1;
	}
	opts.width = renderer.width * renderer.ratio;
	opts.height = renderer.height * renderer.ratio;

	mInputMapInit(&renderer.core->inputMap, &GBAInputInfo);
	mCoreInitConfig(renderer.core, PORT);
	mArgumentsApply(&args, subparsers, 2, &renderer.core->config);

	mCoreConfigSetDefaultIntValue(&renderer.core->config, "logToStdout", true);
	mCoreConfigLoadDefaults(&renderer.core->config, &opts);
	mCoreLoadConfig(renderer.core);
	mStandardLoggerInit(&_logger);
	mStandardLoggerConfig(&_logger, &renderer.core->config);
	mLogSetDefaultLogger(&_logger.d);

	renderer.viewportWidth = renderer.core->opts.width;
	renderer.viewportHeight = renderer.core->opts.height;
	renderer.player.fullscreen = renderer.core->opts.fullscreen;
	renderer.player.windowUpdated = 0;

	renderer.lockAspectRatio = renderer.core->opts.lockAspectRatio;
	renderer.lockIntegerScaling = renderer.core->opts.lockIntegerScaling;
	renderer.interframeBlending = renderer.core->opts.interframeBlending;
	renderer.filter = renderer.core->opts.resampleVideo;

	// The software renderer, always (no OpenGL), with the loop above.
	mSDLSWCreate(&renderer);
#if SDL_VERSION_ATLEAST(2, 0, 0)
	renderer.runloop = _runloop;
#endif

	if (!renderer.init(&renderer)) {
		mArgumentsDeinit(&args);
		mCoreConfigDeinit(&renderer.core->config);
		renderer.core->deinit(renderer.core);
		return 1;
	}
	if (!renderer.outputBuffer) {
		// No SDL renderer to draw with (SDL's dummy video driver offers none
		// with SDL_RENDERER_ACCELERATED, which the software renderer asks
		// for): the core draws into a buffer of serval-emu's, which --shot
		// saves, and nothing is shown.
		_headlessBuffer = calloc(renderer.width * renderer.height, BYTES_PER_PIXEL);
		renderer.outputBuffer = _headlessBuffer;
		renderer.core->setVideoBuffer(renderer.core, _headlessBuffer, renderer.width);
	}

	renderer.player.bindings = &renderer.core->inputMap;
	mSDLInitBindingsGBA(&renderer.core->inputMap);
	mSDLInitEvents(&renderer.events);
	mSDLEventsLoadConfig(&renderer.events, mCoreConfigGetInput(&renderer.core->config));
	mSDLAttachPlayer(&renderer.events, &renderer.player, -1);
	mSDLPlayerLoadConfig(&renderer.player, mCoreConfigGetInput(&renderer.core->config));

#if SDL_VERSION_ATLEAST(2, 0, 0)
	renderer.core->setPeripheral(renderer.core, mPERIPH_RUMBLE, &renderer.player.rumble.d.d);
#endif

	int ret = _run(&renderer, &args);
	mSDLDetachPlayer(&renderer.events, &renderer.player);
	mInputMapDeinit(&renderer.core->inputMap);

	// sw-sdl2.c's deinit frees outputBuffer when the window is scaled, but
	// it is the texture's (or the headless buffer, freed here).
	free(_headlessBuffer);
	_headlessBuffer = NULL;
	renderer.outputBuffer = NULL;
	_deinit(&renderer);
	mStandardLoggerDeinit(&_logger);

	mArgumentsDeinit(&args);
	mCoreConfigFreeOpts(&opts);
	mCoreConfigDeinit(&renderer.core->config);
	renderer.core->deinit(renderer.core);

	return ret;
}

#if defined(_WIN32) && !defined(_UNICODE)
#include <mgba-util/string.h>

int wmain(int argc, wchar_t** argv) {
	char** argv8 = malloc(sizeof(char*) * argc);
	int i;
	for (i = 0; i < argc; ++i) {
		argv8[i] = utf16to8((uint16_t*) argv[i], wcslen(argv[i]) * 2);
	}
	__argv = argv8;
	int ret = main(argc, argv8);
	for (i = 0; i < argc; ++i) {
		free(argv8[i]);
	}
	free(argv8);
	return ret;
}
#endif

static int _run(struct mSDLRenderer* renderer, struct mArguments* args) {
	struct mCoreThread thread = {
		.core = renderer->core
	};
	if (!mCoreLoadFile(renderer->core, args->fname)) {
		return 1;
	}
	// Where a restriction to games built with Studio Advance would go, if it
	// is wanted (Studio Advance's docs/emulator-debugger.md, "Emulator
	// restriction"; a product decision, not made): here, before anything
	// runs, refusing a ROM that isn't one (by a mark the editor's builds
	// carry, checked in the loaded ROM) with a message, as a load that
	// fails above does. serval-emu loads any GBA ROM today.
	mCoreAutoloadSave(renderer->core);
	mArgumentsApplyFileLoads(args, renderer->core);
	_setTitle(renderer, args->fname);

#ifdef ENABLE_DEBUGGERS
	struct mDebugger debugger;
	mDebuggerInit(&debugger);
	bool hasDebugger = mArgumentsApplyDebugger(args, renderer->core, &debugger);
	if (_serval.link) {
		_link = ServalLinkCreate(renderer->core);
		if (!ServalLinkConnect(_link, _serval.link, _serval.token ? _serval.token : "") ||
		    !ServalLinkAttach(_link, &debugger)) {
			printf("serval-emu: no debug link with %s\n", _serval.link);
			ServalLinkDestroy(_link);
			_link = NULL;
			mDebuggerDeinit(&debugger);
			renderer->core->unloadROM(renderer->core);
			return 1;
		}
	}
	bool attachDebugger = hasDebugger || _link;
	if (attachDebugger) {
		mDebuggerAttach(&debugger, renderer->core);
		if (hasDebugger) {
			mDebuggerEnter(&debugger, DEBUGGER_ENTER_MANUAL, NULL);
		}
	} else {
		mDebuggerDeinit(&debugger);
	}
#endif

	renderer->audio.samples = renderer->core->opts.audioBuffers;
	renderer->audio.sampleRate = 44100;
	thread.logger.logger = _link ? ServalLinkLogger(_link, &_logger.d) : &_logger.d;
	thread.resetCallback = _onReset;
	if (_serval.nShots || _serval.nKeys) {
		thread.frameCallback = _onFrame;
	}

	bool didFail = !mCoreThreadStart(&thread);

	if (!didFail) {
#if SDL_VERSION_ATLEAST(2, 0, 0)
		renderer->core->currentVideoSize(renderer->core, &renderer->width, &renderer->height);
		unsigned width = renderer->width * renderer->ratio;
		unsigned height = renderer->height * renderer->ratio;
		if (width != (unsigned) renderer->viewportWidth && height != (unsigned) renderer->viewportHeight) {
			SDL_SetWindowSize(renderer->window, width, height);
			renderer->player.windowUpdated = 1;
		}
		mSDLSetScreensaverSuspendable(&renderer->events, renderer->core->opts.suspendScreensaver);
		mSDLSuspendScreensaver(&renderer->events);
#endif
		if (mSDLInitAudio(&renderer->audio, &thread)) {
			if (args->savestate) {
				struct VFile* state = VFileOpen(args->savestate, O_RDONLY);
				if (state) {
					_state = state;
					mCoreThreadRunFunction(&thread, _loadState);
					_state = NULL;
					state->close(state);
				}
			}
			renderer->runloop(renderer, &thread);
			mSDLPauseAudio(&renderer->audio);
			if (mCoreThreadHasCrashed(&thread)) {
				didFail = true;
				printf("The game crashed!\n");
				mCoreThreadEnd(&thread);
			}
		} else {
			didFail = true;
			printf("Could not initialize audio.\n");
		}
#if SDL_VERSION_ATLEAST(2, 0, 0)
		mSDLResumeScreensaver(&renderer->events);
		mSDLSetScreensaverSuspendable(&renderer->events, false);
#endif

		mCoreThreadJoin(&thread);
	} else {
		printf("Could not run game. Are you sure the file exists and is a compatible game?\n");
	}
	renderer->core->unloadROM(renderer->core);

#ifdef ENABLE_DEBUGGERS
	if (attachDebugger) {
		renderer->core->detachDebugger(renderer->core);
		mDebuggerDeinit(&debugger);
	}
#endif
	if (_link) {
		GBAServalLinkDetach(renderer->core->board);
		ServalLinkDestroy(_link);
		_link = NULL;
	}

	return didFail;
}

static void _deinit(struct mSDLRenderer* renderer) {
	mSDLDeinitEvents(&renderer->events);
	mSDLDeinitAudio(&renderer->audio);
#if SDL_VERSION_ATLEAST(2, 0, 0)
	SDL_DestroyWindow(renderer->window);
#endif

	renderer->deinit(renderer);

	SDL_Quit();
}
