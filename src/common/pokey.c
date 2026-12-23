/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "pokey.h"
#include "state.h"

#include <string.h>

enum { AUDCTL_POLY9 = 0x80, AUDCTL_CH1_FAST = 0x40, AUDCTL_CH3_FAST = 0x20, AUDCTL_JOIN_12 = 0x10,
	AUDCTL_JOIN_34 = 0x08, AUDCTL_HP1 = 0x04, AUDCTL_HP2 = 0x02, AUDCTL_15KHZ = 0x01 };

// The generators' periods; the 17-bit one's place past its sequence is where it sticks at all ones
enum { POLY17 = (1 << 17) - 1, POLY9 = (1 << 9) - 1, POLY5 = 31, POLY4 = 15, STUCK = 0xFFFFFFFF,
	POLY17_STUCK = POLY17 };

static void polyTables(void);
static uint32_t poly17On(uint32_t at, uint32_t steps);
static uint8_t poly17High(uint32_t at);

void pokeyReset(struct Pokey* p) {
	polyTables();
	uint8_t pot[8];
	memcpy(pot, p->pot, sizeof(pot));
	memset(p, 0, sizeof(*p));
	memcpy(p->pot, pot, sizeof(pot));
	p->poly17 = POLY17_STUCK;
	p->poly9 = 0x1FF;
	p->poly5 = 0x1F;
	p->poly4 = 0x0F;
	p->irqst = 0xFF;
	p->serLine = true;
	p->skctl = 3;
	p->allpot = 0xFF;
}

static void mix(struct Pokey* p) {
	int level = 0;
	for (int i = 0; i < 4; i++) {
		bool on = p->output[i];
		if (i < 2 && (p->audctl & (i ? AUDCTL_HP2 : AUDCTL_HP1))) {
			on ^= p->highpass[i];
		}
		if ((p->audc[i] & 0x10) || on) {
			level += p->audc[i] & 15;
		}
	}
	p->level = level;
}

// A channel's counter ran out: its output takes the next state its distortion allows, and it may
// raise a timer interrupt or latch a high-pass filter
static void pulse(struct Pokey* p, int i) {
	uint8_t c = p->audc[i];
	if ((c & 0x80) || (p->poly5 & 1)) {
		if (c & 0x20) {
			p->output[i] = !p->output[i];
		} else if (c & 0x40) {
			p->output[i] = p->poly4 & 1;
		} else {
			p->output[i] = p->audctl & AUDCTL_POLY9 ? p->poly9 & 1 : poly17High(p->poly17) & 1;
		}
	}
	if (i == 2) {
		p->highpass[0] = p->output[0];
	} else if (i == 3) {
		p->highpass[1] = p->output[1];
	}
	static const uint8_t irq[4] = { 0x01, 0x02, 0x00, 0x04 };
	if (irq[i] & p->irqen) {
		p->irqst &= ~irq[i];
	}
}

// The 9- and 17-bit generators are XNOR shift registers, cleared on leaving init mode; RANDOM reads
// the 17-bit one's bits 8-15 (or the 9-bit one's 0-7) inverted (after Altirra, which checked it
// against the console)
static void stepPolys(struct Pokey* p) {
	p->poly4 = p->poly4 >> 1 | ((p->poly4 ^ p->poly4 >> 1) & 1) << 3;
	p->poly5 = p->poly5 >> 1 | ((p->poly5 ^ p->poly5 >> 2) & 1) << 4;
	p->poly9 = (p->poly9 >> 1) + (~((p->poly9 << 8) ^ (p->poly9 << 3)) & 0x100);
	p->poly17 = poly17On(p->poly17, 1);
}

// The serial output line: the start bit (space), the data bits low first, then mark
static void serialLine(struct Pokey* p) {
	p->serLine = p->serCount > 9 ? false : p->serCount > 1 ? p->serShift >> (9 - p->serCount) & 1 : true;
}

// The serial output shifter's clock: once the ten bits of a byte are out, SEROUT's byte (if one
// waits) goes into the shift register, raising output needed and leaving transmission busy; with
// none waiting, transmission is complete (after Altirra)
static void serialOutTick(struct Pokey* p) {
	if (--p->serCount) {
		serialLine(p);
		return;
	}
	if (p->serValid) {
		p->serCount = 10;
		p->serShift = p->serout;
		p->serValid = false;
		p->irqst |= 0x08;
		if (p->irqen & 0x10) {
			p->irqst &= ~0x10;
		}
	} else {
		p->irqst &= ~0x08;
	}
	serialLine(p);
}

// Whether a channel's counter counts on the machine cycle (else on the 64 kHz or 15 kHz clock),
// and whether it counts by itself at all: the high one of a joined pair counts the low one's
// borrows, and asynchronous receive holds channels 3 and 4
static bool fastChannel(const struct Pokey* p, int i) {
	return i == 0 ? p->audctl & AUDCTL_CH1_FAST : i == 2 ? p->audctl & AUDCTL_CH3_FAST : false;
}

static bool counting(const struct Pokey* p, int i) {
	bool joinedHigh = (i & 1) && (p->audctl & (i < 2 ? AUDCTL_JOIN_12 : AUDCTL_JOIN_34));
	return !joinedHigh && !(i >= 2 && (p->skctl & 0x10));
}

