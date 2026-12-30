/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// Save states: the machine as it stands between two instructions, for the same game in the same
// build. The state is struct GBA as it lies in memory. The parts that belong to the host rather
// than the machine (the game, the BIOS, the recompiler's bookkeeping, pointers) stay as they are on
// loading, and the event queue is stored as the order of its events.

#include "gba.h"
#include "cpu/jit-internal.h"

#include <stdlib.h>
#include <string.h>

enum {
	STATE_MAGIC = 0x3A53424A,
	// The machine's events, as events() lists them.
	EVENTS = 12 + 4 + 12 + 7 + 4,
};

// Where the cartridge port's registers read in the ROM.
enum { GPIO_REGISTERS = 0xC4 };

struct StateHeader {
	uint32_t magic;
	uint32_t size;
	// Zero: pointers into the machine are kept as offsets from its start.
	uint64_t base;
	// The queue, soonest first, as indices into events(); queued is how many.
	uint8_t queue[EVENTS];
	uint8_t queued;
	// Whether the video event is an H-blank's or a line's.
	bool hblank;
	// The cartridge port's registers, which read in the ROM at 0x080000C4-C9, and whether they are
	// here (not in a state from before them).
	uint8_t gpioRegisters[6];
	bool gpioKept;
};

// Lists every event inside the machine in a fixed order, so a state can name them by number.
static void events(struct GBA* gba, struct Event* all[EVENTS]) {
	int n = 0;
	for (int i = 0; i < 4; ++i) {
		all[n++] = &gba->timers[i].event;
		all[n++] = &gba->timers[i].reloadWrite;
		all[n++] = &gba->timers[i].controlWrite;
		all[n++] = &gba->dma[i].start;
		all[n++] = &gba->irq.apply[i].event;
		all[n++] = &gba->irq.availableChange[i].event;
		all[n++] = &gba->irq.lineChange[i].event;
	}
	all[n++] = &gba->video.event;
	all[n++] = &gba->video.matchEvent;
	for (int i = 0; i < 3; ++i) {
		all[n++] = &gba->video.irqEvent[i];
	}
	all[n++] = &gba->video.latchEvent;
	all[n++] = &gba->video.captureEvent;
	all[n++] = &gba->audio.psg.frameEvent;
	all[n++] = &gba->savedata.dust;
	all[n++] = &gba->sio.completeEvent;
	all[n++] = &gba->sio.rfu.event;
}

// A state is a header and the whole struct GBA.
size_t gbaStateSize(void) {
	return sizeof(struct StateHeader) + sizeof(struct GBA);
}

// With a render thread, the lines drawn so far are in its copy of the renderer.
static void takeRenderer(struct GBA* gba, struct Renderer* out) {
	if (!gba->renderThread) {
		return;
	}
	const struct Renderer* drawn = renderThreadRenderer(gba);
	uint8_t memoryChanged = out->memoryChanged;
	uint8_t vramChanged[sizeof(out->vramChanged)];
	memcpy(vramChanged, out->vramChanged, sizeof(vramChanged));
	memcpy(out, drawn, sizeof(*out));
	out->memoryChanged = memoryChanged;
	memcpy(out->vramChanged, vramChanged, sizeof(vramChanged));
	out->copy = false;
}

