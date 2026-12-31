/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
#include "../jit-internal.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "../../video/render.h"

// The block interpreter: the recompiler with blocks compiled to rows of 16-byte operations that one C
// function runs (run.h), for hosts that let nobody make code to run. Everything outside the backend
// is the recompiler's: finding and linking blocks, dropping changed ones, idle loops and the exact
// CPU around events. The operations do just what the other backends' code does, so the timing and
// results are the same.

#ifndef OFF
#define OFF(field) ((int32_t) offsetof(struct GBA, field))
#endif

#include "run.h"

// Where opsRun has the code for each kind of operation; the same for every console.
static const void* const* opsTable;

// Compiling.

// A check's way out: for a careful copy, what surrounds its instruction.
struct Stub {
	union Op* check;
	int pending;
	int index;
	int cost;
	uint8_t* resume;
	bool deferrable;
};

struct Compiler {
	struct Jit* jit;
	struct GBA* gba;
	struct Block* block;
	uint8_t* p;
	uint8_t* end;
	// The operation just emitted; its form that makes the check after it too, or 0, and whether that
	// restarts the prefetch buffer
	union Op* last;
	int lastKind;
	// A condition that a jump right after it can take in; the test joined with it, and which (testBefore)
	union Op* skip;
	union Op* tested;
	int skipTest;
	int checkKind;
	bool checkRestarts;
	// Written instead of memory past the end; the block is then compiled again elsewhere.
	union Op spare;
	struct Inst* insts;
	int count;
	const uint32_t* nextOps;
	bool thumb;
	int width;
	int region;
	// As in the other backends (jit-compile.h)
	int S;
	int N;
	int P;
	bool prefetch;
	int D;
	int full;
	int Ncyc;
	bool careful;
	uint32_t idleExit;
	struct {
		uint8_t base;
		int32_t offset;
	} idleLoads[4];
	int idleLoadCount;
	uint32_t slowCount;
	uint8_t liveAfter[MAX_BLOCK_INSTS];
	bool checkpoint[MAX_BLOCK_INSTS + 1];
	int cur;
	int pending;
	int pendB;
	int pendC;
	int pendD;
	struct Stub stubs[MAX_BLOCK_INSTS + 2];
	int stubCount;
	struct {
		union Op* op;
		int index;
	} deferred[MAX_BLOCK_INSTS];
	int deferredCount;
	struct Link links[3 * MAX_BLOCK_INSTS + 16];
	int linkCount;
};

static void backendIdleHead(struct Block*, bool on);

#include "../jit-compile.h"
#include "../jit-layout.h"

// The next 16 bytes of the block, zeroed.
static union Op* slot(struct Compiler* c) {
	union Op* const op = c->p + sizeof(union Op) <= c->end ? (union Op*) (void*) c->p : &c->spare;
	memset(op, 0, sizeof(*op));
	c->p += sizeof(*op);
	return op;
}

static union Op* emit(struct Compiler* c, int kind) {
	union Op* const op = slot(c);
	op->run = opsTable[kind];
	bool const access = kind >= OP_LOAD32_I && kind <= OP_STORE8_AP;
	c->last = op;
	c->lastKind = kind;
	c->checkKind = access || (kind >= OP_MUL && kind <= OP_MLA_S) ? kind + 1 : 0;
	c->checkRestarts = access && (kind - OP_LOAD32_I) % (OP_LOAD16_I - OP_LOAD32_I) >= ADDRESS_ROM_CODE;
	return op;
}

// How far on from op a place is.
static int32_t distance(const union Op* op, const uint8_t* to) {
	return (int32_t) ((intptr_t) to - (intptr_t) op);
}

static union Op* emitImm(struct Compiler* c, int kind, int a, uint32_t imm) {
	union Op* const op = emit(c, kind);
	op->a = (uint8_t) a;
	op->imm = imm;
	return op;
}

_Static_assert(OFF(prefetcher.head) < 0x10000 && OFF(biosPrefetchNext) < 0x10000 && OFF(biosPrefetch) < 0x10000 && OFF(activeRegion) < 0x10000 &&
               OFF(fetchRegion) < 0x10000 && OFF(idleMark) < 0x10000, "OP_FIELD has 16 bits for the field");
static void storeField(struct Compiler* c, int32_t offset, uint32_t value) {
	union Op* const op = emit(c, OP_FIELD);
	op->field = (uint16_t) offset;
	op->imm = value;
}

static int16_t term(int value) {
	return value == NONE ? NO_TERM : (int16_t) value;
}

static bool isByte(int value) {
	return value == (int8_t) value;
}

// Whether the cycles outstanding have all four terms, or only those that set the buffer's base from the
// time.
static bool pendingAll(const struct Compiler* c) {
	return c->pendB != NONE && c->pendC != NONE && c->pendD != NONE;
}

static bool pendingSet(const struct Compiler* c) {
	return c->pendB == NONE && c->pendC != NONE && c->pendD == NONE;
}

// Whether the last operation, just before this place, is of a kind.
static bool follows(const struct Compiler* c, int kind) {
	return c->last && c->lastKind == kind && (const uint8_t*) (c->last + 1) == c->p;
}

// Puts the cycles outstanding in an operation's bytes a to d, if they are all there and fit.
static bool pendingBytes(struct Compiler* c, union Op* op) {
	if (!pendingAll(c) || !isByte(c->pending) || !isByte(c->pendB) || !isByte(c->pendC) || !isByte(c->pendD)) {
		return false;
	}
	op->a = (uint8_t) c->pending;
	op->b = (uint8_t) c->pendB;
	op->c = (uint8_t) c->pendC;
	op->d = (uint8_t) c->pendD;
	resetPending(c);
	return true;
}