// The generators' sequences, each state's place in its own, for jumping a generator on by many
// steps: all four have every state in one cycle but the one they stick at (all ones for the 9- and
// 17-bit ones, which are XNOR; zero for the 4- and 5-bit ones). The 17-bit one is kept as its place

// What the 17-bit one shows (bits 8-15) is its bit 8 at its place and the seven after
static uint8_t poly17Bits[(POLY17 + 8) / 8 + 2];
static uint32_t poly9Seq[POLY9], poly9At[512], poly5Seq[POLY5], poly5At[32], poly4Seq[POLY4], poly4At[16];

static uint32_t step17(uint32_t v) {
	return (v >> 1) + (~((v << 16) ^ (v << 11)) & 0x10000);
}

static uint32_t step9(uint32_t v) {
	return (v >> 1) + (~((v << 8) ^ (v << 3)) & 0x100);
}

static uint32_t step5(uint32_t v) {
	return v >> 1 | ((v ^ v >> 2) & 1) << 4;
}

static uint32_t step4(uint32_t v) {
	return v >> 1 | ((v ^ v >> 1) & 1) << 3;
}

static void polyTable(uint32_t (*step)(uint32_t), uint32_t start, uint32_t period, uint32_t* seq, uint32_t* at, uint32_t states) {
	for (uint32_t i = 0; i < states; i++) {
		at[i] = STUCK;
	}
	uint32_t v = start;
	for (uint32_t i = 0; i < period; i++) {
		seq[i] = v;
		at[v] = i;
		v = step(v);
	}
}

static void polyTables(void) {
	static bool made;
	if (made) {
		return;
	}
	uint32_t v = 0;
	for (uint32_t i = 0; i < POLY17 + 8; i++) {
		poly17Bits[i >> 3] |= (uint8_t) ((v >> 8 & 1) << (i & 7));
		v = step17(v);
	}
	polyTable(step9, 0, POLY9, poly9Seq, poly9At, POLY9 + 1);
	polyTable(step5, 1, POLY5, poly5Seq, poly5At, POLY5 + 1);
	polyTable(step4, 1, POLY4, poly4Seq, poly4At, POLY4 + 1);
	made = true;
}

static uint32_t poly17On(uint32_t at, uint32_t steps) {
	return at == POLY17_STUCK ? at : (uint32_t) ((at + (uint64_t) steps) % POLY17);
}

static uint8_t poly17High(uint32_t at) {
	if (at == POLY17_STUCK) {
		return 0xFF;
	}
	uint32_t const pair = poly17Bits[at >> 3] | (uint32_t) poly17Bits[(at >> 3) + 1] << 8;
	return (uint8_t) (pair >> (at & 7));
}

static uint32_t jump(uint32_t v, uint32_t steps, const uint32_t* seq, const uint32_t* at, uint32_t period) {
	uint32_t i = at[v];
	return i == STUCK ? v : seq[(i + steps % period) % period];
}

// The lazy channels (bits 0-3) and the carrying ones (bits 4-7), one bit per channel at once.
// A channel is unheard when nothing can hear or see its counter run out: no volume, no interrupt,
// and none of the high-pass filter, the serial clock or two-tone taking its borrows. A lazy one is
// unheard (with its partner, if joined) and doesn't end quiet cycles: it runs out unseen, and pay()
// works out where it got to, its output flip-flop included. A carrying one is the low channel of a
// joined pair nothing hears but for its borrows into the high one: it runs unseen too, carrying
// into the high counter. Asynchronous receive holds channels 3 and 4, so neither is ever either.
static uint8_t lazyChannels(const struct Pokey* p) {
	unsigned heard = (p->audc[0] & 15 ? 1u : 0u) | (p->audc[1] & 15 ? 2u : 0u) | (p->audc[2] & 15 ? 4u : 0u)
		| (p->audc[3] & 15 ? 8u : 0u);
	heard |= (p->irqen & 3) | (p->irqen & 4) << 1;
	heard |= (p->audctl & AUDCTL_HP1 ? 4u : 0u) | (p->audctl & AUDCTL_HP2 ? 8u : 0u);
	heard |= p->skctl & 8 ? 3u : 0u;
	if (p->serialBaud) {
		unsigned const clock = p->skctl & 0x60;
		heard |= (clock == 0x60 ? 2u : 0u) | (clock == 0x20 || clock == 0x40 ? 8u : 0u);
	}
	unsigned const unheard = ~heard & 15, held = p->skctl & 0x10 ? 12u : 0u;
	unsigned const joined = (p->audctl & AUDCTL_JOIN_12 ? 3u : 0u) | (p->audctl & AUDCTL_JOIN_34 ? 12u : 0u);
	unsigned const partner = (unheard & 5) << 1 | (unheard & 10) >> 1;
	unsigned const lazy = unheard & ~held & (~joined | partner) & 15;
	unsigned const carrying = p->skctl & 3 ? unheard & ~held & joined & ~unheard >> 1 & 5 : 0;
	return (uint8_t) (lazy | carrying << 4);
}

// The owed cycles as the lazy channels see them: the generators and the base clock's divider as
// they were when the owed cycles began (cycle t of them is the t-th step on), and each channel's
// last pulse among them (0 none)
struct Lazy {
	uint32_t poly17, poly9, poly5, poly4;
	uint32_t div, period;
	uint32_t last[4];
};

// A lazy channel or joined pair: the cycles it has been run through, and once it has gone from one
// reload of its own to the next, how long that took and its pulses in it (channel, cycles on)
enum { LAZY_PULSES = 260 };

