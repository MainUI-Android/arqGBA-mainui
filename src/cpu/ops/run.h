/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// The block interpreter's operations, and the one function that runs them. Included by backend.c.

// An operation: what runs it, and sixteen bytes in all on every CPU. Some are followed by slots
// that hold more of their operands.
union Op {
	struct {
		const void* run;
		union {
			struct {
				uint8_t a, b, c, d;
				union {
					uint32_t imm;
					// How far on another operation is, in bytes
					int32_t rel;
					// A load's or store's: the offset, the cycles to count before it, and what the
					// fetch after it costs past the prefetch buffer's (Ncyc - D)
					struct {
						int16_t offset;
						uint8_t cyc;
						int8_t miss;
					};
					struct {
						int16_t low, high;
					};
				};
			};
			// A check's
			uint16_t total;
			// A field of struct GBA near its start
			uint16_t field;
			// The four terms of the cycles outstanding (jit-compile.h); signed bytes in a to d where
			// they are part of another operation
			int16_t terms[4];
		};
	};
	uint32_t data[4];
	void* pointer;
	uint64_t align[2];
};
_Static_assert(sizeof(union Op) == 16, "operations are 16 bytes");

enum { NO_TERM = INT16_MIN };

// In enum AluOp's order
#define ALU_OPS(X) X(AND) X(EOR) X(SUB) X(RSB) X(ADD) X(ADC) X(SBC) X(RSC) X(TST) X(TEQ) X(CMP) X(CMN) X(ORR) X(MOV) X(BIC) X(MVN)
// The conditions, in their order
#define CONDITIONS(X) \
	X(EQ, !z) X(NE, z) X(CS, carry) X(CC, !carry) X(MI, (int32_t) n < 0) X(PL, (int32_t) n >= 0) X(VS, (int32_t) v < 0) X(VC, (int32_t) v >= 0) \
	X(HI, carry && z) X(LS, !carry || !z) X(GE, (int32_t) (n ^ v) >= 0) X(LT, (int32_t) (n ^ v) < 0) X(GT, z && (int32_t) (n ^ v) >= 0) X(LE, !z || (int32_t) (n ^ v) < 0)
// Operations a condition usually follows: each has forms for each condition that do the condition's
// operation too, which stays after it.
#define TESTS(X, ...) X(CMP, S, __VA_ARGS__) X(CMP, RS, __VA_ARGS__) X(SUB, S, __VA_ARGS__) X(ADD, S, __VA_ARGS__) X(TST, RS, __VA_ARGS__) X(TST, S, __VA_ARGS__) X(MOV, S, __VA_ARGS__)
// In enum MemKind's order
#define LOADS(X) X(LOAD32) X(LOAD16) X(LOAD8) X(LOADS8) X(LOADS16)
#define STORES(X) X(STORE32) X(STORE16) X(STORE8)
#define OTHERS(X) \
	X(MISS) X(WAIT) X(PEND) X(PEND_ALL) X(PEND_SET) X(CHECK) X(CHECK_R) X(CHECK_HEAD) X(CHECK_HEAD_R) X(RESTART) X(STOP) X(CLEAR) X(LITERAL) X(MISSED) \
	X(SET) X(FIELD) X(CARRY) X(M_SET) X(M_REG) X(VALUE) X(JUMP) X(JUMP_CHECK) X(JUMP_CHECK_R) X(PEND_JUMP) X(PEND_JUMP_CHECK) X(PEND_JUMP_CHECK_R) X(STOP_JUMP) X(STOP_JUMP_CHECK) X(STOP_JUMP_CHECK_R) X(STOP_SET) \
	X(LSL) X(LSR) X(ASR) X(ROR) X(RRX) X(LSL_C) X(LSR_C) X(ASR_C) X(ROR_C) X(RRX_C) X(BY_REG) X(BY_REG_C) \
	X(MOV_LSL) X(MOV_LSR) X(MOV_ASR) X(MOV_LSL_S) X(MOV_LSR_S) X(MOV_ASR_S) X(ADD_LSL) \
	X(PATCH_IMM) X(PATCH_IMM_C) X(PATCH_LSL) X(PATCH_LSL_C) X(PATCH_OFFSET) \
	X(ADDRESS) X(ADDRESS_I) X(ADDRESS_M) X(LOAD_PC) X(TRANSFER) X(TRANSFER_CHECK) X(TRANSFER_CHECK_R) \
	X(MULTIPLY_WAIT) X(MULTIPLY_CARRY) X(MUL) X(MUL_CHECK) X(MUL_S) X(MUL_S_CHECK) X(MLA) X(MLA_CHECK) X(MLA_S) X(MLA_S_CHECK) X(MULL) X(MRS) X(MSR) \
	X(EXECUTE) X(EXECUTE_GO) X(SYSTEM) X(STEP) \
	X(GO_ARM) X(GO_THUMB) X(BX) X(RELOAD) X(LINK) X(FORM_WORD) X(FORM) \
	X(IDLE) X(HEAD) X(CAREFUL) X(DEFER) X(DEFERRED)

enum {
#define X(N) OP_##N, OP_##N##_S, OP_##N##_R, OP_##N##_RS, OP_##N##_M, OP_##N##_MS,
	ALU_OPS(X)
#undef X
#define X(N, passes) OP_SKIP_##N, OP_PEND_SKIP_##N, OP_BRANCH_##N, OP_BRANCH_##N##_CHECK,
	CONDITIONS(X)
#undef X
#define TEST(T, F, N) OP_##T##_##F##_SKIP_##N, OP_##T##_##F##_PEND_SKIP_##N, OP_##T##_##F##_BRANCH_##N, OP_##T##_##F##_BRANCH_##N##_CHECK,
#define X(N, passes) TESTS(TEST, N)
	CONDITIONS(X)
#undef X
#undef TEST
	// Each load and store: a base and a constant, a base and a register, and an address worked out
	// before it; then those for cartridge code with the prefetch buffer. Each has a second form that
	// makes the check after it, still there after it, itself.
#define X(N) OP_##N##_I, OP_##N##_I_CHECK, OP_##N##_R, OP_##N##_R_CHECK, OP_##N##_A, OP_##N##_A_CHECK, \
	OP_##N##_IP, OP_##N##_IP_CHECK, OP_##N##_RP, OP_##N##_RP_CHECK, OP_##N##_AP, OP_##N##_AP_CHECK,
	LOADS(X)
	STORES(X)
#undef X
#define X(N) OP_##N,
	OTHERS(X)
#undef X
	OPS
};
// What an operation on data takes second: a constant, a register, or m, what an operation before
// it left
enum { FORM_IMM = 0, FORM_REG = 2, FORM_SHIFTED = 4 };
enum { ADDRESS_REG = 2, ADDRESS_READY = 4, ADDRESS_ROM_CODE = 6 };
enum { MULL_SIGNED = 1, MULL_ADDS = 2, MULL_FLAGS = 4 };
enum { TRANSFER_LOAD = 1, TRANSFER_BACK = 2, TRANSFER_TO_PC = 4 };

#define RARE(x) __builtin_expect(!!(x), 0)
// That no event falls inside an access, which compilers take a comparison with 0 not to be
#define USUAL(x) __builtin_expect(!!(x), 1)
#define RELATIVE(op, by) ((const union Op*) (const void*) ((const uint8_t*) (op) + (int32_t) (by)))

static inline uint32_t opsRor(uint32_t value, uint32_t by) {
	by &= 31;
	return (value >> by) | (value << (-by & 31));
}

// The time now, for cyc cycles counted from the next event.
static inline uint32_t timeOf(const struct GBA* gba, int32_t cyc) {
	return gba->timing.masterCycles + (uint32_t) gba->cpu.nextEvent + (uint32_t) cyc;
}