// Copies the machine as it is. The header records where the struct was, so pointers into it can be
// moved when it is loaded, and which events were queued, by number.
// A state holds the machine alone, so the same machine makes the same state in any process and on
// any CPU: what loading takes from the host (the game, the BIOS, the recompiler's bookkeeping,
// pointers, the frontend's settings) is left as zero, the line the renderer builds is scratch, and
// pointers into the machine are kept as offsets from its start.
static void leaveOutHost(const struct GBA* gba, struct GBA* saved) {
	saved->romSlot = 0;
	saved->multibootSlot = 0;
	saved->cart.fileSlot = 0;
	saved->cart.fileSize = 0;
	saved->exitLinkSlot = 0;
	saved->siteReturnSlot = 0;
	saved->siteValid = false;
	// Scratch the generated code writes as it leaves, read at once: what's left of the last exit
	// depends on how this device's recompiler cut the code into blocks.
	saved->exitPc = 0;
	memset(saved->exitOps, 0, sizeof(saved->exitOps));
	saved->exitReason = 0;
	saved->exitFlags = 0;
	saved->lookupSlot = 0;
	saved->hostStackSlot = 0;
	saved->jitRunning = false;
	memset(saved->jitScratch, 0, sizeof(saved->jitScratch));
	saved->jitDeferred = false;
	saved->jitLeave = false;
	saved->inEvent = false;
	saved->jitBase = 0;
	saved->biosPrefetchNext = 0;
	// The cartridge's counter is only read within a burst, whose first access sets it, and a state
	// never falls inside one. Compiled code leaves it where it was while stepping moves it on.
	saved->romLatch = 0;
	saved->romNext = 0;
	// Only the cartridge charges a sequential fetch less, and not while the prefetch buffer reads on, so
	// otherwise the flag is kept as compiled code keeps it. A stopped buffer's start is set again before
	// it's read.
	if ((saved->cpu.r[15] >> 24) < REGION_ROM0 || (saved->cpu.r[15] >> 24) > REGION_ROM2_EX || saved->cpu.prefetching) {
		saved->cpu.fetchSeq = true;
	}
	if (!saved->cpu.prefetching) {
		saved->prefetcher.base = 0;
	}
	// The drawing code's 32-bit and byte copies of the palettes are rebuilt from the palettes when
	// used, at times that differ between the x86 and ARM drawing code, so they are saved as stale.
	memset(saved->renderer.normal32, 0, sizeof(saved->renderer.normal32));
	memset(saved->renderer.variant32, 0, sizeof(saved->renderer.variant32));
	memset(saved->renderer.bankBytes, 0, sizeof(saved->renderer.bankBytes));
	saved->renderer.palette32Stale = 0xFFFFFFFF;
	// With no H-blank request pending, IF's stable time only means far off, from whenever it was last set.
	if (!saved->irq.quietPending) {
		saved->irq.quietFrom = 0;
		saved->irq.ifStable = timingCpuTime(saved) + INT32_MAX;
	}
	// Inactive IRQ stages acquire their time and value when queued again.
	for (int i = 0; i < 4; ++i) {
		struct IrqChange* stages[] = { &saved->irq.apply[i], &saved->irq.availableChange[i], &saved->irq.lineChange[i] };
		for (int stage = 0; stage < 3; ++stage) {
			if (!stages[stage]->busy) {
				stages[stage]->event.when = 0;
				stages[stage]->value = false;
			}
		}
	}
	saved->idleMark = 0;
	saved->idleCycles = 0;
	saved->idleRuns = 0;
	saved->idleNext = 0;
	saved->idleLead = 0;
	saved->idleStable = 0;
	saved->eventRuns = 0;
	saved->idleHeadRuns = 0;
	memset(saved->jitStopPenalty, 0, sizeof(saved->jitStopPenalty));
	saved->traceFileSlot = 0;
	saved->traceFromPc = 0;
	saved->traceFromTime = 0;
	saved->traceLeft = 0;
	saved->tracing = false;
	saved->jitSlot = 0;
	saved->renderThreadSlot = 0;
	saved->sio.linkSlot = 0;
	saved->sio.airSlot = 0;
	saved->sio.rfu.attached = false;
	saved->earlyExit = false;
	saved->returnRequested = false;
	saved->biosLoaded = false;
	memset(saved->bios, 0, sizeof(saved->bios));
	saved->gpio.clockSlot = 0;
	saved->ereader.cardsSlot = 0;
	saved->gpio.clockContextSlot = 0;
	// Past what waits to be handed over, the sound buffer holds what was handed over already.
	if (saved->audio.outCount < sizeof(saved->audio.out) / sizeof(saved->audio.out[0])) {
		memset(&saved->audio.out[saved->audio.outCount], 0, sizeof(saved->audio.out) - saved->audio.outCount * sizeof(saved->audio.out[0]));
	}
	saved->savedata.backed = false;
	saved->renderer.rgb565 = false;
	saved->renderer.copy = false;
	memset(saved->iwramCode, 0, sizeof(saved->iwramCode));
	memset(saved->ewramCode, 0, sizeof(saved->ewramCode));
	saved->videoCode = false;
	saved->timing.rootSlot = 0;
	saved->timing.rerootSlot = 0;
	struct Event* all[EVENTS];
	events(saved, all);
	for (int i = 0; i < EVENTS; ++i) {
		all[i]->callbackSlot = 0;
		all[i]->contextSlot = 0;
		all[i]->nextSlot = 0;
	}
#if defined(__ARM_NEON)
	memset(saved->renderer.rowColor, 0, sizeof(saved->renderer.rowColor));
	memset(saved->renderer.rowFlags, 0, sizeof(saved->renderer.rowFlags));
#else
	memset(saved->renderer.row, 0, sizeof(saved->renderer.row));
#endif
	const uint8_t* base = (const uint8_t*) gba;
	saved->savedata.dataSlot = gba->savedata.data ? (uint64_t) (gba->savedata.data - base) : 0;
	saved->savedata.currentBankSlot = gba->savedata.currentBank ? (uint64_t) (gba->savedata.currentBank - base) : 0;
}