struct LazyGroup {
	int lo, hi;
	uint32_t cur, mark, phase, span, carries;
	bool recording, carry;
	uint16_t count;
	uint8_t chan[LAZY_PULSES];
	uint32_t at[LAZY_PULSES];
};

static uint32_t lazyPoly(const struct Lazy* z, uint32_t v, uint32_t t, const uint32_t* seq, const uint32_t* at, uint32_t period) {
	return z->period ? jump(v, t, seq, at, period) : v;
}

static bool lazyGate(const struct Lazy* z, uint8_t c, uint32_t t) {
	return (c & 0x80) || (lazyPoly(z, z->poly5, t, poly5Seq, poly5At, POLY5) & 1);
}

static bool lazyBit(const struct Pokey* p, const struct Lazy* z, uint8_t c, uint32_t t) {
	if (c & 0x40) {
		return lazyPoly(z, z->poly4, t, poly4Seq, poly4At, POLY4) & 1;
	}
	if (p->audctl & AUDCTL_POLY9) {
		return lazyPoly(z, z->poly9, t, poly9Seq, poly9At, POLY9) & 1;
	}
	return poly17High(z->period ? poly17On(z->poly17, t) : z->poly17) & 1;
}

// Base clock ticks in cycles (from, to], and the cycle of the n-th one after from
static uint32_t lazyTicks(const struct Lazy* z, uint32_t from, uint32_t to) {
	return z->period ? (z->div + to) / z->period - (z->div + from) / z->period : 0;
}

static uint32_t lazyTick(const struct Lazy* z, uint32_t from, uint32_t n) {
	if (!z->period) {
		return UINT32_MAX;
	}
	return from + z->period - (z->div + from) % z->period + (n - 1) * z->period;
}

static void lazyPulse(struct Pokey* p, struct Lazy* z, struct LazyGroup* g, int i, uint32_t t) {
	uint8_t c = p->audc[i];
	if (lazyGate(z, c, t)) {
		p->output[i] = c & 0x20 ? !p->output[i] : lazyBit(p, z, c, t);
	}
	z->last[i] = t;
	if (g->recording) {
		if (g->count < LAZY_PULSES) {
			g->chan[g->count] = (uint8_t) i;
			g->at[g->count] = t - g->mark;
		}
		g->count++;
	}
}

// When a channel's borrow comes or its counter runs out
static uint32_t lazyDue(const struct Pokey* p, const struct Lazy* z, const struct LazyGroup* g, int i) {
	if (p->borrow[i]) {
		return g->cur + p->borrow[i];
	}
	if (i != g->lo) {
		return UINT32_MAX;
	}
	uint32_t n = p->counter[i] > 1 ? (uint32_t) p->counter[i] : 1;
	return fastChannel(p, i) ? g->cur + n : lazyTick(z, g->cur, n);
}

// Counting up to a cycle before anything is due
static void lazyCount(struct Pokey* p, const struct Lazy* z, struct LazyGroup* g, uint32_t t) {
	uint32_t n = t - g->cur;
	for (int i = g->lo; i <= g->hi; i++) {
		if (p->borrow[i]) {
			p->borrow[i] -= (uint8_t) n;
		} else if (i == g->lo) {
			p->counter[i] -= (int32_t) (fastChannel(p, i) ? n : lazyTicks(z, g->cur, t));
		}
	}
	g->cur = t;
}

// A cycle in which something is due, as pokeyFullCycle has it; true when the group reloaded itself
static bool lazyCycle(struct Pokey* p, struct Lazy* z, struct LazyGroup* g, uint32_t t) {
	lazyCount(p, z, g, t - 1);
	bool pair = g->hi != g->lo;
	uint8_t reloaded = 0;
	bool whole = false;
	for (int i = g->hi; i >= g->lo; i--) {
		if (!p->borrow[i] || --p->borrow[i]) {
			continue;
		}
		reloaded |= (uint8_t) (1 << i);
		lazyPulse(p, z, g, i, t);
		if (pair && i == g->lo) {
			p->counter[i] = fastChannel(p, i) ? 253 : 256;
			if (!p->borrow[g->hi] && --p->counter[g->hi] <= 0) {
				p->borrow[g->hi] = 3;
			}
		} else if (g->carry) {
			p->counter[i] = fastChannel(p, i) ? 253 : 256;
			g->carries++;
			whole = true;
		} else {
			p->counter[i] = p->audfNow[i] + 1;
			if (pair) {
				p->counter[g->lo] = p->audfNow[g->lo] + 1;
				p->borrow[g->lo] = 0;
				reloaded |= (uint8_t) (1 << g->lo);
			}
			whole = true;
		}
	}
	bool base = z->period && (z->div + t) % z->period == 0;
	if (!p->borrow[g->lo] && (fastChannel(p, g->lo) || base) && !(reloaded >> g->lo & 1)
		&& --p->counter[g->lo] <= 0) {
		p->borrow[g->lo] = 3;
	}
	g->cur = t;
	return whole;
}