static inline void baseOut(struct GBA* gba) {
	gba->prefetcher.base = timeOf(gba, gba->jitBase);
}

static inline void baseIn(struct GBA* gba) {
	gba->jitBase = (int32_t) (gba->prefetcher.base - gba->timing.masterCycles - (uint32_t) gba->cpu.nextEvent);
}

// The cycle that stopping the prefetch buffer costs: 0 when it's stopped or far ahead.
static inline int stopPenalty(const struct GBA* gba, int32_t cyc, int32_t base) {
	if (!gba->cpu.prefetching) {
		return 0;
	}
	uint32_t const lead = (uint32_t) cyc - (uint32_t) base;
	return lead <= 127 ? gba->jitStopPenalty[gba->prefetcher.width == 4][gba->prefetcher.duty][lead] : 0;
}

// What a load of each kind makes of memory at p, for the address it asked for. p is aligned.
static inline __attribute__((always_inline)) uint32_t loadData(int kind, const uint8_t* p, uint32_t address) {
	uint32_t word;
	uint16_t half;
	switch (kind) {
	case MEM_LOAD32:
		memcpy(&word, p, 4);
		return opsRor(word, (address & 3) * 8);
	case MEM_LOAD16:
		memcpy(&half, p, 2);
		return opsRor(half, (address & 1) * 8);
	case MEM_LOADS16:
		if (address & 1) {
			return (uint32_t) (int8_t) p[1];
		}
		memcpy(&half, p, 2);
		return (uint32_t) (int16_t) half;
	case MEM_LOADS8:
		return (uint32_t) (int8_t) *p;
	default:
		return *p;
	}
}

static inline uint64_t both(uint32_t value, int32_t cyc) {
	return (uint64_t) (uint32_t) cyc << 32 | value;
}

// Goes through bus.c, events and all.
static uint64_t busAccess(struct GBA* gba, const union Op* op, int kind, uint32_t address, uint32_t value, int32_t cyc) {
	// The operation after it identifies the guest instruction, for reads of nothing (syncSite).
	gba->siteReturn = (void*) (uintptr_t) (op + 1);
	gba->cpu.cycles = cyc + gba->cpu.nextEvent;
	baseOut(gba);
	uint32_t result = jitSlowAccess(gba, kind, address, value);
	if (kind == MEM_LOADS8 || (kind == MEM_LOADS16 && (address & 1))) {
		result = (uint32_t) (int8_t) result;
	} else if (kind == MEM_LOADS16) {
		result = (uint32_t) (int16_t) result;
	}
	baseIn(gba);
	return both(result, gba->cpu.cycles - gba->cpu.nextEvent);
}

// Whether time cyc + cycles is still short of the time at when.
static inline bool before(const struct GBA* gba, int32_t cyc, uint32_t when) {
	return (int32_t) (timeOf(gba, cyc) - when) < 0;
}

// A load outside work RAM and the cartridge, or one an event may fall inside. Returns the value and,
// above it, the cycles.
static __attribute__((noinline)) uint64_t otherLoad(struct GBA* gba, const union Op* op, int kind, uint32_t address, int32_t cyc) {
	int const size = accessSize(kind);
	int const region = address >> 24;
	if (region == REGION_VRAM) {
		int const cycles = size == 4 ? 3 : 2;
		uint32_t const at = address & 0x1FFFF;
		if (!gba->vramStall && at < SIZE_VRAM && cyc + cycles < 0) {
			return both(loadData(kind, &gba->vram[at & ~(uint32_t) (size - 1)], address), cyc + cycles);
		}
	} else if (region == REGION_IO && size <= 2 && cyc + 2 < 0) {
		// The registers games poll that ioRead returns as stored
		uint32_t const reg = address & 0xFFFFFE;
		bool const stored = !reg || reg == REG_KEYINPUT || ((reg == REG_DISPSTAT || reg == REG_VCOUNT) && before(gba, cyc + 2, gba->video.stableUntil)) ||
		                    (reg == REG_IF && before(gba, cyc + 2, gba->irq.ifStable));
		if (stored) {
			return both(loadData(kind, (const uint8_t*) gba->io + (address & 0xFFFFFF & ~(uint32_t) (size - 1)), address), cyc + 2);
		}
	}
	return busAccess(gba, op, kind, address, 0, cyc);
}

// A store outside work RAM, or one an event may fall inside. Returns the cycles.
static __attribute__((noinline)) int32_t otherStore(struct GBA* gba, const union Op* op, int kind, uint32_t address, uint32_t value, int32_t cyc) {
	int const size = accessSize(kind);
	int const cycles = size == 4 ? 2 : 1;
	// Once a line's H-blank has come, C draws the line first.
	if (address >> 24 == REGION_VRAM && !gba->vramStall && !gba->videoCode && cyc + cycles < 0 && before(gba, cyc + cycles, gba->video.drawDue)) {
		uint32_t at = address & 0x1FFFF;
		bool lands = at < SIZE_VRAM;
		if (kind == MEM_STORE8) {
			// Into both halves of its halfword below the sprite tiles, and nowhere among them
			lands = at < ((gba->io[0] & 7) >= 3 ? 0x14000u : 0x10000u);
			value = (value & 0xFF) * 0x101;
		}
		if (lands || kind == MEM_STORE8) {
			if (lands) {
				size_t const bytes = size == 4 ? 4 : 2;
				at &= ~(uint32_t) (bytes - 1);
				if (memcmp(&gba->vram[at], &value, bytes)) {
					memcpy(&gba->vram[at], &value, bytes);
					gba->renderer.vramChanged[at >> 11] = 1;
				}
			}
			return cyc + cycles;
		}
	}
	return (int32_t) (busAccess(gba, op, kind, address, value, cyc) >> 32);
}

// A store hit a word compiled code covers.
static __attribute__((noinline)) int32_t codeStore(struct GBA* gba, const union Op* op, uint32_t address, int32_t cyc) {
	gba->siteReturn = (void*) (uintptr_t) (op + 1);
	gba->cpu.cycles = cyc + gba->cpu.nextEvent;
	baseOut(gba);
	jitHelperCodeWrite(gba, address);
	baseIn(gba);
	return gba->cpu.cycles - gba->cpu.nextEvent;
}

// Whether the cartridge answers a load with its data: not past its end, nor where an EEPROM may be.
static inline bool romAnswers(const struct GBA* gba, uint32_t address, uint32_t at) {
	return at < gba->romSize &&
	       ((address >> 24) != REGION_ROM2_EX || (gba->savedata.type != SAVEDATA_EEPROM && gba->savedata.type != SAVEDATA_EEPROM512));
}

// The same within a work RAM, with no wrapping: how nearly all go.
static inline __attribute__((always_inline)) int32_t transferRam(struct GBA* gba, const union Op* op, uint8_t* memory, const uint8_t* code, uint32_t at, int32_t cycles) {
	uint32_t* const r = gba->cpu.r;
	uint32_t left = op->imm & 0xFFFF;
	uint32_t const moved = r[op->a] + (uint32_t) ((int8_t) op->d * 4) + (uint32_t) ((int8_t) op->c * 4);
	uint8_t* p = memory + at;
	if (op->b & TRANSFER_LOAD) {
		bool const back = (op->b & TRANSFER_BACK) && !(left >> op->a & 1);
		do {
			memcpy(&r[__builtin_ctz(left)], p, 4);
			p += 4;
		} while (left &= left - 1);
		if (back) {
			r[op->a] = moved;
		}
		return cycles;
	}
	const uint8_t* const last = code + (at >> 2) + op[1].data[1];
	for (const uint8_t* q = code + (at >> 2); q < last; ++q) {
		if (RARE(*q)) {
			return -1;
		}
	}
	do {
		memcpy(p, &r[__builtin_ctz(left)], 4);
		p += 4;
	} while (left &= left - 1);
	if (op->b & TRANSFER_BACK) {
		r[op->a] = moved;
	}
	return cycles;
}