// Counts the cycles outstanding.
static void flushPending(struct Compiler* c) {
	if (pendingSet(c) && follows(c, OP_STOP)) {
		c->last->run = opsTable[OP_STOP_SET];
		c->last->low = (int16_t) c->pending;
		c->last->high = (int16_t) c->pendC;
		c->lastKind = OP_STOP_SET;
	} else if (!pendingScalar(c)) {
		union Op* const op = emit(c, pendingAll(c) ? OP_PEND_ALL : pendingSet(c) ? OP_PEND_SET : OP_PEND);
		op->terms[0] = (int16_t) c->pending;
		op->terms[1] = term(c->pendB);
		op->terms[2] = term(c->pendC);
		op->terms[3] = term(c->pendD);
	} else if (c->pending) {
		emit(c, OP_WAIT)->rel = c->pending;
	}
	resetPending(c);
}

// The cycles outstanding, for an operation that counts them itself.
static uint8_t takePending(struct Compiler* c) {
	if (!pendingScalar(c) || c->pending < 0 || c->pending > 255) {
		flushPending(c);
		return 0;
	}
	uint8_t const cycles = (uint8_t) c->pending;
	c->pending = 0;
	return cycles;
}

enum {
#define TEST(T, F, unused) TEST_##T##_##F,
	TESTS(TEST, 0)
#undef TEST
	TEST_KINDS
};

// A test's form that skips on a condition; PEND_SKIP, BRANCH and its check follow it.
static int testKind(int test, int condition) {
	return OP_CMP_S_SKIP_EQ + condition * (OP_CMP_S_SKIP_NE - OP_CMP_S_SKIP_EQ) + test * (OP_CMP_RS_SKIP_EQ - OP_CMP_S_SKIP_EQ);
}

// The test just before this place that a condition's operation can join, 1 up, or 0.
static int testBefore(const struct Compiler* c) {
	static const uint16_t kinds[TEST_KINDS] = {
#define TEST(T, F, unused) OP_##T##_##F,
		TESTS(TEST, 0)
#undef TEST
	};
	for (int i = 0; i < TEST_KINDS; ++i) {
		if (follows(c, kinds[i])) {
			return i + 1;
		}
	}
	return 0;
}

// A jump to the block at a guest address: at first to what leaves for the run loop to link it.
// The jump is one operation with what's just before it where it can be: the cycles outstanding, the
// buffer stopped, or a condition.
static struct Link* linkTo(struct Compiler* c, uint32_t key) {
	struct Link* const link = &c->links[c->linkCount++];
	memset(link, 0, sizeof(*link));
	link->targetKey = key;
	link->from = c->block;
	if (follows(c, OP_STOP) && pendingSet(c) && isByte(c->pending) && isByte(c->pendC)) {
		c->last->run = opsTable[OP_STOP_JUMP];
		c->last->a = (uint8_t) c->pending;
		c->last->d = (uint8_t) c->pendC;
		c->lastKind = OP_STOP_JUMP;
		link->site = (uint8_t*) c->last;
		resetPending(c);
		return link;
	}
	union Op bytes;
	if (pendingBytes(c, &bytes)) {
		link->site = c->p;
		memcpy(&emit(c, OP_PEND_JUMP)->a, &bytes.a, 4);
		return link;
	}
	uint8_t const cycles = takePending(c);
	if (c->skip && c->last == c->skip && follows(c, c->lastKind)) {
		// (a jump's b: 0, or 1 and its condition)
		int const condition = (c->lastKind - OP_SKIP_EQ) / (OP_SKIP_NE - OP_SKIP_EQ);
		c->lastKind = OP_BRANCH_EQ + condition * (OP_BRANCH_NE - OP_BRANCH_EQ);
		c->skip->run = opsTable[c->lastKind];
		c->skip->b = (uint8_t) (1 + condition);
		c->skip->a = (uint8_t) c->skipTest;
		if (c->skipTest) {
			c->tested->run = opsTable[testKind(c->skipTest - 1, condition) + 2];
		}
		c->skip->c = cycles;
		link->site = (uint8_t*) c->skip;
		c->skip = NULL;
		return link;
	}
	link->site = c->p;
	emit(c, OP_JUMP)->d = cycles;
	return link;
}

static void linkPast(struct Compiler* c, const struct Inst* in) {
	linkTo(c, blockKey(in->address + c->width, c->thumb));
}

static void setBiosPrefetchNext(struct Compiler* c) {
	if (c->region == REGION_BIOS) {
		storeField(c, OFF(biosPrefetchNext), opcodeAt(c, c->cur + 2));
	}
}

static void idleMark(struct Compiler* c, uint32_t to) {
	if (c->idleExit && c->cur == c->count - 1 && to == c->idleExit) {
		storeField(c, OFF(idleMark), blockKey(c->insts[0].address, c->thumb));
	}
}

// After something that may have stopped the prefetch buffer.
static void missed(struct Compiler* c) {
	if (c->prefetch) {
		flushPending(c);
		emit(c, OP_MISSED)->miss = (int8_t) (c->Ncyc - c->D);
	}
}

static void stopBuffer(struct Compiler* c) {
	flushPending(c);
	union Op* const op = emit(c, OP_STOP);
	op->b = (uint8_t) c->D;
	op->c = !c->thumb;
}