// Of m periods' pulses sampled from cycle t0 on, a period apart, those the 5-bit generator lets
// through; its samples come round every 31
static uint32_t lazyGated(const struct Lazy* z, uint32_t t0, uint32_t span, uint32_t m) {
	uint32_t i = poly5At[z->poly5];
	if (!z->period || i == STUCK) {
		return z->poly5 & 1 ? m : 0;
	}
	uint32_t step = span % POLY5, at = (i + t0) % POLY5, count = 0, part = 0;
	for (uint32_t j = 0; j < POLY5 && j < m; j++) {
		if (j == m % POLY5) {
			part = count;
		}
		count += poly5Seq[at] & 1;
		at = (at + step) % POLY5;
	}
	if (m < POLY5) {
		return count;
	}
	return m / POLY5 * count + (m % POLY5 ? part : 0);
}

// m whole periods from the cycle the group is at: it ends up as it is, but for its output flip-flops
static void lazySkip(struct Pokey* p, struct Lazy* z, struct LazyGroup* g, uint32_t m) {
	uint32_t const t0 = g->cur, span = g->span;
	if (g->carry) {
		g->carries += m * g->count;
	}
	for (int i = g->lo; i <= g->hi; i++) {
		uint32_t n = 0, lastAt = 0;
		for (int k = 0; k < g->count; k++) {
			if (g->chan[k] == i) {
				n++;
				lastAt = g->at[k];
			}
		}
		if (!n) {
			continue;
		}
		uint8_t c = p->audc[i];
		uint32_t last = t0 + (m - 1) * span + lastAt;
		z->last[i] = last;
		if (c & 0x80) {
			if (!(c & 0x20)) {
				p->output[i] = lazyBit(p, z, c, last);
			} else if (m * n & 1) {
				p->output[i] = !p->output[i];
			}
		} else if (c & 0x20) {
			uint32_t gated = 0;
			for (int k = 0; k < g->count; k++) {
				if (g->chan[k] == i) {
					gated += lazyGated(z, t0 + g->at[k], span, m);
				}
			}
			if (gated & 1) {
				p->output[i] = !p->output[i];
			}
		} else {
			// The last pulse let through sets it
			bool found = false;
			for (uint32_t j = m; j-- > (m > POLY5 ? m - POLY5 : 0) && !found;) {
				for (int k = g->count; k-- > 0 && !found;) {
					uint32_t t = t0 + j * span + g->at[k];
					if (g->chan[k] == i && lazyGate(z, c, t)) {
						p->output[i] = lazyBit(p, z, c, t);
						found = true;
					}
				}
			}
		}
	}
	g->cur = t0 + m * span;
}

static void lazyRun(struct Pokey* p, struct Lazy* z, struct LazyGroup* g, uint32_t to) {
	for (;;) {
		uint32_t t = UINT32_MAX;
		for (int i = g->lo; i <= g->hi; i++) {
			uint32_t due = lazyDue(p, z, g, i);
			t = due < t ? due : t;
		}
		if (t > to) {
			lazyCount(p, z, g, to);
			return;
		}
		if (!lazyCycle(p, z, g, t)) {
			continue;
		}
		// A reload of its own at the same point of the base clock as the last: from here it goes as
		// it did from that one
		uint32_t phase = z->period && !fastChannel(p, g->lo) ? (z->div + t) % z->period : 0;
		if (g->recording && g->count <= LAZY_PULSES && phase == g->phase) {
			g->span = t - g->mark;
		}
		g->recording = false;
		g->phase = phase;
		if (g->span) {
			if ((to - t) / g->span) {
				lazySkip(p, z, g, (to - t) / g->span);
			}
		} else {
			g->mark = t;
			g->count = 0;
			g->recording = true;
		}
	}
}

// The lazy and carrying channels through the owed cycles. Channels 3 and 4 go first: each pulse of
// theirs latches channel 1's or 2's output into its high-pass flip-flop
static void payLazy(struct Pokey* p, uint8_t mask, uint32_t cycles) {
	struct Lazy z = { .poly17 = p->poly17, .poly9 = p->poly9, .poly5 = p->poly5, .poly4 = p->poly4 };
	if (p->skctl & 3) {
		z.period = p->audctl & AUDCTL_15KHZ ? 114 : 28;
		z.div = p->audctl & AUDCTL_15KHZ ? p->div15 : p->div64;
	}
	struct LazyGroup groups[4];
	int of[4] = { -1, -1, -1, -1 }, count = 0;
	for (int i = 0; i < 4; i++) {
		if (!((mask | mask >> 4) >> i & 1) || of[i] >= 0) {
			continue;
		}
		struct LazyGroup* g = &groups[count];
		g->lo = g->hi = i;
		g->carry = mask >> (i + 4) & 1;
		if (!g->carry && !(i & 1) && (p->audctl & (i < 2 ? AUDCTL_JOIN_12 : AUDCTL_JOIN_34))) {
			g->hi = i + 1;
			of[i + 1] = count;
		}
		of[i] = count++;
		g->cur = g->span = g->phase = g->carries = 0;
		g->recording = false;
	}
	for (int i = 2; i < 4; i++) {
		if (of[i] >= 0 && groups[of[i]].lo == i) {
			lazyRun(p, &z, &groups[of[i]], cycles);
		}
	}
	int first = z.last[3] && (!z.last[2] || z.last[3] < z.last[2]) ? 1 : 0;
	for (int k = 0; k < 2; k++) {
		int i = first ^ k;
		if (!z.last[i + 2]) {
			continue;
		}
		if (of[i] >= 0) {
			lazyRun(p, &z, &groups[of[i]], z.last[i + 2] - 1);
		}
		p->highpass[i] = p->output[i];
	}
	for (int i = 0; i < 2; i++) {
		if (of[i] >= 0 && groups[of[i]].lo == i) {
			lazyRun(p, &z, &groups[of[i]], cycles);
		}
	}
	// The high counter took no carries while it waited out a borrow, which can't end in these cycles
	for (int k = 0; k < count; k++) {
		struct LazyGroup* g = &groups[k];
		if (g->carry && !p->borrow[g->lo + 1]) {
			p->counter[g->lo + 1] -= (int32_t) g->carries;
		}
	}
}