// An LDM or STM within one memory. Returns the cycles it took, or -1 having done nothing, for the
// exact CPU to run it.
static __attribute__((noinline)) int32_t transfer(struct GBA* gba, const union Op* op, int32_t cyc) {
	uint32_t* const r = gba->cpu.r;
	uint32_t const list = op->imm & 0xFFFF;
	int const count = (int) op[1].data[1];
	bool const load = op->b & TRANSFER_LOAD;
	uint32_t const first = r[op->a] + (uint32_t) ((int8_t) op->d * 4);
	int const region = first >> 24;
	if (USUAL(!(first & 3))) {
		uint32_t const bytes = 4 * (uint32_t) count;
		int32_t const cycles = count * (1 + gba->waitS32[region]) + (load ? 1 : 0);
		if (USUAL(region == REGION_IWRAM && (first & (SIZE_IWRAM - 1)) + bytes <= SIZE_IWRAM && cyc + cycles < 0)) {
			return transferRam(gba, op, gba->iwram, gba->iwramCode, first & (SIZE_IWRAM - 1), cycles);
		}
		if (region == REGION_EWRAM && (first & (SIZE_EWRAM - 1)) + bytes <= SIZE_EWRAM && cyc + cycles < 0) {
			return transferRam(gba, op, gba->ewram, gba->ewramCode, first & (SIZE_EWRAM - 1), cycles);
		}
	}
	if ((first & 3) || (first + 4 * (uint32_t) count - 4) >> 24 != (uint32_t) region) {
		return -1;
	}
	uint8_t* memory;
	const uint8_t* code = NULL;
	uint32_t mask;
	switch (region) {
	case REGION_IWRAM:
		memory = gba->iwram;
		code = gba->iwramCode;
		mask = SIZE_IWRAM - 1;
		break;
	case REGION_EWRAM:
		memory = gba->ewram;
		code = gba->ewramCode;
		mask = SIZE_EWRAM - 1;
		break;
	case REGION_PALETTE:
		memory = gba->palette;
		mask = SIZE_PALETTE - 1;
		break;
	case REGION_OAM:
		memory = gba->oam;
		mask = SIZE_OAM - 1;
		break;
	case REGION_VRAM:
		memory = gba->vram;
		mask = 0x1FFFF;
		break;
	default:
		return -1;
	}
	int32_t const cycles = count * (1 + gba->waitS32[region]) + (load ? 1 : 0);
	if (cyc + cycles >= 0) {
		return -1;
	}
	if (!code) {
		// As the exact CPU's, unless a store would make C do something first
		if ((op->b & TRANSFER_TO_PC) || (region == REGION_VRAM && (gba->vramStall || (first & mask) > SIZE_VRAM - 4 * (uint32_t) count)) ||
		    (!load && (gba->videoCode || !before(gba, cyc + cycles, gba->video.drawDue)))) {
			return -1;
		}
	}
	uint32_t at = first & mask;
	if (load) {
		uint32_t const base = r[op->a];
		for (uint32_t left = list; left; left &= left - 1, at = (at + 4) & mask) {
			memcpy(&r[__builtin_ctz(left)], &memory[at], 4);
		}
		if ((op->b & TRANSFER_BACK) && !(list >> op->a & 1)) {
			r[op->a] = base + (uint32_t) ((int8_t) op->d * 4) + (uint32_t) ((int8_t) op->c * 4);
		}
		return cycles;
	}
	if (code) {
		for (int k = 0; k < count; ++k) {
			if (code[((at + 4 * (uint32_t) k) & mask) >> 2]) {
				return -1;
			}
		}
		for (uint32_t left = list; left; left &= left - 1, at = (at + 4) & mask) {
			memcpy(&memory[at], &r[__builtin_ctz(left)], 4);
		}
	} else {
		for (uint32_t left = list; left; left &= left - 1, at = (at + 4) & mask) {
			const uint32_t* const from = &r[__builtin_ctz(left)];
			if (memcmp(&memory[at], from, 4)) {
				memcpy(&memory[at], from, 4);
				if (region == REGION_VRAM) {
					gba->renderer.vramChanged[at >> 11] = 1;
				} else {
					gba->renderer.memoryChanged |= region == REGION_OAM ? RENDER_OAM : RENDER_PALETTE;
				}
			}
		}
	}
	if (op->b & TRANSFER_BACK) {
		r[op->a] = first + (uint32_t) ((int8_t) op->c * 4);
	}
	return cycles;
}

// memorySetActiveRegion's bookkeeping for a PC write compiled code refills itself.
static inline void enterRegion(struct GBA* gba, int32_t region) {
	if (gba->activeRegion != region) {
		if (!gba->activeRegion) {
			gba->biosPrefetch = gba->biosPrefetchNext;
		}
		gba->activeRegion = region;
		gba->fetchRegion = region;
	}
}

// The refill of a PC write to pc. Returns the cycles it took, or -1 having done nothing, for
// jitHelperReload to do: to a region code rarely runs from, one the prefetch buffer is already
// reading, or a refill an event may fall inside.
static inline int32_t refill(struct GBA* gba, uint32_t pc, bool thumb, int32_t cyc) {
	uint32_t const region = pc >> 24;
	uint32_t const size = thumb ? 2 : 4;
	const uint8_t* const costs = thumb ? gba->writePcCost16 : gba->writePcCost32;
	if (region < REGION_ROM0) {
		int32_t const cost = costs[region];
		if (region == 1 || region == REGION_IO || cyc + cost >= 0) {
			return -1;
		}
		enterRegion(gba, (int32_t) region);
		return cost;
	}
	// A new burst starts at the second fetch.
	if (region > REGION_ROM2_EX || gba->prefetchDisabled || !((pc + size) & 0x1FFFF) || (gba->cpu.prefetching && gba->prefetcher.head == pc)) {
		return -1;
	}
	int32_t const cost = stopPenalty(gba, cyc, gba->jitBase) + costs[region];
	if (cyc + cost >= 0) {
		return -1;
	}
	gba->cpu.prefetching = false;
	if (gba->prefetchEnabled) {
		// Started by the first fetch, which the second waits on
		int32_t const duty = (thumb ? gba->waitS16[region] : gba->waitS32[region]) + 1;
		gba->cpu.prefetching = true;
		gba->prefetcher.width = (int) size;
		gba->prefetcher.duty = duty;
		gba->prefetcher.full = duty * (thumb ? 8 : 4);
		gba->prefetcher.head = pc + 2 * size;
		gba->jitBase = cyc + cost;
	}
	gba->romNext = gba->romLatch = (pc + 2 * size) & 0x1FFFFFF;
	gba->cpu.fetchSeq = true;
	gba->lastAccessDma = false;
	gba->dmaIdleCredit = 0;
	// After a refill, the IRQ check uses the mask as it is now.
	gba->cpu.irqMasked = gba->cpu.cpsr >> 7 & 1;
	enterRegion(gba, (int32_t) region);
	return cost;
}