static void directBranch(struct Compiler* c, const struct Inst* in, uint32_t target) {
	idleMark(c, target);
	int const region = target >> 24;
	uint32_t const head = in->address + 3 * c->width;
	if (!inlineRefill(c, target)) {
		setBiosPrefetchNext(c);
		if (c->prefetch) {
			storeField(c, OFF(prefetcher.head), head);
		}
		flushPending(c);
		emitImm(c, OP_RELOAD, c->thumb, target);
		return;
	}
	if (c->prefetch && inCartridge(region)) {
		// Through the buffer: from it if the target is where it reads next; otherwise it is stopped
		// and restarted there.
		if ((target & ~1u) == head) {
			pendFetch(c);
			pendFetch(c);
		} else {
			stopBuffer(c);
			pendAdd(c, c->Ncyc);
			pendSetBase(c, 0);
			pendFetch(c);
		}
	} else {
		// When leaving the cartridge, the buffer keeps reading on by itself.
		if (c->prefetch) {
			storeField(c, OFF(prefetcher.head), head);
		}
		pendAdd(c, directBranchCost(c, target));
	}
	if (region != c->region) {
		if (c->region == REGION_BIOS) {
			storeField(c, OFF(biosPrefetch), opcodeAt(c, c->cur + 2));
		}
		storeField(c, OFF(activeRegion), region);
		storeField(c, OFF(fetchRegion), region);
	}
	linkTo(c, blockKey(target & ~1u, c->thumb));
}

// A jump to the address in a register.
static void indirect(struct Compiler* c, const struct Inst* in, int kind, int reg) {
	setBiosPrefetchNext(c);
	uint8_t const cycles = takePending(c);
	union Op* const op = emitImm(c, kind, reg, in->address + 3 * c->width);
	op->b = c->prefetch;
	op->d = cycles;
}

static void indirectSame(struct Compiler* c, const struct Inst* in, int reg) {
	indirect(c, in, c->thumb ? OP_GO_THUMB : OP_GO_ARM, reg);
}

// A register to read: for r15, which the CPU state doesn't keep while blocks run, its value is put
// there first.
static int source(struct Compiler* c, const struct Inst* in, int r) {
	if (r == 15) {
		emitImm(c, OP_SET, 15, pcRead(c, in));
	}
	return r;
}

// Where in struct GBA a RAM instruction's word is.
static uint32_t wordOffset(const struct Compiler* c, uint32_t address) {
	return c->region == REGION_IWRAM ? OFF(iwram) + (address & (SIZE_IWRAM - 1)) : OFF(ewram) + (address & (SIZE_EWRAM - 1));
}

// What an instruction's second operand turned out to be: a constant, a register, or m.
struct Second {
	int form;
	uint32_t imm;
	int reg;
};

static struct Second constant(struct Compiler* c, uint32_t value, int carry, bool wantCarry) {
	if (wantCarry && (carry == CARRY_0 || carry == CARRY_1)) {
		emitImm(c, OP_CARRY, 0, carry == CARRY_1);
	}
	return (struct Second) { .form = FORM_IMM, .imm = value };
}

static struct Second shifter(struct Compiler* c, const struct Inst* in, bool wantCarry) {
	const struct Operand* const o = &in->op2;
	if (o->isImm && in->patchable) {
		emitImm(c, wantCarry ? OP_PATCH_IMM_C : OP_PATCH_IMM, wantCarry, wordOffset(c, in->address));
		return (struct Second) { .form = FORM_SHIFTED };
	}
	if (o->isImm) {
		return constant(c, o->imm, o->immRotated ? (o->imm >> 31 ? CARRY_1 : CARRY_0) : CARRY_SAME, wantCarry);
	}
	if (o->byReg) {
		if (o->rm == 15) {
			emitImm(c, OP_M_SET, 0, pcRead(c, in) + 4);
		} else {
			emit(c, OP_M_REG)->a = o->rm;
		}
		int const by = source(c, in, o->rs);
		union Op* const op = emit(c, wantCarry ? OP_BY_REG_C : OP_BY_REG);
		op->a = wantCarry;
		op->b = (uint8_t) by;
		op->c = o->type;
		return (struct Second) { .form = FORM_SHIFTED };
	}
	if (in->patchable) {
		int const rm = source(c, in, o->rm);
		union Op* const op = emitImm(c, wantCarry ? OP_PATCH_LSL_C : OP_PATCH_LSL, wantCarry, wordOffset(c, in->address));
		op->b = (uint8_t) rm;
		return (struct Second) { .form = FORM_SHIFTED };
	}
	int const amount = o->amount;
	if (o->type == SHIFT_LSL && !amount) {
		return o->rm == 15 ? constant(c, pcRead(c, in), CARRY_SAME, false) : (struct Second) { .form = FORM_REG, .reg = o->rm };
	}
	int const rm = source(c, in, o->rm);
	static const uint16_t kinds[4][2] = { { OP_LSL, OP_LSL_C }, { OP_LSR, OP_LSR_C }, { OP_ASR, OP_ASR_C }, { OP_ROR, OP_ROR_C } };
	int const kind = o->type == SHIFT_ROR && !amount ? (wantCarry ? OP_RRX_C : OP_RRX) : kinds[o->type][wantCarry];
	union Op* const op = emit(c, kind);
	op->b = (uint8_t) rm;
	op->c = (uint8_t) (amount ? amount : 32);
	return (struct Second) { .form = FORM_SHIFTED };
}