// The pot scan through cycles gone by: each step (a scan line, or a cycle in the fast scan) counts
// on the pots still charging, and the step after a pot's count reaches its position drops it from
// ALLPOT; the scan ends with a step that counts none on
static void scan(struct Pokey* p, uint32_t cycles) {
	uint32_t const period = p->skctl & 4 ? 1 : 114;
	uint32_t const steps = (p->scanCycles + cycles) / period;
	p->scanCycles = (uint16_t) ((p->scanCycles + cycles) % period);
	if (!steps) {
		return;
	}
	bool any = false;
	for (int i = 0; i < 8; i++) {
		if (!(p->allpot >> i & 1)) {
			continue;
		}
		uint32_t limit = p->pot[i] < 228 ? p->pot[i] : 228;
		uint32_t need = p->potCount[i] < limit ? limit - p->potCount[i] : 0;
		if (steps > need) {
			p->potCount[i] = (uint8_t) (p->potCount[i] + need);
			p->allpot &= (uint8_t) ~(1 << i);
		} else {
			p->potCount[i] = (uint8_t) (p->potCount[i] + steps);
			any = true;
		}
	}
	p->scanning = any;
	if (!any) {
		p->scanCycles = 0;
	}
}

// The counting owed for the quiet cycles gone by; a counter waiting out its borrow doesn't count,
// and every wait that was under way is that many cycles shorter
static void payWith(struct Pokey* p, uint8_t lazyMask) {
	if (!p->owedCycles) {
		return;
	}
	uint32_t const cycles = p->owedCycles;
	uint8_t const run = p->fast ? lazyMask & 0xF0 : lazyMask;
	if (run) {
		payLazy(p, run, cycles);
	}
	lazyMask = (lazyMask | lazyMask >> 4) & 15;
	uint32_t base = 0, period = 0, div = 0;
	if (p->skctl & 3) {
		period = p->audctl & AUDCTL_15KHZ ? 114 : 28;
		div = p->audctl & AUDCTL_15KHZ ? p->div15 : p->div64;
		p->poly17 = poly17On(p->poly17, cycles);
		p->poly9 = (uint16_t) jump(p->poly9, cycles, poly9Seq, poly9At, POLY9);
		p->poly5 = (uint8_t) jump(p->poly5, cycles, poly5Seq, poly5At, POLY5);
		p->poly4 = (uint8_t) jump(p->poly4, cycles, poly4Seq, poly4At, POLY4);
		uint32_t const d64 = p->div64 + cycles, d15 = p->div15 + cycles;
		base = p->audctl & AUDCTL_15KHZ ? d15 / 114 : d64 / 28;
		p->div64 = (uint8_t) (d64 % 28);
		p->div15 = (uint8_t) (d15 % 114);
	}
	uint8_t const owed = (uint8_t) (cycles < 255 ? cycles : 255);
	for (int i = 0; i < 4; i++) {
		if (p->borrow[i] && !(lazyMask >> i & 1)) {
			p->borrow[i] -= owed;
		} else if (!(lazyMask >> i & 1) && counting(p, i)) {
			bool const fast = fastChannel(p, i);
			uint32_t const ticks = fast ? cycles : base, n = p->counter[i] > 1 ? (uint32_t) p->counter[i] : 1;
			if (ticks < n) {
				p->counter[i] -= (int32_t) ticks;
			} else {
				// It ran out on the n-th count, its borrow under way since
				uint32_t at = fast ? n : period - div + (n - 1) * period;
				p->counter[i] -= (int32_t) n;
				p->borrow[i] = (uint8_t) (3 - (cycles - at));
			}
		}
		if (p->audfWait[i]) {
			p->audfWait[i] -= owed;
		}
	}
	if (p->serTick) {
		p->serTick -= owed;
	}
	if (p->twoTone) {
		p->twoTone -= owed;
	}
	if (p->resetWait) {
		p->resetWait -= owed;
	}
	if (p->scanning) {
		scan(p, cycles);
	}
	if (p->serial) {
		p->serial -= p->owedCycles;
	}
	p->owedCycles = 0;
}

static void pay(struct Pokey* p) {
	if (p->owedCycles) {
		payWith(p, lazyChannels(p));
	}
}

// A carrying channel's quiet cycles: those before its borrow that runs the high counter out
static uint32_t carryCycles(const struct Pokey* p, int lo) {
	if (p->borrow[lo + 1]) {
		return 65535;
	}
	bool const fast = fastChannel(p, lo);
	uint32_t const period = p->audctl & AUDCTL_15KHZ ? 114 : 28;
	uint32_t const div = p->audctl & AUDCTL_15KHZ ? p->div15 : p->div64;
	// The cycle (from 1) its next borrow comes in, then each after it
	uint32_t t = p->borrow[lo];
	if (!t) {
		uint32_t n = p->counter[lo] > 1 ? (uint32_t) p->counter[lo] : 1;
		t = (fast ? n : period - div + (n - 1) * period) + 3;
	}
	for (int32_t k = p->counter[lo + 1]; k > 1 && t < 65536; k--) {
		t = (fast ? t + 253 : t + period - (div + t) % period + 255 * period) + 3;
	}
	return t - 1;
}