// At a waiting loop's start: how many cycles of times round to skip (jit-compile.h's idleExit). op's
// slots are the loads through registers the loop doesn't change.
static __attribute__((noinline)) int32_t idleSkip(struct GBA* gba, const union Op* op, int32_t cyc) {
	bool const prefetch = op->b;
	int32_t skipped = 0;
	int32_t const round = cyc - gba->idleCycles;
	bool same = gba->idleMark == op->imm && gba->eventRuns == gba->idleRuns && gba->cpu.nextEvent == gba->idleNext &&
	            (!prefetch || gba->jitBase - cyc == gba->idleLead) && round > 0;
	int32_t left = ~cyc;
	for (int i = 0; same && i < op->a; ++i) {
		uint32_t const address = gba->cpu.r[op[1 + i].data[0]] + op[1 + i].data[1];
		if (address >= REGION_EWRAM << 24 && address < (REGION_IWRAM + 1) << 24) {
			continue;
		}
		if ((address & ~3u) != ((REGION_IO << 24) | REG_DISPSTAT) || gba->video.stableUntil != gba->idleStable) {
			same = false;
			break;
		}
		int32_t const stable = (int32_t) (gba->video.stableUntil - timeOf(gba, cyc)) - 1;
		left = stable < left ? stable : left;
	}
	if (same && left >= 0) {
		skipped = left / round * round;
		if (prefetch) {
			gba->jitBase += skipped;
		}
	}
	cyc += skipped;
	gba->idleMark = 0;
	gba->idleCycles = cyc;
	gba->idleRuns = gba->eventRuns;
	gba->idleNext = gba->cpu.nextEvent;
	gba->idleLead = gba->jitBase - cyc;
	gba->idleStable = gba->video.stableUntil;
	return skipped;
}

// (each operation keeps a jump of its own, which the CPU's branch predictor tells apart)
#ifdef __clang__
#define RUNNER __attribute__((noinline))
#else
#define RUNNER __attribute__((noinline, noclone, optimize("no-gcse", "no-crossjumping")))
#endif

// Runs operations from entry until they leave, and says why (enum ExitReason). Without a GBA it only
// tells where each kind is.
static RUNNER int opsRun(struct GBA* gba, const union Op* op, const void* const** table) {
	static const void* const labels[OPS] = {
#define X(N) &&N##_I, &&N##_IS, &&N##_R, &&N##_RS, &&N##_M, &&N##_MS,
		ALU_OPS(X)
#undef X
#define X(N, passes) &&SKIP_##N, &&PEND_SKIP_##N, &&BRANCH_##N, &&BRANCH_##N##_CHECK,
		CONDITIONS(X)
#undef X
#define TEST(T, F, N) &&T##_##F##_SKIP_##N, &&T##_##F##_PEND_SKIP_##N, &&T##_##F##_BRANCH_##N, &&T##_##F##_BRANCH_##N##_CHECK,
#define X(N, passes) TESTS(TEST, N)
		CONDITIONS(X)
#undef X
#undef TEST
#define X(N) &&N##_AT_I, &&N##_AT_I_CHECK, &&N##_AT_R, &&N##_AT_R_CHECK, &&N##_AT_A, &&N##_AT_A_CHECK, \
	&&N##_AT_IP, &&N##_AT_IP_CHECK, &&N##_AT_RP, &&N##_AT_RP_CHECK, &&N##_AT_AP, &&N##_AT_AP_CHECK,
		LOADS(X)
		STORES(X)
#undef X
#define X(N) &&DO_##N,
		OTHERS(X)
#undef X
	};
	if (!gba) {
		*table = labels;
		return 0;
	}
	struct CPU* const cpu = &gba->cpu;
	uint32_t* const r = cpu->r;
	// Cycles counted from the next event
	int32_t cyc = cpu->cycles - cpu->nextEvent;
	// The flags: N and V in bit 31, Z when z is 0, the carry 0 or 1
	uint32_t n, z, carry, v;
	// What a shift left; an access's address and the value to store; a block's key
	uint32_t m = 0, address = 0, value = 0, key = 0;
	int reason;
	// gba->jitBase, which only what's called from here reads and writes there
	int32_t base;

#define BASE_OUT() (gba->jitBase = base)
#define BASE_IN() (base = gba->jitBase)
#define FLAGS_IN() (n = cpu->cpsr, z = ~cpu->cpsr & PSR_Z, carry = cpu->cpsr >> 29 & 1, v = cpu->cpsr << 3)
#define FLAGS_OUT() (cpu->cpsr = (cpu->cpsr & 0x0FFFFFFF) | (n & 0x80000000) | (uint32_t) !z << 30 | carry << 29 | (v >> 31) << 28)
#define SPILL() do { FLAGS_OUT(); cpu->cycles = cyc + cpu->nextEvent; BASE_OUT(); baseOut(gba); } while (0)
#define FILL() do { cyc = cpu->cycles - cpu->nextEvent; baseIn(gba); BASE_IN(); FLAGS_IN(); } while (0)
#define GO() goto *op->run
#define NEXT() do { ++op; GO(); } while (0)
	// Leaves for the exact CPU unless the instructions up to the next check end before the next
	// event.
#define CHECK() if (RARE(cyc + (int32_t) op->total >= 0)) { op = RELATIVE(op, op->rel); GO(); }
	// The fetch after one that may have stopped the buffer restarts it.
#define RESTART() (cpu->fetchSeq = true, cpu->prefetching = true)
	// The cycles outstanding, with all four terms
#define PEND_ALL(T, B, C, D) do { \
		int32_t const fromTime = cyc + (C); \
		int32_t const fromBase = base + (D); \
		int32_t const time = cyc + (T); \
		int32_t const ready = base + (B); \
		cyc = time > ready ? time : ready; \
		base = fromTime > fromBase ? fromTime : fromBase; \
	} while (0)
#define PEND_BYTES() PEND_ALL((int8_t) op->a, (int8_t) op->b, (int8_t) op->c, (int8_t) op->d)
	// and with the prefetch buffer's base set from the time alone
#define PEND_SET(T, C) do { base = cyc + (C); cyc += (T); } while (0)
	// Data or a refill from the cartridge stops the prefetch buffer: one cycle more if a read is
	// about to finish. DUTY is the duty cycle, WORDS whether it reads words.
#define STOP(DUTY, WORDS) do { uint32_t const lead = (uint32_t) cyc - (uint32_t) base; if (lead <= 127) { cyc += gba->jitStopPenalty[WORDS][DUTY][lead]; } } while (0)
	// The next operation, which is a check, made here
#define NEXT_CHECK() do { ++op; CHECK(); NEXT(); } while (0)
#define NEXT_CHECK_R() do { ++op; CHECK(); RESTART(); NEXT(); } while (0)
	baseIn(gba);
	BASE_IN();
	FLAGS_IN();
	GO();

	// Data processing: x and y, the result d