static void emitAlu(struct Compiler* c, const struct Inst* in) {
	int const op = in->op;
	const struct Operand* const o = &in->op2;
	uint8_t const live = c->liveAfter[c->cur];
	bool const writesPc = aluWritesPc(in);
	// Flags nothing reads before they are written again are left alone.
	bool const flags = in->setFlags && (aluWrites(in) & live);
	bool const wantCarry = flags && isLogical(op) && (live & F_C);
	bool const moves = op == ALU_MOV || op == ALU_MVN;
	bool const plainShift = !o->isImm && !o->byReg && !in->patchable && o->rm != 15;
	if (isTest(op) && !flags) {
		// Nothing it does is seen
	} else if (op == ALU_MOV && plainShift && o->type != SHIFT_ROR && (o->type != SHIFT_LSL || o->amount)) {
		static const uint16_t kinds[3][2] = { { OP_MOV_LSL, OP_MOV_LSL_S }, { OP_MOV_LSR, OP_MOV_LSR_S }, { OP_MOV_ASR, OP_MOV_ASR_S } };
		union Op* const to = emit(c, kinds[o->type][flags]);
		to->a = in->rd;
		to->b = o->rm;
		to->c = o->amount ? o->amount : 32;
	} else if (op == ALU_ADD && plainShift && !flags && o->type == SHIFT_LSL && o->amount && in->rn != 15) {
		union Op* const to = emit(c, OP_ADD_LSL);
		to->a = in->rd;
		to->b = in->rn;
		to->c = o->rm;
		to->d = o->amount;
	} else {
		struct Second const second = shifter(c, in, wantCarry);
		uint32_t const pc = pcRead(c, in) + (o->byReg ? 4 : 0);
		if (second.form == FORM_IMM && !flags && (moves || (in->rn == 15 && (op == ALU_ADD || op == ALU_SUB)))) {
			uint32_t const y = second.imm;
			emitImm(c, OP_SET, in->rd, op == ALU_MOV ? y : op == ALU_MVN ? ~y : op == ALU_ADD ? pc + y : pc - y);
		} else {
			if (!moves && in->rn == 15) {
				emitImm(c, OP_SET, 15, pc);
			}
			union Op* const to = emit(c, OP_AND + op * (OP_EOR - OP_AND) + second.form + flags);
			to->a = in->rd;
			to->b = moves ? 0 : in->rn;
			if (second.form == FORM_IMM) {
				to->imm = second.imm;
			} else {
				to->c = (uint8_t) second.reg;
			}
		}
	}
	pendAdd(c, aluExtra(c, in));
	if (writesPc) {
		// The register shift's internal cycle comes before the refill, not a nonsequential fetch.
		if (!o->isImm && o->byReg) {
			pendAdd(c, -nonseq(c));
		}
		indirectSame(c, in, 15);
	}
}

static void multiplyWait(struct Compiler* c, int reg, bool sign, int extra) {
	// After the fetch, which the prefetch buffer can make wait.
	uint8_t const cycles = takePending(c);
	union Op* const op = emit(c, OP_MULTIPLY_WAIT);
	op->a = (uint8_t) reg;
	op->b = sign;
	op->c = (uint8_t) extra;
	op->cyc = cycles;
}

// The carry a multiply leaves; 0xFF for no accumulator.
static void multiplyCarry(struct Compiler* c, int multiplicand, int multiplier, int low, int high, uint32_t kind) {
	union Op* const op = emitImm(c, OP_MULTIPLY_CARRY, multiplicand, kind);
	op->b = (uint8_t) multiplier;
	op->c = (uint8_t) low;
	op->d = (uint8_t) high;
}

static void emitMul(struct Compiler* c, const struct Inst* in) {
	pendAdd(c, nonseq(c));
	if (in->rd == 15 || (in->accumulate && in->rn == 15)) {
		return;
	}
	// Thumb's MUL multiplies by the destination's old value; ARM's by Rs.
	int const multiplier = c->thumb ? in->rd : in->rs;
	int const multiplicand = c->thumb ? in->rs : in->rm;
	if (in->rm == 15 || in->rs == 15) {
		source(c, in, 15);
	}
	uint8_t const cycles = takePending(c);
	uint8_t const live = in->setFlags ? c->liveAfter[c->cur] : 0;
	if (live & F_C) {
		multiplyCarry(c, multiplicand, multiplier, in->accumulate ? in->rn : 0xFF, 0xFF, 0);
	}
	bool const flags = live & (F_N | F_Z);
	union Op* const op = emit(c, in->accumulate ? (flags ? OP_MLA_S : OP_MLA) : (flags ? OP_MUL_S : OP_MUL));
	op->a = in->rd;
	op->b = in->rm;
	op->c = in->rs;
	op->d = in->rn;
	op->offset = (int16_t) multiplier;
	op->cyc = cycles;
}

static void emitMulLong(struct Compiler* c, const struct Inst* in) {
	pendAdd(c, nonseq(c));
	if (in->rd == 15 || in->rdHi == 15) {
		return;
	}
	if (in->rm == 15 || in->rs == 15) {
		source(c, in, 15);
	}
	multiplyWait(c, in->rs, in->signedMul, in->accumulate ? 2 : 1);
	uint8_t const live = in->setFlags ? c->liveAfter[c->cur] : 0;
	if (live & F_C) {
		multiplyCarry(c, in->rm, in->rs, in->accumulate ? in->rd : 0xFF, in->accumulate ? in->rdHi : 0xFF, in->signedMul ? 2 : 1);
	}
	union Op* const op = emit(c, OP_MULL);
	op->a = in->rd;
	op->b = in->rm;
	op->c = in->rs;
	op->d = in->rdHi;
	op->imm = (in->signedMul ? MULL_SIGNED : 0) | (in->accumulate ? MULL_ADDS : 0) | (live & (F_N | F_Z) ? MULL_FLAGS : 0);
}

// Notes which instruction the operation just emitted is in, for reads of nothing.
static void recordSite(struct Compiler* c, const struct Inst* in) {
	jitRecordSite(c->block, (uint32_t) (c->p - c->block->entry), in->address, opcodeAt(c, c->cur + 1), opcodeAt(c, c->cur + 2));
}