// The cycles to come before a counter runs out or a wait under way ends, which run quiet with the
// counting owed; and those before a timer interrupt could be raised (the serial interrupts and
// two-tone are left to the quiet cycles)
static void quietCycles(const struct Pokey* p, uint8_t lazyMask, uint16_t* quietOut, uint16_t* irqOut) {
	if ((p->skctl & 3) == 0 && p->shutOff < 16) {
		*quietOut = *irqOut = 0;
		return;
	}
	uint8_t const quietMask = ~lazyMask & 15, carryMask = lazyMask >> 4;
	uint8_t irqMask = 0;
	bool const irqOwn = !(p->irqen & 0x18) && !(p->skctl & 8);
	if (irqOwn) {
		irqMask = (p->irqen & 3) | (p->irqen & 4) << 1;
		if ((irqMask & 2) && (p->audctl & AUDCTL_JOIN_12)) {
			irqMask |= 1;
		}
		if ((irqMask & 8) && (p->audctl & AUDCTL_JOIN_34)) {
			irqMask |= 4;
		}
	}
	uint32_t quiet = 65535;
	uint8_t const waits[3] = { p->serTick, p->twoTone, p->resetWait };
	for (int i = 0; i < 3; i++) {
		if (waits[i]) {
			quiet = waits[i] - 1u < quiet ? waits[i] - 1u : quiet;
		}
	}
	for (int i = 0; i < 4; i++) {
		if (p->audfWait[i]) {
			quiet = p->audfWait[i] - 1u < quiet ? p->audfWait[i] - 1u : quiet;
		}
	}
	if (p->serial) {
		quiet = p->serial - 1u < quiet ? p->serial - 1u : quiet;
	}
	uint32_t irq = quiet;
	for (int i = 0; i < 4; i++) {
		if (!((quietMask | irqMask) >> i & 1)) {
			continue;
		}
		uint32_t cycles;
		if (carryMask >> i & 1) {
			cycles = carryCycles(p, i);
		} else if (p->borrow[i]) {
			cycles = p->borrow[i] - 1u;
		} else if (!counting(p, i)) {
			continue;
		} else {
			// Through the cycle it runs out in and two of its borrow's three
			uint32_t left = p->counter[i] > 0 ? (uint32_t) p->counter[i] - 1 : 0;
			if (fastChannel(p, i)) {
				cycles = left + 3;
			} else if ((p->skctl & 3) == 0) {
				continue;
			} else {
				// The base clock's next tick, and those after it, a period apart
				uint32_t period = p->audctl & AUDCTL_15KHZ ? 114 : 28;
				uint32_t next = period - (p->audctl & AUDCTL_15KHZ ? p->div15 : p->div64);
				cycles = next + 2 + period * left;
			}
		}
		if ((quietMask >> i & 1) && cycles < quiet) {
			quiet = cycles;
		}
		if ((irqMask >> i & 1) && cycles < irq) {
			irq = cycles;
		}
	}
	*quietOut = (uint16_t) quiet;
	*irqOut = irqOwn ? (uint16_t) irq : (uint16_t) quiet;
}