#define LOGIC_FLAGS() n = z = d
#define ADD_FLAGS() n = z = d; v = ~(x ^ y) & (x ^ d)
#define SUB_FLAGS() n = z = d; v = (x ^ y) & (x ^ d)
#define DO_AND(S) uint32_t const d = x & y; if (S) { LOGIC_FLAGS(); } r[op->a] = d
#define DO_EOR(S) uint32_t const d = x ^ y; if (S) { LOGIC_FLAGS(); } r[op->a] = d
#define DO_ORR(S) uint32_t const d = x | y; if (S) { LOGIC_FLAGS(); } r[op->a] = d
#define DO_BIC(S) uint32_t const d = x & ~y; if (S) { LOGIC_FLAGS(); } r[op->a] = d
#define DO_MOV(S) (void) x; uint32_t const d = y; if (S) { LOGIC_FLAGS(); } r[op->a] = d
#define DO_MVN(S) (void) x; uint32_t const d = ~y; if (S) { LOGIC_FLAGS(); } r[op->a] = d
#define DO_TST(S) uint32_t const d = x & y; LOGIC_FLAGS()
#define DO_TEQ(S) uint32_t const d = x ^ y; LOGIC_FLAGS()
#define DO_ADD(S) uint32_t const d = x + y; if (S) { ADD_FLAGS(); carry = d < x; } r[op->a] = d
#define DO_CMN(S) uint32_t const d = x + y; ADD_FLAGS(); carry = d < x
#define DO_SUB(S) uint32_t const d = x - y; if (S) { SUB_FLAGS(); carry = x >= y; } r[op->a] = d
#define DO_CMP(S) uint32_t const d = x - y; SUB_FLAGS(); carry = x >= y
#define DO_RSB(S) uint32_t const d = y - x; if (S) { n = z = d; v = (y ^ x) & (y ^ d); carry = y >= x; } r[op->a] = d
#define DO_ADC(S) uint64_t const w = (uint64_t) x + y + carry; uint32_t const d = (uint32_t) w; if (S) { ADD_FLAGS(); carry = (uint32_t) (w >> 32); } r[op->a] = d
#define DO_SBC(S) uint64_t const w = (uint64_t) x + (uint32_t) ~y + carry; uint32_t const d = (uint32_t) w; if (S) { SUB_FLAGS(); carry = (uint32_t) (w >> 32); } r[op->a] = d
#define DO_RSC(S) uint64_t const w = (uint64_t) y + (uint32_t) ~x + carry; uint32_t const d = (uint32_t) w; if (S) { n = z = d; v = (y ^ x) & (y ^ d); carry = (uint32_t) (w >> 32); } r[op->a] = d
#define X(N) \
	N##_I: { uint32_t const x = r[op->b], y = op->imm; DO_##N(0); } NEXT(); \
	N##_IS: { uint32_t const x = r[op->b], y = op->imm; DO_##N(1); } NEXT(); \
	N##_R: { uint32_t const x = r[op->b], y = r[op->c]; DO_##N(0); } NEXT(); \
	N##_RS: { uint32_t const x = r[op->b], y = r[op->c]; DO_##N(1); } NEXT(); \
	N##_M: { uint32_t const x = r[op->b], y = m; DO_##N(0); } NEXT(); \
	N##_MS: { uint32_t const x = r[op->b], y = m; DO_##N(1); } NEXT();
	ALU_OPS(X)
#undef X

	// A condition that fails goes past what it's on. The fetch counts either way.
	// PEND_SKIP counts the cycles outstanding first; BRANCH is a jump taken when the condition passes,
	// which costs c more.
#define SKIP(passes) cyc += op->d; if (passes) { NEXT(); } op = RELATIVE(op, op->rel); GO();
#define PEND_SKIP(passes) PEND_BYTES(); if (passes) { NEXT(); } op = RELATIVE(op, op->rel); GO();
#define BRANCH(passes) cyc += op->d; if (passes) { cyc += op->c; op = RELATIVE(op, op->rel); GO(); } NEXT();
#define BRANCH_CHECK(passes) cyc += op->d; if (passes) { cyc += op->c; op = RELATIVE(op, op->rel); CHECK(); } NEXT();
#define SECOND_S op->imm
#define SECOND_RS r[op->c]
#define DO_TEST(T, F) { uint32_t const x = r[op->b], y = SECOND_##F; DO_##T(1); } ++op;
#define TEST(T, F, N, passes) \
	T##_##F##_SKIP_##N: DO_TEST(T, F) SKIP(passes) \
	T##_##F##_PEND_SKIP_##N: DO_TEST(T, F) PEND_SKIP(passes) \
	T##_##F##_BRANCH_##N: DO_TEST(T, F) BRANCH(passes) \
	T##_##F##_BRANCH_##N##_CHECK: DO_TEST(T, F) BRANCH_CHECK(passes)
#define X(N, passes) \
	SKIP_##N: SKIP(passes) \
	PEND_SKIP_##N: PEND_SKIP(passes) \
	BRANCH_##N: BRANCH(passes) \
	BRANCH_##N##_CHECK: BRANCH_CHECK(passes) \
	TESTS(TEST, N, passes)
	CONDITIONS(X)
#undef X
#undef TEST

	// Loads and stores. An access an event would fall inside goes to the exact CPU's access instead.
	// P: in cartridge code with the prefetch buffer, whose data accesses to the cartridge stop it, and
	// the fetch after one starts it again, nonsequential. Compiled code treats that as a fetch from
	// the buffer whose read finishes then; until the fetch, the buffer stays stopped for the exact CPU.
#define MISSED() do { if (RARE(!cpu->prefetching)) { cpu->fetchSeq = false; base = cyc + op->miss; } } while (0)
#define LOAD(N, FORM, P, WHERE, AFTER) \
	N##_AT_##FORM: { \
		uint32_t const at = WHERE; \
		uint32_t const region = at >> 24; \
		enum { KIND = MEM_##N, BYTES = KIND == MEM_LOAD32 ? 4 : KIND == MEM_LOAD16 || KIND == MEM_LOADS16 ? 2 : 1 }; \
		cyc += op->cyc; \
		if (region == REGION_IWRAM && USUAL(cyc + 2 < 0)) { \
			cyc += 2; \
			r[op->a] = loadData(KIND, &gba->iwram[at & (SIZE_IWRAM - BYTES)], at); \
			AFTER(); \
		} \
		if (region == REGION_EWRAM) { \
			int32_t const after = cyc + 2 + (BYTES == 4 ? gba->waitN32 : gba->waitN16)[REGION_EWRAM]; \
			if (USUAL(after < 0)) { \
				cyc = after; \
				r[op->a] = loadData(KIND, &gba->ewram[at & (SIZE_EWRAM - BYTES)], at); \
				AFTER(); \
			} \
		} else if (region - REGION_ROM0 <= REGION_ROM2_EX - REGION_ROM0) { \
			uint32_t const rom = at & (SIZE_ROM - BYTES); \
			int32_t const after = cyc + 2 + (P ? stopPenalty(gba, cyc, base) : 0) + (BYTES == 4 ? gba->waitN32 : gba->waitN16)[region]; \
			if (USUAL(after < 0 && romAnswers(gba, at, rom))) { \
				cyc = after; \
				cpu->prefetching = false; \
				r[op->a] = loadData(KIND, &gba->rom[rom], at); \
				if (P) { \
					MISSED(); \
				} \
				AFTER(); \
			} \
		} \
		BASE_OUT(); \
		uint64_t const got = otherLoad(gba, op, KIND, at, cyc); \
		BASE_IN(); \
		cyc = (int32_t) (got >> 32); \
		r[op->a] = (uint32_t) got; \
		if (P) { \
			MISSED(); \
		} \
		AFTER(); \
	}
#define STORE(N, FORM, P, WHERE, WHAT, AFTER) \
	N##_AT_##FORM: { \
		uint32_t const at = WHERE; \
		uint32_t const region = at >> 24; \
		uint32_t const what = WHAT; \
		enum { KIND = MEM_##N, BYTES = KIND == MEM_STORE32 ? 4 : KIND == MEM_STORE16 ? 2 : 1 }; \
		cyc += op->cyc; \
		if (region == REGION_IWRAM && USUAL(cyc + 1 < 0)) { \
			uint32_t const offset = at & (SIZE_IWRAM - BYTES); \
			memcpy(&gba->iwram[offset], &what, BYTES); \
			if (RARE(gba->iwramCode[offset >> 2])) { \
				BASE_OUT(); \
				cyc = codeStore(gba, op, at, cyc); \
				BASE_IN(); \
			} \
			cyc += 1; \
			AFTER(); \
		} \
		if (region == REGION_EWRAM) { \
			int32_t const cost = 1 + (BYTES == 4 ? gba->waitN32 : gba->waitN16)[REGION_EWRAM]; \
			if (USUAL(cyc + cost < 0)) { \
				uint32_t const offset = at & (SIZE_EWRAM - BYTES); \
				memcpy(&gba->ewram[offset], &what, BYTES); \
				if (RARE(gba->ewramCode[offset >> 2])) { \
					BASE_OUT(); \
					cyc = codeStore(gba, op, at, cyc); \
					BASE_IN(); \
				} \
				cyc += cost; \
				AFTER(); \
			} \
		} \
		BASE_OUT(); \
		cyc = otherStore(gba, op, KIND, at, what, cyc); \
		BASE_IN(); \
		if (P) { \
			MISSED(); \
		} \
		AFTER(); \
	}