static union Op* emitAccess(struct Compiler* c, const struct Inst* in, int form, uint8_t cycles) {
	union Op* const op = emit(c, OP_LOAD32_I + memKind(in) * (OP_LOAD16_I - OP_LOAD32_I) + form + (c->prefetch ? ADDRESS_ROM_CODE : 0));
	op->a = in->rd;
	op->cyc = cycles;
	op->miss = c->prefetch ? (int8_t) (c->Ncyc - c->D) : 0;
	recordSite(c, in);
	return op;
}

static void emitMem(struct Compiler* c, const struct Inst* in) {
	uint32_t literal;
	int wait;
	if (jitRomLiteral(c->gba, in, &literal, &wait)) {
		if (!c->prefetch) {
			emitImm(c, OP_SET, in->rd, literal);
			pendAdd(c, nonseq(c) + wait);
			return;
		}
		flushPending(c);
		union Op* const op = emitImm(c, OP_LITERAL, in->rd, literal);
		op->b = (uint8_t) c->D;
		op->c = !c->thumb;
		// The next instruction restarts the buffer; within a block nothing looks before that.
		if (c->careful || c->cur + 1 >= c->count) {
			emit(c, OP_CLEAR);
		}
		pendAdd(c, wait);
		pendSetBase(c, c->Ncyc - c->D);
		return;
	}
	const struct Operand* const o = &in->op2;
	bool const toPc = in->load && in->rd == 15;
	bool const back = in->writeback && in->rn != 15;
	bool const plain = in->pre && !back && in->rn != 15 && in->rd != 15 && !in->patchable;
	int32_t const offset = in->up ? (int32_t) o->imm : -(int32_t) o->imm;
	// The fetch comes first, so an I/O access sees the time it happens at.
	if (plain && o->isImm && offset == (int16_t) offset) {
		uint8_t const cycles = takePending(c);
		union Op* const op = emitAccess(c, in, 0, cycles);
		op->b = in->rn;
		op->offset = (int16_t) offset;
	} else if (plain && !o->isImm && !o->byReg && in->up && o->type == SHIFT_LSL && o->rm != 15) {
		uint8_t const cycles = takePending(c);
		union Op* const op = emitAccess(c, in, ADDRESS_REG, cycles);
		op->b = in->rn;
		op->c = o->rm;
		op->d = o->amount;
	} else {
		struct Second second = { .form = FORM_IMM, .imm = o->imm };
		bool subtract = !in->up;
		if (!o->isImm) {
			second = shifter(c, in, false);
			if (second.form == FORM_REG) {
				emit(c, OP_M_REG)->a = (uint8_t) second.reg;
				second.form = FORM_SHIFTED;
			}
		} else if (in->patchable) {
			// The game rewrites this offset and its direction.
			emitImm(c, OP_PATCH_OFFSET, 0, wordOffset(c, in->address & ~3u));
			second.form = FORM_SHIFTED;
			subtract = false;
		}
		if (!in->pre && !back) {
			second = (struct Second) { .form = FORM_IMM };
		}
		if (in->rn == 15) {
			emitImm(c, OP_SET, 15, c->thumb ? (in->address + 4) & ~3u : in->address + 8);
		}
		union Op* const op = emit(c, second.form == FORM_IMM ? OP_ADDRESS_I : OP_ADDRESS_M);
		op->a = in->rd;
		op->b = in->rn;
		op->d = !back ? 0 : in->pre ? 1 : 2;
		if (second.form == FORM_IMM) {
			op->imm = subtract ? -second.imm : second.imm;
		} else {
			op->c = subtract;
		}
		if (!in->load && in->rd == 15) {
			emitImm(c, OP_VALUE, 0, in->address + 12);
		}
		if (toPc) {
			flushPending(c);
			union Op* const load = emit(c, OP_LOAD_PC);
			load->a = (uint8_t) memKind(in);
			load->b = c->prefetch;
			recordSite(c, in);
			indirectSame(c, in, 15);
			return;
		}
		uint8_t const cycles = takePending(c);
		emitAccess(c, in, ADDRESS_READY, cycles);
	}
	pendAdd(c, nonseq(c));
}

// The exact CPU runs the instruction, its fetch counted.
static void emitHelper(struct Compiler* c, const struct Inst* in, int kind, bool writesPc) {
	flushPending(c);
	union Op* const op = emitImm(c, kind, writesPc, in->opcode);
	op->b = c->prefetch;
	op->c = c->region == REGION_BIOS;
	union Op* const more = slot(c);
	more->data[0] = in->address | c->thumb;
	more->data[1] = opcodeAt(c, c->cur + 1);
	more->data[2] = opcodeAt(c, c->cur + 2);
	more->data[3] = in->address + 3 * c->width;
}

static void emitBlockTransfer(struct Compiler* c, const struct Inst* in) {
	uint8_t const cycles = takePending(c);
	bool const toPc = loadsPc(in);
	union Op* fast = NULL;
	union Op* done = NULL;
	if (!in->userBank && in->list && in->rn != 15 && (in->load || !(in->list & 0x8000)) && !storesMovedBase(in)) {
		fast = emitImm(c, OP_TRANSFER, in->rn, in->list);
		fast->b = (in->load ? TRANSFER_LOAD : 0) | (in->writeback ? TRANSFER_BACK : 0) | (toPc ? TRANSFER_TO_PC : 0);
		fast->c = (uint8_t) (transferWriteback(in) / 4);
		fast->d = (uint8_t) (transferStart(in) / 4);
		fast->cyc = cycles;
		done = slot(c);
		done->data[1] = (uint32_t) __builtin_popcount(in->list);
	} else {
		c->pending = cycles;
	}
	emitHelper(c, in, toPc ? OP_EXECUTE_GO : OP_EXECUTE, toPc);
	if (!toPc) {
		missed(c);
	}
	if (fast) {
		done->data[0] = (uint32_t) distance(fast, c->p);
		c->last = fast;
		c->lastKind = OP_TRANSFER;
		c->checkKind = OP_TRANSFER_CHECK;
	}
	if (toPc) {
		if (fast) {
			indirectSame(c, in, 15);
		}
		return;
	}
	pendAdd(c, nonseq(c));
	if (isTerminator(in)) {
		linkPast(c, in);
	}
}