// Netplay's states leave out the picture, which Layer Selection draws differently per player. A
// frame's run can end partway into the next frame, with its first lines drawn (the CPU waiting
// through V-blank, say), and nothing draws those again before that frame is shown. So the picture
// at each of the last few netplay states is kept here, out of the state, and put back when the same
// machine loads the same point (a rollback). A state from another player leaves those lines black
// for a frame.
#define PICTURES_KEPT 32
static struct KeptPicture {
	const struct GBA* gba;
	uint32_t frame;
	int32_t time;
	uint16_t rows[SCREEN_HEIGHT][SCREEN_WIDTH];
}* picturesKept;
static int picturesKeptNext;

static void keepPicture(struct GBA* gba, const struct Renderer* renderer) {
	if (!picturesKept) {
		picturesKept = calloc(PICTURES_KEPT, sizeof(*picturesKept));
		if (!picturesKept) {
			return;
		}
	}
	struct KeptPicture* kept = &picturesKept[picturesKeptNext++ % PICTURES_KEPT];
	kept->gba = gba;
	kept->frame = gba->video.frameCounter;
	kept->time = timingCurrentTime(gba);
	memcpy(kept->rows, renderer->frame, sizeof(kept->rows));
}

static void restorePicture(struct GBA* gba) {
	for (int i = 0; picturesKept && i < PICTURES_KEPT; ++i) {
		const struct KeptPicture* kept = &picturesKept[i];
		if (kept->gba == gba && kept->frame == gba->video.frameCounter && kept->time == timingCurrentTime(gba)) {
			memcpy(gba->renderer.frame, kept->rows, sizeof(kept->rows));
			return;
		}
	}
}

// A machine going away: another made where it was isn't to take its pictures.
void statePicturesForget(const struct GBA* gba) {
	for (int i = 0; picturesKept && i < PICTURES_KEPT; ++i) {
		if (picturesKept[i].gba == gba) {
			picturesKept[i].gba = NULL;
		}
	}
}