void pokeyFullCycle(struct Pokey* p) {
	// Nothing in a cycle changes which channels are lazy
	uint8_t const lazyMask = lazyChannels(p);
	payWith(p, lazyMask);
	bool base = false;
	if ((p->skctl & 3) == 0) {
		// Init mode: the 64 kHz and 15 kHz clocks stop (the 1.79 MHz timers run on), and the
		// generators shift on for the few cycles it takes the reset to reach them (RANDOM fills
		// with ones meanwhile)
		if (p->shutOff < 16) {
			p->shutOff++;
			stepPolys(p);
		}
	} else {
		stepPolys(p);
		if (++p->div64 >= 28) {
			p->div64 = 0;
		}
		if (++p->div15 >= 114) {
			p->div15 = 0;
		}
		base = p->audctl & AUDCTL_15KHZ ? !p->div15 : !p->div64;
	}
	bool changed = false;
	if (p->serTick && !--p->serTick) {
		serialOutTick(p);
	}
	// AUDF writes reach the counters' reload two cycles on
	for (int i = 0; i < 4; i++) {
		if (p->audfWait[i] && !--p->audfWait[i]) {
			p->audfNow[i] = p->audf[i];
		}
	}
	// The timers (after Altirra's model): a counter that runs out borrows three cycles later,
	// which pulses the channel and reloads it with AUDF+1. Joined, the low channel's borrow
	// clocks the high one and the low one runs on round its 256; the high one's borrow reloads
	// both.
	// Two-tone mode: two cycles after timer 1's borrow (while the serial output is a mark) or
	// timer 2's, both restart, taking over a borrow due then
	uint8_t reloaded = 0;
	if (p->twoTone && !--p->twoTone) {
		for (int i = 0; i < 2; i++) {
			p->counter[i] = p->audfNow[i] + 1;
			p->borrow[i] = 0;
		}
		reloaded = 3;
	}
	uint8_t const still = p->fast ? lazyMask : 0;
	// (High channels first, so a borrow a low one starts in the high one waits its three cycles)
	for (int i = 3; i >= 0; i--) {
		if (!p->borrow[i] || (still >> i & 1) || --p->borrow[i]) {
			continue;
		}
		reloaded |= 1 << i;
		pulse(p, i);
		if (p->serialBaud) {
			// The transmit clock: timer 2's borrows (SKCTL $60) or timer 4's ($20, $40); every
			// second one shifts the output two cycles later
			uint8_t clock = p->skctl & 0x60;
			if ((i == 1 && clock == 0x60) || (i == 3 && (clock == 0x20 || clock == 0x40))) {
				p->serPhase = !p->serPhase;
				if (p->serPhase && p->serCount) {
					p->serTick = 2;
				}
			}
		}
		if ((p->skctl & 8) && (i == 1 || (i == 0 && p->serLine && !(p->skctl & 0x80)))) {
			p->twoTone = 2;
		}
		changed = true;
		bool joined = p->audctl & (i < 2 ? AUDCTL_JOIN_12 : AUDCTL_JOIN_34);
		if (joined && !(i & 1)) {
			bool fast = p->audctl & (i ? AUDCTL_CH3_FAST : AUDCTL_CH1_FAST);
			p->counter[i] = fast ? 253 : 256;
			if (!p->borrow[i + 1] && --p->counter[i + 1] <= 0) {
				p->borrow[i + 1] = 3;
			}
		} else {
			p->counter[i] = p->audfNow[i] + 1;
			if (joined) {
				p->counter[i - 1] = p->audfNow[i - 1] + 1;
				p->borrow[i - 1] = 0;
				reloaded |= 1 << (i - 1);
			}
		}
	}
	if (p->skctl & 0x10) {
		// Asynchronous receive: timers 3 and 4 wait, reloaded, for a byte's start bit (which
		// the serial input here doesn't give them)
		for (int i = 2; i < 4; i++) {
			p->counter[i] = p->audfNow[i] + 1;
			p->borrow[i] = 0;
		}
		reloaded |= 0x0C;
	}
	for (int i = 0; i < 4; i++) {
		bool joinedHigh = (i & 1) && (p->audctl & (i < 2 ? AUDCTL_JOIN_12 : AUDCTL_JOIN_34));
		bool fast = i == 0 ? p->audctl & AUDCTL_CH1_FAST : i == 2 ? p->audctl & AUDCTL_CH3_FAST : false;
		if (joinedHigh || p->borrow[i] || !(fast || base) || (reloaded >> i & 1) || (still >> i & 1)) {
			continue;
		}
		if (--p->counter[i] <= 0) {
			p->borrow[i] = 3;
		}
	}
	// STIMER: three cycles on the borrows under way are dropped, and a cycle later every
	// counter reloads
	if (p->resetWait && !--p->resetWait) {
		if (p->resetStage == 0) {
			memset(p->borrow, 0, sizeof(p->borrow));
			p->resetStage = 1;
			p->resetWait = 1;
		} else {
			for (int i = 0; i < 4; i++) {
				p->counter[i] = p->audfNow[i] + 1;
				p->borrow[i] = 0;
			}
		}
	}
	if (changed) {
		mix(p);
	}
	if (p->scanning && ++p->scanCycles >= (p->skctl & 4 ? 1 : 114)) {
		// The pot counters count scan lines (or cycles, in the fast scan) until each capacitor
		// has charged
		p->scanCycles = 0;
		bool any = false;
		for (int i = 0; i < 8; i++) {
			if (p->allpot >> i & 1) {
				if (p->potCount[i] >= p->pot[i] || p->potCount[i] >= 228) {
					p->allpot &= ~(1 << i);
				} else {
					p->potCount[i]++;
					any = true;
				}
			}
		}
		p->scanning = any;
	}
	if (p->serial && !--p->serial) {
		// The byte has gone out: output needed, then transmission complete
		if (p->irqen & 0x10) {
			p->irqst &= ~0x10;
		}
		p->irqst &= ~0x08;
	}
	uint16_t irq;
	quietCycles(p, lazyMask, &p->quiet, &irq);
	p->irqLater = irq > p->quiet ? irq - p->quiet : 0;
}

uint8_t pokeyRead(struct Pokey* p, uint16_t address) {
	pay(p);
	switch (address & 15) {
	case 8:
		return p->allpot;
	case 9:
		return p->kbcode;
	case 10: {
		// RANDOM: the generator's bits inverted; in init mode ones fill it from the top a cycle
		// at a time, from two cycles in
		uint8_t fill = 0;
		if (!(p->skctl & 3)) {
			if (p->shutOff > 10) {
				return 0xFF;
			}
			fill = (uint8_t) (0xFFE00 >> p->shutOff);
		}
		return (uint8_t) ~(p->audctl & AUDCTL_POLY9 ? p->poly9 : poly17High(p->poly17)) | fill;
	}
	case 13:
		return p->serin;
	case 14:
		// With an interrupt disabled its status bit reads set, bar transmission complete
		return p->irqst | (uint8_t) ~(p->irqen | 0x08);
	case 15:
		return 0xD3 | (p->serOverrun ? 0 : 0x20) | (p->keyDown ? 0 : 4) | (p->shiftDown ? 0 : 8);
	default:
		return address & 8 ? 0xFF : p->potCount[address & 7];
	}
}