static void emitSystem(struct Compiler* c, const struct Inst* in) {
	bool const writesPc = in->kind != I_MSR && !(in->kind == I_ALU && isTest(in->op));
	union Op* fast = NULL;
	union Op* done = NULL;
	if (in->kind == I_MSR && (in->op2.isImm || in->op2.rm != 15)) {
		if (in->op2.isImm) {
			emitImm(c, OP_M_SET, 0, in->op2.imm);
		} else {
			emit(c, OP_M_REG)->a = in->op2.rm;
		}
		flushPending(c);
		fast = emitImm(c, OP_MSR, 0, in->fieldMask | (in->spsr ? 0x100 : 0));
		done = slot(c);
	}
	emitHelper(c, in, OP_SYSTEM, writesPc);
	if (!writesPc) {
		if (fast) {
			done->data[0] = (uint32_t) distance(fast, c->p);
		}
		linkPast(c, in);
	}
}

static void emitBody(struct Compiler* c, const struct Inst* in, int index) {
	if (jitStepOnly(in)) {
		flushPending(c);
		emitImm(c, OP_STEP, 0, in->address)->b = c->prefetch ? (uint8_t) (2 * c->width) : 0;
		return;
	}
	if (jitSystem(in)) {
		emitSystem(c, in);
		return;
	}
	switch (in->kind) {
	case I_ALU:
		emitAlu(c, in);
		break;
	case I_MUL:
		emitMul(c, in);
		break;
	case I_MULL:
		emitMulLong(c, in);
		break;
	case I_MEM:
		emitMem(c, in);
		break;
	case I_BLOCK:
		emitBlockTransfer(c, in);
		break;
	case I_SWP:
		emitHelper(c, in, OP_EXECUTE, false);
		pendAdd(c, nonseq(c));
		missed(c);
		break;
	case I_MRS: {
		union Op* const op = emit(c, OP_MRS);
		op->a = in->rd;
		op->b = in->spsr;
		break;
	}
	case I_BL1:
		emitImm(c, OP_SET, 14, in->target);
		break;
	case I_B:
		if (in->link) {
			emitImm(c, OP_SET, 14, in->address + 4);
		}
		directBranch(c, in, in->target);
		break;
	case I_BL2:
		if (index > 0 && c->insts[index - 1].kind == I_BL1) {
			emitImm(c, OP_SET, 14, (in->address + 2) | 1);
			directBranch(c, in, c->insts[index - 1].target + in->target);
			break;
		}
		emitImm(c, OP_ADD, 15, in->target)->b = 14;
		emitImm(c, OP_SET, 14, (in->address + 2) | 1);
		indirect(c, in, OP_GO_THUMB, 15);
		break;
	case I_BX:
		indirect(c, in, OP_BX, source(c, in, in->rm));
		break;
	default:
		break;
	}
}

// An instruction with its condition. Its fetch comes first, whether it runs or not; for one left to
// the exact CPU, that makes the fetch.
static void emitOne(struct Compiler* c, const struct Inst* in, int index) {
	bool const step = jitStepOnly(in);
	if (!step) {
		pendFetch(c);
	}
	if (in->cond == COND_AL) {
		emitBody(c, in, index);
		return;
	}
	if (in->cond == 0xF) {
		if (isTerminator(in)) {
			linkPast(c, in);
		}
		return;
	}
	int const condition = OP_SKIP_EQ + in->cond * (OP_SKIP_NE - OP_SKIP_EQ);
	union Op bytes;
	union Op* skip;
	c->skip = NULL;
	if (pendingBytes(c, &bytes)) {
		int const test = testBefore(c);
		union Op* const tested = c->last;
		skip = emit(c, condition + OP_PEND_SKIP_EQ - OP_SKIP_EQ);
		if (test) {
			tested->run = opsTable[testKind(test - 1, in->cond) + 1];
		}
		memcpy(&skip->a, &bytes.a, 4);
	} else {
		// (which can emit an operation)
		uint8_t const cycles = takePending(c);
		int const test = testBefore(c);
		c->tested = test ? c->last : NULL;
		c->skipTest = test;
		skip = emit(c, condition);
		skip->d = cycles;
		if (test) {
			c->tested->run = opsTable[testKind(test - 1, in->cond)];
		}
		c->skip = isTerminator(in) && !step ? skip : NULL;
	}
	bool const joinable = c->skip;
	emitBody(c, in, index);
	bool const joined = joinable && !c->skip;
	c->skip = NULL;
	if (isTerminator(in) || step) {
		// When skipped, it costs its fetch and the block continues past it.
		if (!joined) {
			skip->rel = distance(skip, c->p);
		}
		resetPending(c);
		if (step) {
			pendFetch(c);
		}
		idleMark(c, in->address + c->width);
		linkPast(c, in);
		return;
	}
	flushPending(c);
	skip->rel = distance(skip, c->p);
}