void gbaSaveState(struct GBA* gba, void* state) {
	// With a sound thread, the sound so far is in its copy.
	audioThreadSync(gba);
	struct StateHeader header = { .magic = STATE_MAGIC, .size = sizeof(struct GBA), .base = 0 };
	struct Event* all[EVENTS];
	events(gba, all);
	// Events from outside the machine, such as a frontend's, aren't part of it.
	for (struct Event* event = gba->timing.root; event; event = event->next) {
		for (int i = 0; i < EVENTS; ++i) {
			if (all[i] == event) {
				header.queue[header.queued++] = i;
				break;
			}
		}
	}
	header.hblank = videoEventIsHblank(gba);
	if (gba->rom) {
		memcpy(header.gpioRegisters, &gba->rom[GPIO_REGISTERS], sizeof(header.gpioRegisters));
		header.gpioKept = true;
	}
	struct GBA* saved = (struct GBA*) ((uint8_t*) state + sizeof(header));
	memcpy(state, &header, sizeof(header));
	memcpy(saved, gba, sizeof(*gba));
	// Different run loops can fold elapsed CPU cycles into the clock at different times.
	int32_t const elapsed = saved->cpu.cycles;
	saved->timing.masterCycles += elapsed;
	saved->timing.globalCycles += elapsed;
	saved->cpu.cycles = 0;
	// Loading works the next event out from the queue. Until then it may stand at "now", which has
	// compiled code leave, on one device and not on another.
	saved->cpu.nextEvent = 0;
	takeRenderer(gba, &saved->renderer);
	// What the renderer keeps from the lines it drew depends on which copy drew which line only
	// with two render workers, and their merged renderer has none of it already
	// (renderThreadRenderer). Drawn by one renderer it is whole and the same for the same machine,
	// so it stays: a state loaded every frame (run-ahead) doesn't draw every line again. Netplay's
	// states leave it out, as players may draw differently and netplay compares the bytes.
	if (!stateKeepsRenderer) {
		// (with no layers left out by Layer Selection, which this line's DISPCNT has; each line sets
		// it and the backgrounds' switches from it again)
		saved->renderer.lineDispcnt = 0;
		renderForget(&saved->renderer);
		// What was drawn, too: Layer Selection draws differently per player. Every line is drawn
		// again after a load (renderForget leaves every line dirty), and those of the next frame
		// drawn already are kept aside (keepPicture).
		keepPicture(gba, &saved->renderer);
		memset(saved->renderer.frame, 0, sizeof(saved->renderer.frame));
		memset(saved->renderer.cache, 0, sizeof(saved->renderer.cache));
#if defined(__ARM_NEON)
		memset(saved->renderer.rowColor, 0, sizeof(saved->renderer.rowColor));
		memset(saved->renderer.rowFlags, 0, sizeof(saved->renderer.rowFlags));
#else
		memset(saved->renderer.row, 0, sizeof(saved->renderer.row));
#endif
	}
	saved->renderer.copyCycle = 0;
	leaveOutHost(gba, saved);
	// Channel Selection's mix isn't in the state; it's noted for a load of this same point.
	audioHeardSaved(gba);
}

// Converts a pointer into the saved struct GBA, kept as an offset from its start, into one for this
// struct.
static uint8_t* moved(struct GBA* gba, uint64_t offset) {
	return offset ? (uint8_t*) gba + offset : NULL;
}

// Tells the recompiler of each word of RAM with compiled code that the state loaded holds
// differently, as a store to it while playing would: only the blocks compiled from that word go, and
// a word that keeps changing comes to be read as its code runs. map and was are from before the
// load.
static void ramCodeWritten(struct GBA* gba, uint32_t base, const uint8_t* map, const uint8_t* ram, const uint8_t* was, size_t words) {
	static const uint8_t noCode[64];
	_Static_assert((SIZE_IWRAM / 4) % sizeof(noCode) == 0 && (SIZE_EWRAM / 4) % sizeof(noCode) == 0,
	               "RAM code maps must hold whole groups");
	for (size_t group = 0; group < words; group += sizeof(noCode)) {
		if (!memcmp(map + group, noCode, sizeof(noCode))) {
			continue;
		}
		for (size_t word = group; word < group + sizeof(noCode); ++word) {
			if (map[word] && memcmp(ram + word * 4, was + word * 4, 4)) {
				jitCodeWritten(gba, base + word * 4, 4);
			}
		}
	}
}

// Whether all compiled code must go: some of it was compiled from video memory, or for other wait
// states.
static bool codeOutdated(const struct GBA* gba, const struct GBA* saved) {
	return gba->videoCode || gba->prefetchEnabled != saved->prefetchEnabled || memcmp(gba->waitN16, saved->waitN16, sizeof(gba->waitN16)) ||
	       memcmp(gba->waitS16, saved->waitS16, sizeof(gba->waitS16)) || memcmp(gba->waitN32, saved->waitN32, sizeof(gba->waitN32)) ||
	       memcmp(gba->waitS32, saved->waitS32, sizeof(gba->waitS32));
}

// A state comes from a file, or from another console over netplay, so it is checked before it is
// taken. Its header must be this version's, with each event queued once, the video event among
// them; what the host set up for this game must be its own; and the machine's clocks and queue
// must be as it keeps them (stateFits), or the state is refused and the machine left as it was.
// Past that, each value used as an index, a divisor, a shift, a loop's bound or a pointer is
// brought into its range (stateChecked), in ways that leave every value the machine itself makes
// as it is, so a state it saved loads as it always did.
#define AT(field) offsetof(struct GBA, field)