#define AT_I (r[op->b] + (uint32_t) (int32_t) op->offset)
#define AT_R (r[op->b] + (r[op->c] << op->d))
#define X(N) \
	LOAD(N, I, 0, AT_I, NEXT) LOAD(N, I_CHECK, 0, AT_I, NEXT_CHECK) \
	LOAD(N, R, 0, AT_R, NEXT) LOAD(N, R_CHECK, 0, AT_R, NEXT_CHECK) \
	LOAD(N, A, 0, address, NEXT) LOAD(N, A_CHECK, 0, address, NEXT_CHECK) \
	LOAD(N, IP, 1, AT_I, NEXT) LOAD(N, IP_CHECK, 1, AT_I, NEXT_CHECK_R) \
	LOAD(N, RP, 1, AT_R, NEXT) LOAD(N, RP_CHECK, 1, AT_R, NEXT_CHECK_R) \
	LOAD(N, AP, 1, address, NEXT) LOAD(N, AP_CHECK, 1, address, NEXT_CHECK_R)
	LOADS(X)
#undef X
#define X(N) \
	STORE(N, I, 0, AT_I, r[op->a], NEXT) STORE(N, I_CHECK, 0, AT_I, r[op->a], NEXT_CHECK) \
	STORE(N, R, 0, AT_R, r[op->a], NEXT) STORE(N, R_CHECK, 0, AT_R, r[op->a], NEXT_CHECK) \
	STORE(N, A, 0, address, value, NEXT) STORE(N, A_CHECK, 0, address, value, NEXT_CHECK) \
	STORE(N, IP, 1, AT_I, r[op->a], NEXT) STORE(N, IP_CHECK, 1, AT_I, r[op->a], NEXT_CHECK_R) \
	STORE(N, RP, 1, AT_R, r[op->a], NEXT) STORE(N, RP_CHECK, 1, AT_R, r[op->a], NEXT_CHECK_R) \
	STORE(N, AP, 1, address, value, NEXT) STORE(N, AP_CHECK, 1, address, value, NEXT_CHECK_R)
	STORES(X)
#undef X

	// A lookup that finds nothing, or a dropped entry: the run loop goes on from key.
DO_MISS:
	gba->exitPc = key;
	reason = EXIT_LOOKUP;
	goto leave;

	// Cycles.
DO_WAIT:
	cyc += op->rel;
	NEXT();
DO_PEND_ALL:
	PEND_ALL(op->terms[0], op->terms[1], op->terms[2], op->terms[3]);
	NEXT();
DO_PEND_SET:
	PEND_SET(op->terms[0], op->terms[2]);
	NEXT();
DO_PEND: {
	int32_t const t = cyc;
	cyc = t + op->terms[0];
	if (op->terms[1] != NO_TERM && base + op->terms[1] > cyc) {
		cyc = base + op->terms[1];
	}
	int32_t const fromTime = op->terms[2] == NO_TERM ? INT32_MIN : t + op->terms[2];
	int32_t const fromBase = op->terms[3] == NO_TERM ? INT32_MIN : base + op->terms[3];
	base = fromTime > fromBase ? fromTime : fromBase;
	NEXT();
}
DO_CHECK:
	CHECK();
	NEXT();
DO_CHECK_R:
	CHECK();
	RESTART();
	NEXT();
	// An idle loop's head (jitIsIdleHead): once events have run since the run loop last looked at it,
	// it leaves for the run loop to look again. HEAD is before the check's own way out.
#define AT_HEAD() if (gba->eventRuns != gba->idleHeadRuns) { op = RELATIVE(op, op->rel) - 1; GO(); }
DO_CHECK_HEAD:
	AT_HEAD();
	CHECK();
	NEXT();
DO_CHECK_HEAD_R:
	AT_HEAD();
	CHECK();
	RESTART();
	NEXT();
DO_HEAD:
	// As a deferred event's exit leaves things
	gba->exitPc = op->imm;
	if (op->b) {
		gba->prefetcher.head = op->imm + op->b;
	}
	reason = EXIT_LOOKUP;
	goto leave;
DO_RESTART:
	RESTART();
	NEXT();
DO_STOP:
	STOP(op->b, op->c);
	NEXT();
DO_STOP_SET:
	STOP(op->b, op->c);
	PEND_SET(op->low, op->high);
	NEXT();
DO_CLEAR:
	cpu->fetchSeq = false;
	cpu->prefetching = false;
	NEXT();
DO_LITERAL:
	r[op->a] = op->imm;
	STOP(op->b, op->c);
	NEXT();
DO_MISSED:
	MISSED();
	NEXT();

	// Values.
DO_SET:
	r[op->a] = op->imm;
	NEXT();
DO_FIELD:
	memcpy((uint8_t*) gba + op->field, &op->imm, 4);
	NEXT();
DO_CARRY:
	carry = op->imm;
	NEXT();
DO_M_SET:
	m = op->imm;
	NEXT();
DO_M_REG:
	m = r[op->a];
	NEXT();
DO_VALUE:
	value = op->imm;
	NEXT();
	// Jumps: as they are, to a check, and to one that restarts the prefetch buffer. PEND_JUMP counts the
	// cycles outstanding first; STOP_JUMP stops the buffer and sets its base (a and d: PEND_SET's).
#define JUMPS(N, FIRST) \
	DO_##N: FIRST; op = RELATIVE(op, op->rel); GO(); \
	DO_##N##_CHECK: FIRST; op = RELATIVE(op, op->rel); CHECK(); NEXT(); \
	DO_##N##_CHECK_R: FIRST; op = RELATIVE(op, op->rel); CHECK(); RESTART(); NEXT();
	JUMPS(JUMP, cyc += op->d)
	JUMPS(PEND_JUMP, PEND_BYTES())
	JUMPS(STOP_JUMP, STOP(op->b, op->c); PEND_SET((int8_t) op->a, (int8_t) op->d))

	// Shifts by a constant, 1 to 32 but for LSL and ROR (1 to 31), and with the carry they leave.