// A word the game keeps rewriting: runs the form it holds now, or leaves to compile a new one.
static void emitPoly(struct Compiler* c, const struct Inst* in, int index) {
	const struct Poly* const poly = in->poly;
	flushPending(c);
	emitImm(c, OP_FORM_WORD, 0, wordOffset(c, in->address));
	union Op* forms[MAX_FORMS];
	union Op* more[MAX_FORMS];
	for (int i = 0; i < poly->count; ++i) {
		forms[i] = emitImm(c, OP_FORM, 0, poly->forms[i].opcode);
		more[i] = slot(c);
		more[i]->data[0] = poly->masks[i];
	}
	linkTo(c, blockKey(in->address, false))->formMiss = true;
	union Op* joins[MAX_FORMS];
	int joinCount = 0;
	for (int i = 0; i < poly->count; ++i) {
		const struct Inst* const form = &poly->forms[i];
		more[i]->data[1] = (uint32_t) distance(forms[i], c->p);
		resetPending(c);
		emitOne(c, form, index);
		if (!isTerminator(form)) {
			uint8_t const cycles = takePending(c);
			joins[joinCount] = emit(c, OP_JUMP);
			joins[joinCount++]->d = cycles;
		}
	}
	for (int i = 0; i < joinCount; ++i) {
		joins[i]->rel = distance(joins[i], c->p);
	}
	resetPending(c);
}

// The check before an instruction, which covers most cycles.
static struct Stub* emitCheck(struct Compiler* c, int index, int most, bool restart) {
	if (!pendingScalar(c)) {
		flushPending(c);
	}
	if (c->checkKind == OP_TRANSFER_CHECK) {
		c->last->run = opsTable[restart ? OP_TRANSFER_CHECK_R : OP_TRANSFER_CHECK];
	} else if (c->checkKind && c->checkRestarts == restart) {
		c->last->run = opsTable[c->checkKind];
	}
	union Op* const op = emit(c, restart ? OP_CHECK_R : OP_CHECK);
	op->total = (uint16_t) (c->pending + most);
	struct Stub* const stub = &c->stubs[c->stubCount++];
	*stub = (struct Stub) { .check = op, .pending = c->pending, .index = index };
	return stub;
}

static void emitInst(struct Compiler* c, int index) {
	const struct Inst* const in = &c->insts[index];
	c->cur = index;
	bool const restart = c->prefetch && (c->careful || index == 0 || isDynamic(c, &c->insts[index - 1]));
	if (c->careful) {
		// Enters here between instructions, with nothing pending.
		c->block->entries[index] = c->p;
		int const cost = ownCost(c, index);
		struct Stub* const stub = emitCheck(c, index, cost, false);
		stub->cost = cost;
		stub->resume = c->p;
		stub->deferrable = deferrable(c, index);
		if (restart) {
			emit(c, OP_RESTART);
		}
	} else if (c->checkpoint[index]) {
		emitCheck(c, index, ahead(c, index), restart);
	}
	if (in->poly) {
		emitPoly(c, in, index);
	} else {
		emitOne(c, in, index);
	}
	if (c->careful) {
		flushPending(c);
		if (deferrable(c, index) && fallsThrough(c, index)) {
			c->deferred[c->deferredCount].op = emit(c, OP_DEFER);
			c->deferred[c->deferredCount++].index = index;
		}
	}
}

// What a check does when an event falls among the instructions it covers.
static void emitStub(struct Compiler* c, const struct Stub* stub) {
	struct Block* const block = c->block;
	uint32_t const pc = c->insts[0].address + stub->index * c->width;
	if (!block->careful) {
		if (stub->index == 0 && block->headSite) {
			// Where the check goes instead for an idle loop's head (DO_HEAD)
			emitImm(c, OP_HEAD, 0, pc)->b = c->prefetch ? (uint8_t) (2 * c->width) : 0;
		}
		stub->check->rel = distance(stub->check, c->p);
		// Continues in the careful copy from the same instruction, once there is one.
		resetPending(c);
		c->pending = stub->pending;
		struct Link* const link = linkTo(c, blockKey(pc, c->thumb));
		link->careful = true;
		link->index = stub->index;
		return;
	}
	stub->check->rel = distance(stub->check, c->p);
	union Op* const op = emit(c, OP_CAREFUL);
	op->a = stub->deferrable;
	op->b = c->prefetch;
	op->c = block->precharged;
	op->rel = distance(op, stub->resume);
	union Op* const more = slot(c);
	more->data[0] = (uint32_t) stub->cost;
	more->data[1] = pc;
	more->data[2] = stub->index + 1 < c->count ? (uint32_t) distance(op, block->entries[stub->index + 1]) : 0;
	slot(c)->pointer = block;
}