enum {
	// events() lists the video event after the timers', DMA's and the interrupt stages' 28. It is
	// always queued: with nothing queued, a halted CPU would wait for ever.
	VIDEO_EVENT = 28,
	// A frame's lines and a line's cycles, as video.c has them.
	VIDEO_LINES = 228,
	LINE_CYCLES = 1232,
	// Events run when they come due, or as soon after as the CPU or DMA lets them: never as late as
	// this. An event that late could run with any lateness up to 2^31 cycles.
	OVERDUE_MOST = 0x100000,
};

// What the cartridge set up from its file: the mappers' tables and pages come from it.
static const struct {
	uint32_t offset, size;
} stateFixed[] = {
#define FIXED(field) { AT(field), sizeof(((struct GBA*) 0)->field) }
	FIXED(cart.matrix), FIXED(cart.multi), FIXED(cart.vfame),
#undef FIXED
};

// Every bool of the machine's a state holds, by its offset (the CPU's two in Loaded, and those the
// host sets after loading, aside): a byte other than 0 or 1 there is no bool, and the compiler may
// count on that, in arithmetic or as an index. Arrays of them and those in arrays are below.
static const uint32_t stateBools[] = {
	AT(cpu.prefetching), AT(prefetchEnabled), AT(dmaReenter), AT(lastAccessDma), AT(prefetchDisabled), AT(vramStall),
	AT(irq.ime), AT(irq.available), AT(irq.line), AT(irq.lineDriven), AT(irq.quietPending), AT(irq.quietLater),
	AT(video.drawn),
	AT(audio.psg.ch1.sweep.direction), AT(audio.psg.ch1.sweep.enable), AT(audio.psg.ch1.sweep.occurred),
	AT(audio.psg.ch1.envelope.direction), AT(audio.psg.ch1.control.stop),
	AT(audio.psg.ch2.sweep.direction), AT(audio.psg.ch2.sweep.enable), AT(audio.psg.ch2.sweep.occurred),
	AT(audio.psg.ch2.envelope.direction), AT(audio.psg.ch2.control.stop),
	AT(audio.psg.ch3.size), AT(audio.psg.ch3.bank), AT(audio.psg.ch3.enable), AT(audio.psg.ch3.stop), AT(audio.psg.ch3.readable),
	AT(audio.psg.ch4.envelope.direction), AT(audio.psg.ch4.power), AT(audio.psg.ch4.stop),
	AT(audio.psg.ch1Right), AT(audio.psg.ch2Right), AT(audio.psg.ch3Right), AT(audio.psg.ch4Right),
	AT(audio.psg.ch1Left), AT(audio.psg.ch2Left), AT(audio.psg.ch3Left), AT(audio.psg.ch4Left),
	AT(audio.psg.playingCh1), AT(audio.psg.playingCh2), AT(audio.psg.playingCh3), AT(audio.psg.playingCh4),
	AT(audio.psg.skipFrame), AT(audio.psg.enable), AT(audio.psg.cached),
	AT(audio.volumeChA), AT(audio.volumeChB), AT(audio.chARight), AT(audio.chALeft), AT(audio.chATimer),
	AT(audio.chBRight), AT(audio.chBLeft), AT(audio.chBTimer), AT(audio.enable),
	AT(savedata.dirty),
	AT(gpio.rtc.commandActive), AT(gpio.rtc.sckEdge), AT(gpio.rtc.sioOutput), AT(gpio.gyroEdge), AT(gpio.lightEdge), AT(gpio.rumble),
	AT(sio.rfu.pushing), AT(sio.rfu.open), AT(sio.rfu.answered), AT(sio.rfu.timed), AT(sio.rfu.exchange),
	AT(cart.vfameChanging), AT(cart.multiLocked),
	AT(renderer.spriteMosaic), AT(renderer.blendDirty), AT(renderer.paletteDirty), AT(renderer.stereo), AT(renderer.lineStereo),
	AT(renderer.forceTarget1), AT(renderer.oamDirty), AT(renderer.oamPending), AT(renderer.winN[0].on), AT(renderer.winN[1].on),
};

static void boolAt(uint8_t* bytes, size_t offset) {
	bytes[offset] = bytes[offset] != 0;
}

// The machine's time now, from a state's clocks (timingCurrentTime only reads them).
static uint32_t stateNow(const struct GBA* saved) {
	return timingCurrentTime((struct GBA*) saved);
}