#define SHIFTED(TO, COMPUTE) { uint32_t const x = r[op->b]; uint32_t const by = op->c; (void) by; TO = COMPUTE; } NEXT();
#define SHIFTED_C(TO, COMPUTE, CARRY) { uint32_t const x = r[op->b]; uint32_t const by = op->c; (void) by; TO = COMPUTE; carry = (CARRY) & 1; } NEXT();
#define BY_LSL (x << by)
#define BY_LSR ((uint32_t) ((uint64_t) x >> by))
#define BY_ASR ((uint32_t) ((int64_t) (int32_t) x >> by))
DO_LSL: SHIFTED(m, BY_LSL)
DO_LSR: SHIFTED(m, BY_LSR)
DO_ASR: SHIFTED(m, BY_ASR)
DO_ROR: SHIFTED(m, opsRor(x, by))
DO_RRX: SHIFTED(m, x >> 1 | carry << 31)
DO_LSL_C: SHIFTED_C(m, BY_LSL, x >> (32 - by))
DO_LSR_C: SHIFTED_C(m, BY_LSR, x >> (by - 1))
DO_ASR_C: SHIFTED_C(m, BY_ASR, x >> (by - 1))
DO_ROR_C: SHIFTED_C(m, opsRor(x, by), x >> (by - 1))
DO_RRX_C: SHIFTED_C(m, x >> 1 | carry << 31, x)
DO_MOV_LSL: SHIFTED(r[op->a], BY_LSL)
DO_MOV_LSR: SHIFTED(r[op->a], BY_LSR)
DO_MOV_ASR: SHIFTED(r[op->a], BY_ASR)
#define MOVED_C(COMPUTE, CARRY) { uint32_t const x = r[op->b]; uint32_t const by = op->c; uint32_t const d = COMPUTE; carry = (CARRY) & 1; n = z = d; r[op->a] = d; } NEXT();
DO_MOV_LSL_S: MOVED_C(BY_LSL, x >> (32 - by))
DO_MOV_LSR_S: MOVED_C(BY_LSR, x >> (by - 1))
DO_MOV_ASR_S: MOVED_C(BY_ASR, x >> (by - 1))
DO_ADD_LSL:
	r[op->a] = r[op->b] + (r[op->c] << op->d);
	NEXT();
	// m shifted by a register's low byte. An amount of zero keeps the carry.
DO_BY_REG_C:
DO_BY_REG: {
	uint32_t const by = r[op->b] & 0xFF;
	if (by) {
		uint32_t out;
		switch (op->c) {
		case SHIFT_LSL:
			out = by <= 32 ? (uint32_t) ((uint64_t) m << by >> 32) & 1 : 0;
			m = by < 32 ? m << by : 0;
			break;
		case SHIFT_LSR:
			out = by <= 32 ? m >> (by - 1) & 1 : 0;
			m = by < 32 ? m >> by : 0;
			break;
		case SHIFT_ASR:
			out = by < 32 ? m >> (by - 1) & 1 : m >> 31;
			m = (uint32_t) ((int32_t) m >> (by < 32 ? by : 31));
			break;
		default:
			m = opsRor(m, by);
			out = m >> 31;
			break;
		}
		if (op->a) {
			carry = out;
		}
	}
	NEXT();
}

	// Operands the game rewrites, read from the instruction word as they run.
#define WORD(OUT) uint32_t OUT; memcpy(&OUT, (const uint8_t*) gba + op->imm, 4)
DO_PATCH_IMM_C:
DO_PATCH_IMM: {
	WORD(word);
	uint32_t const by = word >> 7 & 30;
	m = opsRor(word & 0xFF, by);
	if (op->a && by) {
		carry = m >> 31;
	}
	NEXT();
}
DO_PATCH_LSL_C:
DO_PATCH_LSL: {
	WORD(word);
	uint32_t const by = word >> 7 & 31;
	uint32_t const x = r[op->b];
	m = x << by;
	if (op->a && by) {
		carry = x >> (32 - by) & 1;
	}
	NEXT();
}
DO_PATCH_OFFSET: {
	WORD(word);
	m = word & 0xFFF;
	m = word >> 23 & 1 ? m : -m;
	NEXT();
}

	// An access's address, the value it stores as it is before the base is written back, and the
	// base: d is 1 to write back the address, 2 to use the base as it is and move it after.
DO_ADDRESS:
	address = op->imm;
	NEXT();
#define ADDRESS_FROM(OFFSET) { \
		uint32_t const base = r[op->b]; \
		uint32_t const moved = base + (OFFSET); \
		value = r[op->a]; \
		address = op->d == 2 ? base : moved; \
		if (op->d) { \
			r[op->b] = moved; \
		} \
	} \
	NEXT();
DO_ADDRESS_I: ADDRESS_FROM(op->imm)
DO_ADDRESS_M: ADDRESS_FROM(op->c ? -m : m)
	// A load into r15, whose refill starts the buffer again: a is the kind.
DO_LOAD_PC: {
	uint32_t const region = address >> 24;
	if (region == REGION_IWRAM && USUAL(cyc + 2 < 0)) {
		cyc += 2;
		r[15] = loadData(op->a, &gba->iwram[address & (SIZE_IWRAM - (uint32_t) accessSize(op->a))], address);
		NEXT();
	}
	if (region - REGION_ROM0 <= REGION_ROM2_EX - REGION_ROM0) {
		uint32_t const bytes = (uint32_t) accessSize(op->a);
		uint32_t const rom = address & (SIZE_ROM - bytes);
		int32_t const after = cyc + 2 + (op->b ? stopPenalty(gba, cyc, base) : 0) + (bytes == 4 ? gba->waitN32 : gba->waitN16)[region];
		if (USUAL(after < 0 && romAnswers(gba, address, rom))) {
			cyc = after;
			cpu->prefetching = false;
			r[15] = loadData(op->a, &gba->rom[rom], address);
			NEXT();
		}
	}
	BASE_OUT();
	uint64_t const got = otherLoad(gba, op, op->a, address, cyc);
	BASE_IN();
	cyc = (int32_t) (got >> 32);
	r[15] = (uint32_t) got;
	NEXT();
}
	// An LDM or STM. The slot after it says how far on to go when it's done here; the operations
	// after that are the exact CPU's way.
#define TRANSFER(AFTER) { \
		cyc += op->cyc; \
		int32_t const cycles = transfer(gba, op, cyc); \
		if (cycles >= 0) { \
			cyc += cycles; \
			op = RELATIVE(op, op[1].data[0]); \
			AFTER; \
			GO(); \
		} \
		op += 2; \
		GO(); \
	}
DO_TRANSFER: TRANSFER((void) 0)
DO_TRANSFER_CHECK: TRANSFER(CHECK(); ++op)
DO_TRANSFER_CHECK_R: TRANSFER(CHECK(); RESTART(); ++op)

	// Multiplies. The multiplier stops early once the rest of the operand is all zeros (or all ones,
	// when signed).
#define MULTIPLY_CYCLES(X, SIGN, EXTRA) do { \
		uint32_t x = X; \
		if (SIGN) { \
			x ^= (uint32_t) ((int32_t) x >> 31); \
		} \
		cyc += (31 - __builtin_clz(x | 1)) / 8 + 1 + (EXTRA); \
	} while (0)
DO_MULTIPLY_WAIT:
	cyc += op->cyc;
	MULTIPLY_CYCLES(r[op->a], op->b, op->c);
	NEXT();
DO_MULTIPLY_CARRY:
	gba->jitScratch[0] = r[op->a];
	gba->jitScratch[1] = r[op->b];
	gba->jitScratch[2] = op->c == 0xFF ? 0 : r[op->c];
	gba->jitScratch[3] = op->d == 0xFF ? 0 : r[op->d];
	carry = jitMultiplyCarry(gba, op->imm);
	NEXT();
	// These count their own cycles: offset is the multiplier's register, which can be the destination.
#define MULTIPLY(N, EXTRA, PRODUCT) \
	DO_##N: cyc += op->cyc; MULTIPLY_CYCLES(r[op->offset], true, EXTRA); PRODUCT; NEXT(); \
	DO_##N##_CHECK: cyc += op->cyc; MULTIPLY_CYCLES(r[op->offset], true, EXTRA); PRODUCT; NEXT_CHECK();
	MULTIPLY(MUL, 0, r[op->a] = r[op->b] * r[op->c])
	MULTIPLY(MUL_S, 0, n = z = r[op->a] = r[op->b] * r[op->c])
	MULTIPLY(MLA, 1, r[op->a] = r[op->b] * r[op->c] + r[op->d])
	MULTIPLY(MLA_S, 1, n = z = r[op->a] = r[op->b] * r[op->c] + r[op->d])