static bool compileInStretch(struct Jit* jit, struct Block* block, struct Inst* insts, int count, const uint32_t* nextOps) {
	struct GBA* const gba = jit->gba;
	struct Compiler c = {
		.jit = jit,
		.gba = gba,
		.block = block,
		.insts = insts,
		.count = count,
		.nextOps = nextOps,
		.thumb = block->thumb,
		.width = block->thumb ? 2 : 4,
		.region = block->pc >> 24,
		.careful = block->careful,
		.p = block->careful ? jit->coldNext : jit->codeNext,
		.end = block->careful ? jit->coldEnd : jit->hotEnd,
	};
	c.S = c.thumb ? gba->waitS16[c.region] : gba->waitS32[c.region];
	c.N = c.thumb ? gba->waitN16[c.region] : gba->waitN32[c.region];
	c.P = 1 + c.S;
	c.prefetch = inCartridge(c.region) && gba->prefetchEnabled;
	c.D = c.P;
	c.full = (c.thumb ? 8 : 4) * c.D;
	c.Ncyc = 1 + c.N;
	block->precharged = inCartridge(c.region) && !c.prefetch;
	resetPending(&c);
	analyze(&c);
	c.idleExit = idleExit(&c);

	block->entry = c.p;
	block->headSite = NULL;
	if (c.idleExit) {
		union Op* const op = emitImm(&c, OP_IDLE, c.idleLoadCount, blockKey(insts[0].address, c.thumb));
		op->b = c.prefetch;
		for (int i = 0; i < c.idleLoadCount; ++i) {
			union Op* const load = slot(&c);
			load->data[0] = c.idleLoads[i].base;
			load->data[1] = (uint32_t) c.idleLoads[i].offset;
		}
	}
	if (!c.careful && block->codeKind == CODE_ROM) {
		// The first instruction's check
		block->headSite = c.p;
	}
	for (int i = 0; i < count; ++i) {
		emitInst(&c, i);
	}
	// A rewritten word's other forms continue past the one it held when compiled.
	const struct Inst* const last = &insts[count - 1];
	if ((!isTerminator(last) && !jitStepOnly(last)) || last->poly) {
		linkPast(&c, last);
	}

	// Cold operations: checks' ways out and unlinked branches.
	uint8_t* const bodyEnd = c.p;
	if (c.p > c.end) {
		abandon(&c);
		return false;
	}
	if (!c.careful) {
		c.p = jit->coldNext;
		c.end = jit->coldEnd;
	}
	block->cold = c.careful ? block->entry : c.p;
	for (int i = 0; i < c.stubCount; ++i) {
		emitStub(&c, &c.stubs[i]);
	}
	for (int i = 0; i < c.deferredCount; ++i) {
		// The events inside the instruction just done.
		int const index = c.deferred[i].index;
		c.deferred[i].op->rel = distance(c.deferred[i].op, c.p);
		union Op* const op = emitImm(&c, OP_DEFERRED, 0, insts[0].address + (index + 1) * c.width);
		op->b = c.prefetch ? (uint8_t) (2 * c.width) : 0;
		slot(&c)->pointer = block;
		slot(&c)->data[0] = (uint32_t) distance(op, block->entries[index + 1]);
	}
	block->outCount = c.linkCount;
	block->out = malloc(c.linkCount * sizeof(*block->out));
	memcpy(block->out, c.links, c.linkCount * sizeof(*block->out));
	for (int i = 0; i < block->outCount; ++i) {
		struct Link* const link = &block->out[i];
		link->stub = c.p;
		if (c.prefetch && inCartridge(link->targetKey >> 24)) {
			storeField(&c, OFF(prefetcher.head), (link->targetKey & ~1u) + 2 * c.width);
		}
		emit(&c, OP_LINK);
		slot(&c)->pointer = link;
	}
	if (c.p > c.end) {
		abandon(&c);
		return false;
	}
	for (int i = 0; i < block->outCount; ++i) {
		union Op* const site = (union Op*) (void*) block->out[i].site;
		site->rel = distance(site, block->out[i].stub);
	}
	if (!c.careful) {
		jit->codeNext = bodyEnd;
	}
	jit->coldNext = c.p;
	if (block->headSite && jitIsIdleHead(jit, blockKey(block->pc, block->thumb))) {
		backendIdleHead(block, true);
	}
	return true;
}

// Points a jump at an operation, to make the check itself if that is one.
static void aimJump(union Op* op, const void* target) {
	op->rel = distance(op, target);
	const void* const to = ((const union Op*) target)->run;
	int const check = to == opsTable[OP_CHECK] ? 1 : to == opsTable[OP_CHECK_R] ? 2 : 0;
	for (int kind = OP_PEND_JUMP; kind <= OP_STOP_JUMP_CHECK_R; ++kind) {
		if (op->run == opsTable[kind]) {
			op->run = opsTable[(kind < OP_STOP_JUMP ? OP_PEND_JUMP : OP_STOP_JUMP) + check];
			return;
		}
	}
	if (op->b && op->a) {
		op[-1].run = opsTable[testKind(op->a - 1, op->b - 1) + 2 + (check == 1)];
	}
	op->run = opsTable[op->b ? OP_BRANCH_EQ + (op->b - 1) * (OP_BRANCH_NE - OP_BRANCH_EQ) + (check == 1) : OP_JUMP + check];
}

static void backendPatchJump(uint8_t* site, const void* target) {
	aimJump((union Op*) (void*) site, target);
}

static void backendIdleHead(struct Block* block, bool on) {
	union Op* const op = (union Op*) (void*) block->headSite;
	bool const restart = op->run == opsTable[OP_CHECK_R] || op->run == opsTable[OP_CHECK_HEAD_R];
	op->run = opsTable[on ? (restart ? OP_CHECK_HEAD_R : OP_CHECK_HEAD) : (restart ? OP_CHECK_R : OP_CHECK)];
	for (struct Link* link = block->incoming; link; link = link->nextIncoming) {
		if (!link->careful) {
			aimJump((union Op*) (void*) link->site, block->entry);
		}
	}
}

static int enter(struct GBA* gba, void* entry) {
	return opsRun(gba, entry, NULL);
}

static bool backendInit(struct Jit* jit) {
	const void* const* table;
	opsRun(NULL, NULL, &table);
	opsTable = table;
	jit->enter = enter;
	union Op* const miss = (union Op*) (void*) jit->codeNext;
	memset(miss, 0, sizeof(*miss));
	miss->run = opsTable[OP_MISS];
	jit->lookupMiss = jit->codeNext;
	jit->codeNext += sizeof(*miss);
	return true;
}

const struct JitBackend jitOpsBackend = {
	.init = backendInit,
	.compile = backendCompile,
	.patchJump = backendPatchJump,
	.idleHead = backendIdleHead,
	.reset = backendReset,
	.coldSide = backendColdSide,
};