static bool queueFits(const struct StateHeader* header) {
	if (header->queued > EVENTS) {
		return false;
	}
	uint64_t seen = 0;
	for (int i = 0; i < header->queued; ++i) {
		unsigned const n = header->queue[i];
		if (n >= EVENTS || (seen >> n & 1)) {
			return false;
		}
		seen |= 1ull << n;
	}
	return seen >> VIDEO_EVENT & 1;
}

static bool stateFits(struct GBA* gba, const struct StateHeader* header, const struct GBA* saved) {
	const uint8_t* bytes = (const uint8_t*) saved;
	for (size_t i = 0; i < sizeof(stateFixed) / sizeof(stateFixed[0]); ++i) {
		if (memcmp((const uint8_t*) gba + stateFixed[i].offset, bytes + stateFixed[i].offset, stateFixed[i].size)) {
			return false;
		}
	}
	// A multi-game cartridge's size is that of the game showing, which cartRestore copies in from
	// where the state has it in the file.
	if ((saved->romSize != gba->romSize && !gba->cart.multi) || saved->multibootSize != gba->multibootSize) {
		return false;
	}
	const struct Cart* cart = &saved->cart;
	if (gba->cart.multi && (saved->romSize > SIZE_ROM || cart->multiAt > gba->cart.fileSize ||
	                        cart->multiLength > gba->cart.fileSize - cart->multiAt || cart->multiLength > SIZE_ROM)) {
		return false;
	}
	// The CPU Clock, 25% to 400% in quarters (timing.c divides by them), and the two clocks, which
	// move together, with the cycles under way folded into them (gbaSaveState).
	if (saved->cpu.overclock < -3 || saved->cpu.overclock > 12 || saved->timing.masterCycles != (uint32_t) saved->timing.globalCycles ||
	    saved->cpu.cycles) {
		return false;
	}
	// The line, which the renderer's tables of lines are indexed by, and when it started: lines
	// start when something looks, and never a frame after the last (videoSync catches up a line at a
	// time).
	uint32_t const now = stateNow(saved);
	if (saved->video.vcount < 0 || saved->video.vcount >= VIDEO_LINES || now - saved->video.lineStart >= 2 * VIDEO_LINES * LINE_CYCLES) {
		return false;
	}
	// The queue: soonest first, by time and then by priority (the host's), as timingSchedule
	// keeps it, and none of it far overdue.
	struct Event* queued[EVENTS];
	struct Event* own[EVENTS];
	events((struct GBA*) saved, queued);
	events(gba, own);
	for (int i = 0; i < header->queued; ++i) {
		int const n = header->queue[i];
		if ((int32_t) (queued[n]->when - now) < -OVERDUE_MOST) {
			return false;
		}
		int const before = i ? header->queue[i - 1] : 0;
		int32_t const after = queued[before]->when - queued[n]->when;
		if (i && (after > 0 || (after == 0 && own[before]->priority > own[n]->priority))) {
			return false;
		}
	}
	// Save memory: its type, and its data and the bank Flash reads, kept as offsets into the
	// machine: none, or its storage (the bank either 64 KiB half of it). Once the type is known it
	// has its data, and Flash its bank.
	int type;
	_Static_assert(sizeof(saved->savedata.type) == sizeof(type), "the save type is read as an int");
	memcpy(&type, &saved->savedata.type, sizeof(type));
	uint64_t const storage = AT(savedata.storage);
	uint64_t const data = saved->savedata.dataSlot;
	uint64_t const bank = saved->savedata.currentBankSlot;
	if (type < SAVEDATA_AUTODETECT || type > SAVEDATA_SRAM512 || (data && data != storage) || (bank && bank != storage && bank != storage + 0x10000)) {
		return false;
	}
	if ((type > SAVEDATA_FORCE_NONE && !data) || ((type == SAVEDATA_FLASH512 || type == SAVEDATA_FLASH1M) && !bank)) {
		return false;
	}
	return true;
}

bool gbaStateFits(struct GBA* gba, const void* state, size_t size) {
	struct StateHeader header;
	if (size < gbaStateSize()) {
		return false;
	}
	memcpy(&header, state, sizeof(header));
	return header.magic == STATE_MAGIC && header.size == sizeof(struct GBA) && queueFits(&header) &&
	       stateFits(gba, &header, (const struct GBA*) ((const uint8_t*) state + sizeof(header)));
}