void pokeyWrite(struct Pokey* p, uint16_t address, uint8_t value) {
	pay(p);
	p->quiet = 0;
	p->irqLater = 0;
	switch (address & 15) {
	case 0:
	case 2:
	case 4:
	case 6:
		p->audf[(address & 15) >> 1] = value;
		p->audfWait[(address & 15) >> 1] = 2;
		break;
	case 1:
	case 3:
	case 5:
	case 7:
		p->audc[(address & 15) >> 1] = value;
		mix(p);
		break;
	case 8:
		p->audctl = value;
		mix(p);
		break;
	case 9:
		// STIMER: every counter restarts, four cycles on
		p->resetWait = 3;
		p->resetStage = 0;
		break;
	case 10:
		// SKRES: the serial and keyboard error bits clear
		p->serOverrun = false;
		break;
	case 11:
		// POTGO: the capacitors are dumped and the scan starts
		memset(p->potCount, 0, sizeof(p->potCount));
		p->allpot = 0xFF;
		p->scanning = true;
		p->scanCycles = 0;
		break;
	case 13:
		if (p->serialBaud) {
			// The byte waits in SEROUT for the shifter's next clock
			p->serout = value;
			if (!p->serCount) {
				p->serCount = 1;
			}
			p->serValid = true;
			break;
		}
		// A byte to send: games use the interrupts it brings as timers
		if (p->serialBaud) {
			// Ten bits, each two of channel 4's periods (channels 3 and 4 joined for the bus's
			// 19200 baud)
			uint32_t base = p->audctl & AUDCTL_15KHZ ? 114 : 28, period;
			if (p->audctl & AUDCTL_JOIN_34) {
				uint32_t n = p->audf[2] | p->audf[3] << 8;
				period = p->audctl & AUDCTL_CH3_FAST ? n + 7 : (n + 1) * base;
			} else {
				period = (p->audf[3] + 1u) * base;
			}
			uint32_t cycles = 20 * period;
			p->serial = (uint16_t) (cycles > 65535 ? 65535 : cycles);
		} else {
			p->serial = 10 * 28 * (p->audf[3] + 1);
		}
		p->irqst |= 0x18;
		break;
	case 14:
		p->irqen = value;
		// Disabling an interrupt clears its status
		p->irqst |= (uint8_t) ~value & 0xF7;
		break;
	case 15:
		if (((value ^ p->skctl) & 0x70) && !(value & 0x70)) {
			// Clock mode 000 resets the transmit clock's phase
			p->serPhase = false;
		}
		if (!(value & 3) && (p->skctl & 3)) {
			// Into init mode: the serial output stops, its byte waiting is dropped and it
			// reads complete (the output line holds its level)
			p->shutOff = 0;
			p->serCount = 0;
			p->serShift = 0;
			p->serTick = 0;
			if (p->serialBaud) {
				p->serValid = false;
				p->irqst &= ~0x08;
			}
		} else if ((value & 3) && !(p->skctl & 3)) {
			// Out of it: the generators start from zero, and the 64 kHz and 15 kHz clocks tick
			// 22 and 81 cycles on
			p->poly9 = p->poly17 = 0;
			p->div64 = 28 - 22;
			p->div15 = 114 - 81;
		}
		p->skctl = value;
		break;
	}
}

void pokeyKey(struct Pokey* p, bool down, uint8_t code) {
	if (down && !p->keyDown) {
		p->kbcode = code;
		if (p->irqen & 0x40) {
			p->irqst &= ~0x40;
		}
	}
	p->keyDown = down;
}

void pokeyBreak(struct Pokey* p) {
	if (p->irqen & 0x80) {
		p->irqst &= ~0x80;
	}
}

void pokeySerialIn(struct Pokey* p, uint8_t byte) {
	p->serin = byte;
	if ((p->irqen & 0x20) && !(p->irqst & 0x20)) {
		p->serOverrun = true;
	}
	if (p->irqen & 0x20) {
		p->irqst &= ~0x20;
	}
}

void pokeyLoaded(struct Pokey* p) {
	// The generators' places pick from their tables, the dividers count within their periods, and
	// a counter holds at most a byte's reload (each of a joined pair counts its own byte)
	if (p->poly17 > POLY17) {
		p->poly17 %= POLY17;
	}
	p->poly9 &= POLY9;
	p->poly5 &= POLY5;
	p->poly4 &= POLY4;
	p->div64 %= 28;
	p->div15 %= 114;
	for (int i = 0; i < 4; i++) {
		STATE_WITHIN(p->counter[i], -256, 256);
		STATE_BELOW(p->borrow[i], 4);
		STATE_BOOL(p->output[i]);
	}
	STATE_BOOL(p->highpass[0]);
	STATE_BOOL(p->highpass[1]);
	STATE_BELOW(p->shutOff, 17);
	STATE_BELOW(p->serCount, 11);
	p->scanCycles %= 114;
	STATE_WITHIN(p->level, 0, 60);
	STATE_BOOL(p->scanning);
	STATE_BOOL(p->keyDown);
	STATE_BOOL(p->shiftDown);
	STATE_BOOL(p->serOverrun);
	STATE_BOOL(p->serValid);
	STATE_BOOL(p->serPhase);
	STATE_BOOL(p->serLine);
	STATE_BOOL(p->serialBaud);
	STATE_BOOL(p->fast);
}