DO_MULL: {
	uint64_t w = op->imm & MULL_SIGNED ? (uint64_t) ((int64_t) (int32_t) r[op->b] * (int32_t) r[op->c]) : (uint64_t) r[op->b] * r[op->c];
	if (op->imm & MULL_ADDS) {
		w += (uint64_t) r[op->d] << 32 | r[op->a];
	}
	r[op->a] = (uint32_t) w;
	r[op->d] = (uint32_t) (w >> 32);
	if (op->imm & MULL_FLAGS) {
		n = (uint32_t) (w >> 32);
		z = (uint32_t) w | n;
	}
	NEXT();
}

	// The status registers.
DO_MRS:
	FLAGS_OUT();
	r[op->a] = op->b ? cpu->spsr : cpu->cpsr;
	NEXT();
	// Tried first without the exact CPU, which the operations after it call. The slot says how far on
	// to go when it's done here.
DO_MSR: {
	FLAGS_OUT();
	uint32_t const left = jitHelperMsrFast(gba, m, op->imm);
	FLAGS_IN();
	op = left ? op + 2 : RELATIVE(op, op[1].data[0]);
	GO();
}

	// The exact CPU runs the instruction, its fetch counted. The slot holds its address (with bit 0
	// set in Thumb), the two opcodes after it, and where the prefetch buffer reads next (b: whether
	// it does).
#define HELPER_STATE() do { \
		if (op->b) { \
			gba->prefetcher.head = op[1].data[3]; \
		} \
		SPILL(); \
		r[15] = (op[1].data[0] & ~1u) + (op[1].data[0] & 1 ? 4 : 8); \
		cpu->prefetch[0] = op[1].data[1]; \
		cpu->prefetch[1] = op[1].data[2]; \
	} while (0)
DO_EXECUTE:
	HELPER_STATE();
	jitHelperExecute(gba, op->imm, op[1].data[0]);
	FILL();
	op += 2;
	GO();
DO_EXECUTE_GO:
	HELPER_STATE();
	key = jitHelperExecute(gba, op->imm, op[1].data[0]);
	FILL();
	goto system;
	// a: whether it writes r15
DO_SYSTEM:
	HELPER_STATE();
	key = jitHelperSystem(gba, op->imm, op[1].data[0]);
	FILL();
	if (key == JIT_EXACT) {
		reason = EXIT_EXACT;
		goto leave;
	}
	if (!op->a) {
		op += 2;
		GO();
	}
system:
	if (op->c) {
		gba->biosPrefetchNext = op[1].data[2];
	}
	goto dispatch;
DO_STEP:
	if (op->b) {
		gba->prefetcher.head = op->imm + op->b;
	}
	SPILL();
	key = jitHelperStepOne(gba, op->imm);
	FILL();
	if (key == ~0u) {
		reason = EXIT_EXACT;
		goto leave;
	}
	goto dispatch;

	// Branches. a: the register the address is in; b: whether the buffer reads next at imm; d: the
	// cycles to count first.
#define GOING() do { cyc += op->d; if (op->b) { gba->prefetcher.head = op->imm; } } while (0)
DO_BX: {
	uint32_t const to = r[op->a];
	GOING();
	if (to & 1) {
		cpu->cpsr |= PSR_T;
		key = to;
		goto thumb;
	}
	cpu->cpsr &= ~(uint32_t) PSR_T;
	key = to;
	goto arm;
}
DO_GO_ARM:
	key = r[op->a];
	GOING();
arm: {
	key &= ~1u;
	BASE_OUT();
	int32_t const cost = refill(gba, key, false, cyc);
	BASE_IN();
	if (RARE(cost < 0)) {
		goto reload;
	}
	cyc += cost;
	goto dispatch;
}
DO_GO_THUMB:
	key = r[op->a];
	GOING();
thumb: {
	key |= 1;
	BASE_OUT();
	int32_t const cost = refill(gba, key & ~1u, true, cyc);
	BASE_IN();
	if (RARE(cost < 0)) {
		goto reload;
	}
	cyc += cost;
	goto dispatch;
}
reload:
	SPILL();
	jitHelperReload(gba, key);
	FILL();
	// Looks up the block for key: its address, with bit 0 set in Thumb.
dispatch: {
	const struct LookupEntry* const entry = (const struct LookupEntry*) gba->lookup + lookupHash(key);
	if (RARE(entry->key != key)) {
		goto DO_MISS;
	}
	op = entry->entry;
	GO();
}
	// A direct branch the exact CPU refills after: imm is the target, a whether it's Thumb.
DO_RELOAD:
	key = (op->imm & ~1u) | op->a;
	SPILL();
	jitHelperReload(gba, op->imm);
	FILL();
	goto dispatch;
	// A direct branch that isn't linked yet; its struct Link is in the slot.
DO_LINK: {
	struct Link* const link = op[1].pointer;
	gba->exitPc = link->targetKey;
	gba->exitLink = link;
	reason = EXIT_LINK;
	goto leave;
}

	// A word the game keeps rewriting: goes to the operations for the form it holds.
DO_FORM_WORD: {
	WORD(word);
	m = word;
	NEXT();
}
DO_FORM:
	if (!((m ^ op->imm) & op[1].data[0])) {
		op = RELATIVE(op, op[1].data[1]);
		GO();
	}
	op += 2;
	GO();

DO_IDLE:
	BASE_OUT();
	cyc += idleSkip(gba, op, cyc);
	BASE_IN();
	op += 1 + op->a;
	GO();

	// A careful copy's check found that an event falls inside its instruction. rel: the instruction
	// itself. The slots hold its most cycles, its address, how far on the next one's entry is (or 0)
	// and the block.
DO_CAREFUL: {
	uint32_t const pc = op[1].data[1];
	int const width = cpu->cpsr & PSR_T ? 2 : 4;
	const struct Block* const block = op[2].pointer;
	if (op->b) {
		gba->prefetcher.head = pc + 2 * (uint32_t) width;
	}
	SPILL();
	if (!op->c) {
		int const what = jitHelperCareful(gba, (int32_t) op[1].data[0], op->a, block);
		FILL();
		if (what == CAREFUL_RUN) {
			op = RELATIVE(op, op->rel);
			GO();
		}
		if (what == CAREFUL_LEAVE) {
			// Between instructions, for the run loop
			gba->exitPc = pc;
			reason = EXIT_LOOKUP;
			goto leave;
		}
		SPILL();
	}
	key = jitHelperStepOne(gba, pc);
	FILL();
	if (key == ~0u) {
		reason = EXIT_EXACT;
		goto leave;
	}
	// The exact CPU ran the instruction an event falls in; compiled code goes on after it, here if
	// the copy is still there.
	if (op[1].data[2] && key == blockKey(pc + (uint32_t) width, width == 2) && block->valid) {
		op = RELATIVE(op, op[1].data[2]);
		GO();
	}
	goto dispatch;
}
DO_DEFER:
	if (RARE(gba->jitDeferred)) {
		op = RELATIVE(op, op->rel);
		GO();
	}
	NEXT();
	// The events inside the instruction just done. imm is the next one's address; the slot has the
	// block, and the one after it how far on the next entry is.
DO_DEFERRED: {
	if (op->b) {
		gba->prefetcher.head = op->imm + op->b;
	}
	SPILL();
	int const stops = jitHelperDeferred(gba, op[1].pointer);
	FILL();
	if (!stops) {
		op = RELATIVE(op, op[2].data[0]);
		GO();
	}
	gba->exitPc = op->imm;
	reason = EXIT_LOOKUP;
	goto leave;
}

leave:
	SPILL();
	return reason;
}