static void stateChecked(struct GBA* gba) {
	uint8_t* bytes = (uint8_t*) gba;
	for (size_t i = 0; i < sizeof(stateBools) / sizeof(stateBools[0]); ++i) {
		boolAt(bytes, stateBools[i]);
	}
	struct Event* all[EVENTS];
	events(gba, all);
	for (int i = 0; i < EVENTS; ++i) {
		boolAt((uint8_t*) &all[i]->endsRun, 0);
	}
	for (int i = 0; i < 4; ++i) {
		struct Timer* timer = &gba->timers[i];
		boolAt((uint8_t*) &timer->countUp, 0);
		boolAt((uint8_t*) &timer->doIrq, 0);
		boolAt((uint8_t*) &timer->enable, 0);
		boolAt((uint8_t*) &timer->running, 0);
		boolAt((uint8_t*) &gba->dma[i].fifo, 0);
		struct IrqChange* stages[3] = { &gba->irq.apply[i], &gba->irq.availableChange[i], &gba->irq.lineChange[i] };
		for (int stage = 0; stage < 3; ++stage) {
			boolAt((uint8_t*) &stages[stage]->value, 0);
			// A stage in flight is queued, and only then (scheduleChange schedules a free one).
			stages[stage]->busy = timingIsScheduled(gba, &stages[stage]->event);
		}
		boolAt((uint8_t*) &gba->sio.rfu.clients[i].active, 0);
		struct RenderBackground* bg = &gba->renderer.bg[i];
		boolAt((uint8_t*) &bg->refxWritten, 0);
		boolAt((uint8_t*) &bg->refyWritten, 0);
		boolAt((uint8_t*) &bg->objwinOnly, 0);
		boolAt((uint8_t*) &bg->variant, 0);
	}
	for (int i = 0; i < RFU_ROOMS; ++i) {
		boolAt((uint8_t*) &gba->sio.rfu.rooms[i].heard, 0);
		boolAt((uint8_t*) &gba->sio.rfu.rooms[i].live, 0);
	}
	for (size_t i = 0; i < sizeof(gba->renderer.stereoValue); ++i) {
		boolAt((uint8_t*) gba->renderer.stereoValue, i);
	}
	for (int y = 0; y < SCREEN_HEIGHT; ++y) {
		boolAt((uint8_t*) gba->renderer.cache[y].windowOn, 0);
		boolAt((uint8_t*) gba->renderer.cache[y].windowOn, 1);
	}

	// The CPU: its mode is the CPSR's, and it isn't inside an idle loop's probe.
	Loaded(gba);
	gba->idleProbing = false;
	// What compiled code and the cartridge bus leave as they go, saved as zero (leaveOutHost).
	gba->exitPc = 0;
	memset(gba->exitOps, 0, sizeof(gba->exitOps));
	gba->exitReason = 0;
	gba->exitFlags = 0;
	memset(gba->jitScratch, 0, sizeof(gba->jitScratch));
	gba->jitBase = 0;
	gba->biosPrefetchNext = 0;
	gba->romLatch = 0;
	gba->romNext = 0;

	memoryLoaded(gba);
	dmaLoaded(gba);
	timersLoaded(gba);
	audioLoaded(gba);
	gpioLoaded(gba);
	ereaderLoaded(gba);
	rfuLoaded(gba);
	renderLoaded(&gba->renderer);
}

#undef AT

// Loads a state. It is refused if it doesn't fit this machine (stateFits), leaving the machine as it
// was. What belongs to the host, such as the ROM, the compiled code and the frontend's callbacks, is
// kept from the running machine.
bool gbaLoadState(struct GBA* gba, const void* state, size_t size) {
	if (!gbaStateFits(gba, state, size)) {
		return false;
	}
	struct StateHeader header;
	memcpy(&header, state, sizeof(header));
	uint8_t* const headerBytes = (uint8_t*) &header;
	boolAt(headerBytes, offsetof(struct StateHeader, hblank));
	boolAt(headerBytes, offsetof(struct StateHeader, gpioKept));
	const struct GBA* saved = (const struct GBA*) ((const uint8_t*) state + sizeof(header));
	struct GBA* host = malloc(sizeof(*host));
	if (!host) {
		return false;
	}
	memcpy(host, gba, sizeof(*host));
	struct Event* all[EVENTS];
	struct Event* was[EVENTS];
	events(gba, all);
	events(host, was);
	memcpy(gba, saved, sizeof(*gba));

	// The host's side of it.
	gba->rom = host->rom;
	gba->multiboot = host->multiboot;
	gba->cart.file = host->cart.file;
	gba->cart.fileSize = host->cart.fileSize;
	gba->exitLink = host->exitLink;
	gba->siteReturn = host->siteReturn;
	gba->siteValid = false;
	gba->lookup = host->lookup;
	gba->hostStack = host->hostStack;
	gba->jitRunning = false;
	gba->jitDeferred = false;
	gba->jitLeave = false;
	gba->inEvent = host->inEvent;
	gba->idleMark = 0;
	gba->eventRuns = host->eventRuns;
	gba->idleHeadRuns = host->idleHeadRuns;
	memcpy(gba->jitStopPenalty, host->jitStopPenalty, sizeof(gba->jitStopPenalty));
	gba->traceFile = host->traceFile;
	gba->traceFromPc = host->traceFromPc;
	gba->traceFromTime = host->traceFromTime;
	gba->traceLeft = host->traceLeft;
	gba->tracing = host->tracing;
	gba->jit = host->jit;
	gba->renderThread = host->renderThread;
	gba->sio.link = host->sio.link;
	gba->sio.air = host->sio.air;
	gba->sio.rfu.attached = host->sio.rfu.attached;
	gba->earlyExit = false;
	gba->returnRequested = false;
	gba->biosLoaded = host->biosLoaded;
	memcpy(gba->bios, host->bios, sizeof(gba->bios));
	gba->gpio.clock = host->gpio.clock;
	gba->gpio.clockContext = host->gpio.clockContext;
	gba->ereader.cards = host->ereader.cards;
	gba->savedata.backed = host->savedata.backed;
	gba->savedata.data = moved(gba, saved->savedata.dataSlot);
	gba->savedata.currentBank = moved(gba, saved->savedata.currentBankSlot);
	gba->renderer.rgb565 = host->renderer.rgb565;
	gba->renderer.copy = false;
	memcpy(gba->iwramCode, host->iwramCode, sizeof(gba->iwramCode));
	memcpy(gba->ewramCode, host->ewramCode, sizeof(gba->ewramCode));
	gba->videoCode = host->videoCode;
	// What a cheat cartridge has the CPU watch, which compiled code is laid out around: the
	// cartridge's state sets it after this (fcd.c), throwing compiled code away if it changes.
	gba->cartTrapped = host->cartTrapped;
	gba->cartTrapAt = host->cartTrapAt;

	// The events: what they call, and their order among events due together, is the host's; when
	// they come and in what order is the state's.
	for (int i = 0; i < EVENTS; ++i) {
		all[i]->callback = was[i]->callback;
		all[i]->context = was[i]->context;
		all[i]->priority = was[i]->priority;
		all[i]->next = NULL;
	}
	videoEventRestore(gba, header.hblank);
	gba->timing.root = NULL;
	gba->timing.reroot = NULL;
	struct Event** link = &gba->timing.root;
	for (int i = 0; i < header.queued; ++i) {
		*link = all[header.queue[i]];
		link = &(*link)->next;
	}
	stateChecked(gba);
	bool const flush = codeOutdated(host, gba);
	timingResetNextEvent(gba);

	if (header.gpioKept && gba->rom) {
		memcpy(&gba->rom[GPIO_REGISTERS], header.gpioRegisters, sizeof(header.gpioRegisters));
	}
	jitStateLoaded(gba, flush);
	if (gba->jit && !flush) {
		ramCodeWritten(gba, 0x03000000, host->iwramCode, gba->iwram, host->iwram, sizeof(host->iwramCode));
		ramCodeWritten(gba, 0x02000000, host->ewramCode, gba->ewram, host->ewram, sizeof(host->ewramCode));
	}
	free(host);
	cartRestore(gba);
	if (!stateKeepsRenderer) {
		restorePicture(gba);
	}
	if (gba->renderThread) {
		renderThreadClone(gba);
	}
	renderHooksResync(gba);
	audioHeardLoaded(gba);
	audioThreadClone(gba);
	return true;
}
