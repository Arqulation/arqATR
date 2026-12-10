/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "a26.h"
#include "common/state.h"

#include <stdio.h>
#include <string.h>

// The TIA, a colour clock at a time. Its timing follows Stella's model of the chip (and Andrew
// Towers' notes on the hardware behind it): each object's position counter runs on the visible
// clocks plus HMOVE's extra ones, a copy starts a few clocks after its counter's decode, and each
// register write takes effect its own number of clocks after the CPU's cycle.

enum {
	VSYNC, VBLANK, WSYNC, RSYNC, NUSIZ0, NUSIZ1, COLUP0, COLUP1, COLUPF, COLUBK, CTRLPF, REFP0, REFP1, PF0, PF1, PF2,
	RESP0, RESP1, RESM0, RESM1, RESBL, AUDC0, AUDC1, AUDF0, AUDF1, AUDV0, AUDV1, GRP0, GRP1, ENAM0, ENAM1, ENABL,
	HMP0, HMP1, HMM0, HMM1, HMBL, VDELP0, VDELP1, VDELBL, RESMP0, RESMP1, HMOVE, HMCLR, CXCLR,
	// Not registers: GRP0 and GRP1 each copy the other player's (and GRP1 the ball's) new value to
	// its old one a clock later
	SHUFFLE_P0 = 0x40, SHUFFLE_P1, SHUFFLE_BL
};

// The collision latches, as bits
enum {
	CX_M0P1 = 1 << 0, CX_M0P0 = 1 << 1, CX_M1P0 = 1 << 2, CX_M1P1 = 1 << 3, CX_P0PF = 1 << 4, CX_P0BL = 1 << 5,
	CX_P1PF = 1 << 6, CX_P1BL = 1 << 7, CX_M0PF = 1 << 8, CX_M0BL = 1 << 9, CX_M1PF = 1 << 10, CX_M1BL = 1 << 11,
	CX_BLPF = 1 << 12, CX_P0P1 = 1 << 13, CX_M0M1 = 1 << 14
};

enum { PLAYER_LATENCY = -5, MISSILE_LATENCY = -4 };

// Which copy, if any, starts when the counter reads this, for NUSIZ's low three bits
static inline uint8_t decode(uint8_t nusiz, uint8_t counter) {
	if (counter == 156) {
		return 1;
	}
	switch (counter) {
	case 12:
		return nusiz == 1 || nusiz == 3 ? 2 : 0;
	case 28:
		return nusiz == 2 || nusiz == 6 ? 2 : nusiz == 3 ? 3 : 0;
	case 60:
		return nusiz == 4 ? 2 : nusiz == 6 ? 3 : 0;
	default:
		return 0;
	}
}

static void updatePattern(struct Tia* t, int i) {
	uint8_t g = t->vdel[i] ? t->grpOld[i] : t->grpNew[i];
	if (!t->reflect[i]) {
		// Drawn from bit 7; the pattern is kept so that bit 0 comes out first
		g = (g & 0xF0) >> 4 | (g & 0x0F) << 4;
		g = (g & 0xCC) >> 2 | (g & 0x33) << 2;
		g = (g & 0xAA) >> 1 | (g & 0x55) << 1;
	}
	t->pattern[i] = g;
}

static inline void setDivider(struct TiaObject* o, uint8_t divider) {
	o->divider = divider;
	o->trip = divider == 1 ? 0 : 1;
}

static inline bool playerShows(const struct TiaObject* o, uint8_t pattern) {
	return o->rendering && o->render >= (int8_t) o->trip && (pattern >> o->sample & 1);
}

static inline void playerOutput(struct Tia* t, int i) {
	t->p[i].on = playerShows(&t->p[i], t->pattern[i]);
}

// A player's clock; returns its output
static inline bool playerStep(struct TiaObject* o, uint8_t pattern) {
	bool on = playerShows(o, pattern);
	uint8_t copy = decode(o->decodes, o->counter);
	if (copy) {
		o->rendering = true;
		o->sample = 0;
		o->render = PLAYER_LATENCY;
		o->copy = copy;
	} else if (o->rendering) {
		o->render++;
		if (o->divider == 1) {
			if (o->render > 0) {
				o->sample++;
			}
			if (o->render >= 0 && o->dividerChange >= 0 && o->dividerChange-- == 0) {
				setDivider(o, o->dividerPending);
			}
		} else {
			if (o->render > 1 && !((o->render - 1) & (o->divider - 1))) {
				o->sample++;
			}
			if (o->render > 0 && o->dividerChange >= 0 && o->dividerChange-- == 0) {
				setDivider(o, o->dividerPending);
			}
		}
		if (o->sample > 7) {
			o->rendering = false;
		}
	}
	if (++o->counter >= TIA_WIDTH) {
		o->counter = 0;
	}
	return on;
}

static void playerTick(struct Tia* t, int i) {
	t->p[i].on = playerStep(&t->p[i], t->pattern[i]);
}

// A missile's clock; regular is false for one of HMOVE's extra clocks. A regular clock arriving
// while HMOVE is still rippling can cut the missile short or widen it (some starfields use it).
static inline bool missileStep(struct TiaObject* o, int hctr, bool enabled, bool resmp, bool regular) {
	bool starfield = o->moving && regular;
	bool visible = o->rendering && (o->render >= 0
		|| (starfield && o->render == -1 && o->width < 4 && (hctr + 1) % 4 == 3));
	bool on = visible && enabled && !resmp;
	uint8_t copy = decode(o->decodes, o->counter);
	if (copy && !resmp) {
		o->rendering = true;
		o->render = MISSILE_LATENCY;
		o->copy = copy;
	} else if (o->rendering) {
		if (o->render == -1) {
			if (starfield) {
				switch ((hctr + 1) % 4) {
				case 3:
					o->effectiveWidth = o->width == 1 ? 2 : o->width;
					if (o->width < 4) {
						o->render++;
					}
					break;
				case 2:
					o->effectiveWidth = 0;
					break;
				default:
					o->effectiveWidth = o->width;
					break;
				}
			} else {
				o->effectiveWidth = o->width;
			}
		}
		if (++o->render >= (int8_t) (o->moving ? o->effectiveWidth : o->width)) {
			o->rendering = false;
		}
	}
	if (++o->counter >= TIA_WIDTH) {
		o->counter = 0;
	}
	return on;
}

static void missileTick(struct Tia* t, int i, bool regular) {
	t->m[i].on = missileStep(&t->m[i], t->hctr, t->enam[i], t->resmp[i], regular);
}

static inline bool ballStep(struct TiaObject* o, bool enabled, bool regular) {
	bool on = o->rendering && o->render >= 0 && enabled;
	bool starfield = o->moving && regular;
	if (o->counter == 156) {
		o->rendering = true;
		o->render = MISSILE_LATENCY;
		uint8_t delta = (o->counter + TIA_WIDTH - o->lastMove) % 4;
		if (starfield && delta == 3 && o->width < 4) {
			o->render++;
		}
		o->effectiveWidth = delta == 3 ? (o->width == 1 ? 2 : o->width) : delta == 2 ? 0 : o->width;
	} else if (o->rendering && ++o->render >= (int8_t) (starfield ? o->effectiveWidth : o->width)) {
		o->rendering = false;
	}
	if (++o->counter >= TIA_WIDTH) {
		o->counter = 0;
	}
	return on;
}

static void ballTick(struct Tia* t, bool regular) {
	t->bl.on = ballStep(&t->bl, t->vdelBl ? t->enablOld : t->enablNew, regular);
}

// HMOVE's extra clocks: one every four colour clocks, to each object until its count is reached.
// Outside horizontal blanking they merge with the regular clocks and move nothing.
static void movementTick(struct Tia* t) {
	uint8_t count = t->movementClock > 15 ? 0 : t->movementClock;
	bool any = false;
	for (int i = 0; i < 2; i++) {
		struct TiaObject* o = &t->p[i];
		if (o->moving) {
			if (count == o->hmClocks) {
				o->moving = false;
			} else if (t->hblank) {
				playerTick(t, i);
			}
		}
		any |= o->moving;
		o = &t->m[i];
		if (o->moving) {
			if (count == o->hmClocks) {
				o->moving = false;
			} else if (t->hblank) {
				missileTick(t, i, false);
			}
		}
		any |= o->moving;
	}
	struct TiaObject* o = &t->bl;
	if (o->moving) {
		if (count == o->hmClocks) {
			o->moving = false;
		} else {
			o->lastMove = o->counter;
			if (t->hblank) {
				ballTick(t, false);
			}
		}
	}
	any |= o->moving;
	t->movement = any;
	t->movementClock++;
}

static inline void playfieldTick(struct Tia* t, int x) {
	if (x == 79 || x == 0) {
		t->pfReflectLatched = t->pfReflect;
	}
	if (x & 3) {
		return;
	}
	int column = x >> 2;
	if (x < 79) {
		t->pfOn = t->pf >> column & 1;
	} else if (t->pfReflectLatched) {
		t->pfOn = column <= 39 && (t->pf >> (39 - column) & 1);
	} else {
		t->pfOn = column < 40 && (t->pf >> (column - 20) & 1);
	}
}

// What is on at a clock, as bits; RIGHT is the playfield's right half (score mode's colour)
enum { ON_P0 = 1, ON_P1 = 2, ON_M0 = 4, ON_M1 = 8, ON_BL = 16, ON_PF = 32, ON_RIGHT = 64 };

static inline unsigned onBits(const struct Tia* t) {
	return (unsigned) t->p[0].on | t->p[1].on << 1 | t->m[0].on << 2 | t->m[1].on << 3 | t->bl.on << 4 | t->pfOn << 5;
}

static uint16_t collisions(unsigned on) {
	bool p0 = on & ON_P0, p1 = on & ON_P1, m0 = on & ON_M0, m1 = on & ON_M1, bl = on & ON_BL, pf = on & ON_PF;
	uint16_t c = 0;
	c |= m0 && p1 ? CX_M0P1 : 0;
	c |= m0 && p0 ? CX_M0P0 : 0;
	c |= m1 && p0 ? CX_M1P0 : 0;
	c |= m1 && p1 ? CX_M1P1 : 0;
	c |= p0 && pf ? CX_P0PF : 0;
	c |= p0 && bl ? CX_P0BL : 0;
	c |= p1 && pf ? CX_P1PF : 0;
	c |= p1 && bl ? CX_P1BL : 0;
	c |= m0 && pf ? CX_M0PF : 0;
	c |= m0 && bl ? CX_M0BL : 0;
	c |= m1 && pf ? CX_M1PF : 0;
	c |= m1 && bl ? CX_M1BL : 0;
	c |= bl && pf ? CX_BLPF : 0;
	c |= p0 && p1 ? CX_P0P1 : 0;
	c |= m0 && m1 ? CX_M0M1 : 0;
	return c;
}

static uint16_t collisionTable[64];

static inline void collide(struct Tia* t) {
	t->collisions |= collisionTable[onBits(t)];
}

static uint8_t pixel(const struct Tia* t, unsigned on) {
	bool pm0 = on & (ON_P0 | ON_M0), pm1 = on & (ON_P1 | ON_M1);
	if (t->pfPriority) {
		// The playfield and ball in front of the players
		if (on & (ON_PF | ON_BL)) {
			return t->colupf;
		}
		return pm0 ? t->colup[0] : pm1 ? t->colup[1] : t->colubk;
	}
	if (pm0) {
		return t->colup[0];
	}
	if (pm1) {
		return t->colup[1];
	}
	if (on & ON_PF) {
		// Score mode: each half of the playfield in its player's colour
		return t->score ? t->colup[(on & ON_RIGHT) != 0] : t->colupf;
	}
	return on & ON_BL ? t->colupf : t->colubk;
}

// Every pixel() for the colours and modes last asked for
static const uint8_t* pixels(const struct Tia* t) {
	static uint8_t table[128];
	static uint64_t key = UINT64_MAX;
	uint64_t k = t->colup[0] | t->colup[1] << 8 | t->colupf << 16 | (uint32_t) t->colubk << 24
		| (uint64_t) t->score << 32 | (uint64_t) t->pfPriority << 33;
	if (k != key) {
		key = k;
		for (unsigned on = 0; on < 128; on++) {
			table[on] = pixel(t, on);
		}
	}
	return table;
}

static void delayed(struct A26* a, uint8_t reg, uint8_t value) {
	struct Tia* t = &a->tia;
	switch (reg) {
	case VBLANK:
		t->vblank = value & 2;
		break;
	case HMOVE:
		// The comb: horizontal blanking runs eight clocks longer on a line with an HMOVE
		t->movementClock = 0;
		t->movement = true;
		t->extendedHblank = true;
		t->p[0].moving = t->p[1].moving = t->m[0].moving = t->m[1].moving = t->bl.moving = true;
		break;
	case PF0:
		t->pf = (t->pf & 0xFFFF0) | value >> 4;
		break;
	case PF1: {
		uint32_t reversed = 0;
		for (int i = 0; i < 8; i++) {
			reversed |= (uint32_t) (value >> (7 - i) & 1) << i;
		}
		t->pf = (t->pf & 0xFF00F) | reversed << 4;
		break;
	}
	case PF2:
		t->pf = (t->pf & 0x00FFF) | (uint32_t) value << 12;
		break;
	case GRP0:
	case GRP1:
		t->grpNew[reg - GRP0] = value;
		updatePattern(t, reg - GRP0);
		break;
	case SHUFFLE_P0:
	case SHUFFLE_P1:
		t->grpOld[reg - SHUFFLE_P0] = t->grpNew[reg - SHUFFLE_P0];
		updatePattern(t, reg - SHUFFLE_P0);
		break;
	case SHUFFLE_BL:
		t->enablOld = t->enablNew;
		break;
	case ENAM0:
	case ENAM1:
		t->enam[reg - ENAM0] = value & 2;
		break;
	case ENABL:
		t->enablNew = value & 2;
		break;
	case REFP0:
	case REFP1:
		t->reflect[reg - REFP0] = value & 8;
		updatePattern(t, reg - REFP0);
		break;
	case HMP0:
	case HMP1:
		t->p[reg - HMP0].hmClocks = value >> 4 ^ 8;
		break;
	case HMM0:
	case HMM1:
		t->m[reg - HMM0].hmClocks = value >> 4 ^ 8;
		break;
	case HMBL:
		t->bl.hmClocks = value >> 4 ^ 8;
		break;
	case HMCLR:
		t->p[0].hmClocks = t->p[1].hmClocks = t->m[0].hmClocks = t->m[1].hmClocks = t->bl.hmClocks = 8;
		break;
	}
}

static void push(struct Tia* t, uint8_t reg, uint8_t value, int delay) {
	if (t->queued < 16) {
		t->queue[t->queued].reg = reg;
		t->queue[t->queued].value = value;
		t->queue[t->queued].delay = delay;
		t->queued++;
	}
}

static void frameEnd(struct A26* a);

static void nextLine(struct A26* a) {
	struct Tia* t = &a->tia;
	t->hctr = 0;
	t->hctrDelta = 0;
	t->hblank = true;
	t->pfOn = false;
#ifdef TIA_DEBUG
	if (t->line % 20 == 0) {
		fprintf(stderr, "L%d pf %05X bl(en %d/%d vdel %d w %d c %d) m0(en %d rm %d w %d c %d n %d) m1(en %d rm %d w %d c %d) p0 %02X/%02X c%d p1 %02X c%d cols %02X %02X %02X %02X\n",
			t->line, t->pf, t->enablNew, t->enablOld, t->vdelBl, t->bl.width, t->bl.counter, t->enam[0], t->resmp[0],
			t->m[0].width, t->m[0].counter, t->m[0].decodes, t->enam[1], t->resmp[1], t->m[1].width, t->m[1].counter,
			t->grpNew[0], t->grpOld[0], t->p[0].counter, t->grpNew[1], t->p[1].counter, t->colup[0], t->colup[1], t->colupf, t->colubk);
	}
#endif
	if (t->vsync && ++t->vsyncLines == 1 && t->line >= 30) {
		frameEnd(a);
		t->line = 0;
		return;
	}
	if (++t->line >= A26_MAX_LINES) {
		// No VSYNC in sight: the television would roll, and the frame ends here
		frameEnd(a);
	}
}

// The sound circuit's two phases, twice a line
static void sound(struct A26* a, int hctr, uint32_t frameClock) {
	struct Tia* t = &a->tia;
	switch (hctr) {
	case 9:
	case 81:
		tiaSoundPhase0(&t->sound);
		break;
	case 37:
	case 149: {
		tiaSoundPhase1(&t->sound);
		int level = tiaSoundLevel(&t->sound) + a26CartSound(a, frameClock) * 600;
		if (level != t->soundLevel) {
			blipDelta2(&a->blip, frameClock, level - t->soundLevel, level - t->soundLevel);
			t->soundLevel = level;
		}
		break;
	}
	}
}

// Writes whose clock has come take effect
static void land(struct A26* a) {
	struct Tia* t = &a->tia;
	int kept = 0;
	int count = t->queued;
	for (int i = 0; i < count; i++) {
		if (t->queue[i].delay-- == 0) {
			delayed(a, t->queue[i].reg, t->queue[i].value);
		} else {
			t->queue[kept++] = t->queue[i];
		}
	}
	// Anything a delayed write pushed sits after count
	for (int i = count; i < t->queued; i++) {
		t->queue[kept++] = t->queue[i];
	}
	t->queued = kept;
}

// A clock, after the writes landing on it
static void tick(struct A26* a) {
	struct Tia* t = &a->tia;
	if (t->movement && !(t->hctr & 3)) {
		movementTick(t);
	}
	if (t->hblank) {
		playerOutput(t, 0);
		playerOutput(t, 1);
		switch (t->hctr) {
		case 0:
			t->extendedHblank = false;
			break;
		case TIA_HBLANK - 1:
			if (!t->extendedHblank) {
				t->hblank = false;
			}
			break;
		case TIA_HBLANK + 7:
			if (t->extendedHblank) {
				t->hblank = false;
			}
			break;
		}
		int x = t->hctr - TIA_HBLANK - t->hctrDelta;
		if (t->extendedHblank && x >= 0) {
			playfieldTick(t, x);
		}
		// The eight extra clocks of blanking after an HMOVE are black on screen
		if (x >= 0 && x < TIA_WIDTH && t->line < A26_MAX_LINES) {
			a->lines[t->line][x] = 0;
		}
	} else {
		int x = t->hctr - TIA_HBLANK - t->hctrDelta;
		playfieldTick(t, x);
		playerTick(t, 0);
		playerTick(t, 1);
		missileTick(t, 0, true);
		missileTick(t, 1, true);
		// A missile locked to its player follows the middle of the player's first copy
		for (int i = 0; i < 2; i++) {
			const struct TiaObject* p = &t->p[i];
			if (t->resmp[i] && p->rendering && p->sample == 4 && p->copy == 1) {
				static const uint8_t back[5] = { 0, 5, 9, 0, 12 };
				t->m[i].counter = (p->counter + TIA_WIDTH - back[p->divider]) % TIA_WIDTH;
			}
		}
		ballTick(t, true);
		if (x >= 0 && x < TIA_WIDTH && t->line < A26_MAX_LINES) {
			a->lines[t->line][x] = t->vblank ? 0 : pixel(t, onBits(t) | (x >= 80 ? ON_RIGHT : 0));
		}
	}
	if (!t->vblank) {
		collide(t);
	}
	sound(a, t->hctr, t->frameClock);
	t->clock++;
	t->frameClock++;
	if (++t->hctr >= TIA_LINE) {
		nextLine(a);
	}
}

// Clocks from each counter value to the next copy start, by NUSIZ's low bits (8: the ball)
static uint8_t startIn[9][TIA_WIDTH];

static void startTable(void) {
	for (int n = 0; n < 9; n++) {
		for (int c = 0; c < TIA_WIDTH; c++) {
			int k = 0;
			while (n < 8 ? !decode(n, (c + k) % TIA_WIDTH) : (c + k) % TIA_WIDTH != 156) {
				k++;
			}
			startIn[n][c] = k;
		}
	}
	for (unsigned on = 0; on < 64; on++) {
		collisionTable[on] = collisions(on);
	}
}

// The clocks before the first waiting write lands
static inline int queueClocks(const struct Tia* t) {
	int n = TIA_LINE;
	for (int i = 0; i < t->queued; i++) {
		n = t->queue[i].delay < n ? t->queue[i].delay : n;
	}
	return n;
}

// A stretch of clocks in which no waiting write landed
static inline void queueWait(struct Tia* t, int n) {
	for (int i = 0; i < t->queued; i++) {
		t->queue[i].delay = (int8_t) (t->queue[i].delay - n);
	}
}

// Blanking: nothing moves but on HMOVE's clocks (every fourth), so the objects' outputs and
// collisions stay as they are, up to those, the line's start, the sound's phases and blanking's end
static int blankClocks(const struct Tia* t, int clocks) {
	int h = t->hctr, end = h <= 9 ? 9 : h <= 37 ? 37 : TIA_HBLANK - 1;
	if (t->movement) {
		if (!(h & 3)) {
			return 0;
		}
		end = end < (h | 3) + 1 ? end : (h | 3) + 1;
	}
	if (!h || h >= end) {
		return 0;
	}
	return clocks < end - h ? clocks : end - h;
}

static void blank(struct A26* a, int n) {
	struct Tia* t = &a->tia;
	playerOutput(t, 0);
	playerOutput(t, 1);
	if (!t->vblank) {
		collide(t);
	}
	t->hctr += n;
	t->clock += n;
	t->frameClock += n;
}

// An idle object's clocks only move its counter
static inline void idle(struct TiaObject* o, int clocks) {
	int counter = o->counter + clocks;
	o->counter = counter >= TIA_WIDTH ? counter - TIA_WIDTH : counter;
}

// An object that doesn't start a copy in the stretch only counts through it
static inline bool idleSpan(struct TiaObject* o, int n, const uint8_t* startIn) {
	if (o->rendering || startIn[o->counter] < n) {
		return false;
	}
	idle(o, n);
	o->on = false;
	return true;
}

// Each object over a stretch of visible clocks, on its own: idle clocks are skipped up to its next
// start, and each clock it's on sets its bit in on[]
static bool playerSpan(struct Tia* t, int i, int n, uint8_t* on) {
	struct TiaObject o = t->p[i];
	uint8_t pattern = t->pattern[i];
	bool last = false, any = false;
	for (int k = 0; k < n;) {
		if (!o.rendering) {
			int start = startIn[o.decodes][o.counter];
			if (start >= n - k) {
				idle(&o, n - k);
				last = false;
				break;
			}
			idle(&o, start);
			k += start;
		}
		if (o.divider == 1 && o.dividerChange < 0) {
			// Normal width with no size change coming: until the next copy starts, the clocks only
			// shift the pattern out
			int m = startIn[o.decodes][o.counter], j = 0;
			m = m < n - k ? m : n - k;
			for (; j < m && o.rendering; j++) {
				last = o.render >= (int8_t) o.trip && (pattern >> o.sample & 1);
				any |= last;
				on[k + j] |= last ? (uint8_t) (ON_P0 << i) : 0;
				if (++o.render > 0) {
					o.sample++;
				}
				if (o.sample > 7) {
					o.rendering = false;
				}
			}
			if (j) {
				idle(&o, j);
				k += j;
				continue;
			}
		}
		last = playerStep(&o, pattern);
		any |= last;
		on[k++] |= last ? (uint8_t) (ON_P0 << i) : 0;
	}
	o.on = last;
	t->p[i] = o;
	return any;
}

static bool missileSpan(struct Tia* t, int i, int n, uint8_t* on) {
	struct TiaObject o = t->m[i];
	bool enabled = t->enam[i], last = false, any = false;
	for (int k = 0; k < n;) {
		if (!o.rendering) {
			int start = startIn[o.decodes][o.counter];
			if (start >= n - k) {
				idle(&o, n - k);
				last = false;
				break;
			}
			idle(&o, start);
			k += start;
		}
		if (!o.moving) {
			// Not moving: until the next copy starts, the clocks only run out its width
			int m = startIn[o.decodes][o.counter], j = 0;
			m = m < n - k ? m : n - k;
			for (; j < m && o.rendering; j++) {
				last = o.render >= 0 && enabled;
				any |= last;
				on[k + j] |= last ? (uint8_t) (ON_M0 << i) : 0;
				if (o.render == -1) {
					o.effectiveWidth = o.width;
				}
				if (++o.render >= (int8_t) o.width) {
					o.rendering = false;
				}
			}
			if (j) {
				idle(&o, j);
				k += j;
				continue;
			}
		}
		last = missileStep(&o, t->hctr + k, enabled, false, true);
		any |= last;
		on[k++] |= last ? (uint8_t) (ON_M0 << i) : 0;
	}
	o.on = last;
	t->m[i] = o;
	return any;
}

static bool ballSpan(struct Tia* t, int n, uint8_t* on) {
	struct TiaObject o = t->bl;
	bool enabled = t->vdelBl ? t->enablOld : t->enablNew, last = false, any = false;
	for (int k = 0; k < n;) {
		if (!o.rendering) {
			int start = startIn[8][o.counter];
			if (start >= n - k) {
				idle(&o, n - k);
				last = false;
				break;
			}
			idle(&o, start);
			k += start;
		}
		last = ballStep(&o, enabled, true);
		any |= last;
		on[k++] |= last ? ON_BL : 0;
	}
	o.on = last;
	t->bl = o;
	return any;
}

// The playfield's 40 columns, the right half's reflected or not
static uint64_t playfieldColumns(uint32_t pf, bool reflect) {
	uint32_t right = pf;
	if (reflect) {
		right = (right & 0x55555555) << 1 | (right >> 1 & 0x55555555);
		right = (right & 0x33333333) << 2 | (right >> 2 & 0x33333333);
		right = (right & 0x0F0F0F0F) << 4 | (right >> 4 & 0x0F0F0F0F);
		right = (right & 0x00FF00FF) << 8 | (right >> 8 & 0x00FF00FF);
		right = (right << 16 | right >> 16) >> 12;
	}
	return pf | (uint64_t) right << 20;
}

// Visible clocks with nothing moving, no missile locked to its player and no write landing: each
// object runs on its own, then the pixels and collisions come from what was on
static void draw(struct A26* a, int n) {
	struct Tia* t = &a->tia;
	uint8_t on[TIA_LINE];
	int x = t->hctr - TIA_HBLANK - t->hctrDelta;
	if (x >= 0 && x + n <= TIA_WIDTH) {
		// The playfield by columns: a column starts every fourth clock, the right half's with the
		// reflection latched at clock 79
		if ((x <= 79 && 79 < x + n) || !x) {
			t->pfReflectLatched = t->pfReflect;
		}
		uint64_t columns = playfieldColumns(t->pf, t->pfReflectLatched);
		int k = 0;
		for (; k < n && (x + k) & 3; k++) {
			on[k] = (uint8_t) ((t->pfOn ? ON_PF : 0) | (x + k >= 80 ? ON_RIGHT : 0));
		}
		for (; k + 4 <= n; k += 4) {
			uint8_t v = (uint8_t) ((columns >> ((x + k) >> 2) & 1) << 5 | (x + k >= 80 ? ON_RIGHT : 0));
			on[k] = on[k + 1] = on[k + 2] = on[k + 3] = v;
		}
		for (; k < n; k++) {
			on[k] = (uint8_t) ((columns >> ((x + k) >> 2) & 1) << 5 | (x + k >= 80 ? ON_RIGHT : 0));
		}
		if (((x + n - 1) & ~3) >= x) {
			t->pfOn = columns >> ((x + n - 1) >> 2) & 1;
		}
	} else {
		for (int k = 0; k < n; k++) {
			playfieldTick(t, x + k);
			on[k] = (uint8_t) ((t->pfOn ? ON_PF : 0) | (x + k >= 80 ? ON_RIGHT : 0));
		}
	}
	bool objects = false;
	for (int i = 0; i < 2; i++) {
		if (!idleSpan(&t->p[i], n, startIn[t->p[i].decodes])) {
			objects |= playerSpan(t, i, n, on);
		}
		if (!idleSpan(&t->m[i], n, startIn[t->m[i].decodes])) {
			objects |= missileSpan(t, i, n, on);
		}
	}
	if (!idleSpan(&t->bl, n, startIn[8])) {
		objects |= ballSpan(t, n, on);
	}
	int from = x < 0 ? -x : 0, to = TIA_WIDTH - x < n ? TIA_WIDTH - x : n;
	uint8_t* line = t->line < A26_MAX_LINES ? a->lines[t->line] : NULL;
	if (t->vblank) {
		for (int k = from; line && k < to; k++) {
			line[x + k] = 0;
		}
	} else {
		uint16_t c = 0;
		for (int k = 0; objects && k < n; k++) {
			c |= collisionTable[on[k] & 63];
		}
		t->collisions |= c;
		const uint8_t* table = pixels(t);
		for (int k = from; line && k < to; k++) {
			line[x + k] = table[on[k]];
		}
	}
	static const int phases[2] = { 81, 149 };
	for (int i = 0; i < 2; i++) {
		if (t->hctr <= phases[i] && phases[i] < t->hctr + n) {
			sound(a, phases[i], t->frameClock + (uint32_t) (phases[i] - t->hctr));
		}
	}
	t->hctr += n;
	t->clock += n;
	t->frameClock += n;
	if (t->hctr >= TIA_LINE) {
		nextLine(a);
	}
}

void tiaClocks(struct A26* a, int clocks) {
	struct Tia* t = &a->tia;
	while (clocks > 0) {
		// The writes landing on this clock first; the stretch then ends before the next one lands
		int landed = 0, n = clocks;
		if (t->queued) {
			if (!queueClocks(t)) {
				land(a);
				landed = 1;
			}
			if (t->queued) {
				int k = queueClocks(t) + landed;
				n = n < k ? n : k;
			}
		}
		if (t->hblank) {
			n = blankClocks(t, n);
			if (n) {
				blank(a, n);
			}
		} else if (!t->movement && !t->resmp[0] && !t->resmp[1]) {
			n = n < TIA_LINE - t->hctr ? n : TIA_LINE - t->hctr;
			draw(a, n);
		} else {
			n = 0;
		}
		if (!n) {
			tick(a);
			n = 1;
		}
		queueWait(t, n - landed);
		clocks -= n;
	}
}

static void frameEnd(struct A26* a) {
	struct Tia* t = &a->tia;
	a->lastLines = t->line;
	t->line = 0;
	a->frameDone = true;
}

// How long a paddle's capacitor takes to charge through its pot: up to 379 lines at full turn
static bool paddleCharged(const struct A26* a, int index) {
	const struct Tia* t = &a->tia;
	if (t->dump) {
		return false;
	}
	int port = index >> 1;
	if (a->swapPorts) {
		port ^= 1;
	}
	if (a->controller[index >> 1] != A26_PADDLES) {
		// A Genesis pad's C button and a keypad's rows pull these pins; nothing else does
		if (a->controller[index >> 1] == A26_GENESIS) {
			return !(index & 1) ? !(a->input.port[port].buttons & A26_FIRE_C) : true;
		}
		return true;
	}
	bool second = (index & 1) ^ a->swapPaddles;
	int turn = (second ? a->input.port[port].y : a->input.port[port].x) + 32768;
	uint64_t ohms = (uint64_t) (65535 - turn) * 1000000 / 65535 + 1800;
	uint64_t needed = (uint64_t) 379 * TIA_LINE * ohms / 1001800;
	return t->clock - t->chargeStart >= needed;
}

static bool fire(const struct A26* a, int index) {
	int port = a->swapPorts ? index ^ 1 : index;
	if (a->controller[index] == A26_PADDLES || a->controller[index] == A26_KEYPAD) {
		return false;
	}
	return a->input.port[port].buttons & A26_FIRE;
}

// A keypad's column pins: low when a key in a row the RIOT drives low is down
static bool keypadColumn(const struct A26* a, int index, int column) {
	int port = a->swapPorts ? index ^ 1 : index;
	uint8_t rows = riotPinsA(&a->riot) >> (index ? 0 : 4) & 15;
	uint32_t keys = a->input.port[port].buttons / A26_KEY;
	for (int row = 0; row < 4; row++) {
		if (!(rows >> row & 1) && (keys >> (row * 3 + column) & 1)) {
			return true;
		}
	}
	return false;
}

uint8_t tiaRead(struct A26* a, uint16_t address) {
	struct Tia* t = &a->tia;
	uint16_t c = t->collisions;
	uint8_t v = 0;
	switch (address & 15) {
	case 0:
		v = (c & CX_M0P1 ? 0x80 : 0) | (c & CX_M0P0 ? 0x40 : 0);
		break;
	case 1:
		v = (c & CX_M1P0 ? 0x80 : 0) | (c & CX_M1P1 ? 0x40 : 0);
		break;
	case 2:
		v = (c & CX_P0PF ? 0x80 : 0) | (c & CX_P0BL ? 0x40 : 0);
		break;
	case 3:
		v = (c & CX_P1PF ? 0x80 : 0) | (c & CX_P1BL ? 0x40 : 0);
		break;
	case 4:
		v = (c & CX_M0PF ? 0x80 : 0) | (c & CX_M0BL ? 0x40 : 0);
		break;
	case 5:
		v = (c & CX_M1PF ? 0x80 : 0) | (c & CX_M1BL ? 0x40 : 0);
		break;
	case 6:
		v = c & CX_BLPF ? 0x80 : 0;
		break;
	case 7:
		v = (c & CX_P0P1 ? 0x80 : 0) | (c & CX_M0M1 ? 0x40 : 0);
		break;
	case 8:
	case 9:
	case 10:
	case 11: {
		int index = (address & 15) - 8;
		if (a->controller[index >> 1] == A26_KEYPAD) {
			v = keypadColumn(a, index >> 1, index & 1) ? 0 : 0x80;
		} else {
			v = paddleCharged(a, index) ? 0x80 : 0;
		}
		break;
	}
	case 12:
	case 13: {
		int index = (address & 15) - 12;
		bool high;
		if (a->controller[index] == A26_KEYPAD) {
			high = !keypadColumn(a, index, 2);
		} else {
			high = !fire(a, index);
		}
		if (t->latch) {
			t->latched[index] &= high;
			high = t->latched[index];
		}
		v = high ? 0x80 : 0;
		break;
	}
	}
	// Only the top two bits are driven; the rest are what the bus last held
	return v | (a->bus & 0x3F);
}

static uint8_t resetCounter(const struct Tia* t) {
	return t->hblank ? (t->hctr >= 73 ? 158 : 159) : 157;
}

static void nusizPlayer(struct Tia* t, int i, uint8_t value) {
	struct TiaObject* o = &t->p[i];
	uint8_t old = o->decodes;
	o->decodes = value & 7;
	o->dividerPending = o->decodes == 5 ? 2 : o->decodes == 7 ? 4 : 1;
	// A copy whose start the counter has just passed still starts under the new setting
	uint8_t previous = (o->counter + TIA_WIDTH - 1) % TIA_WIDTH;
	uint8_t copy = decode(o->decodes, previous);
	if (!o->rendering && copy) {
		o->rendering = true;
		o->sample = 0;
		o->render = PLAYER_LATENCY;
		o->copy = copy;
	}
	// And one that has only just started under the old setting is dropped if the new has none
	if (o->decodes != old && o->rendering && o->render - PLAYER_LATENCY < 2
		&& !decode(o->decodes, (o->counter - o->render + PLAYER_LATENCY + TIA_WIDTH - 1) % TIA_WIDTH)) {
		o->rendering = false;
	}
	if (o->dividerPending == o->divider) {
		return;
	}
	if (!o->rendering) {
		setDivider(o, o->dividerPending);
		return;
	}
	// A size change while a copy is being drawn takes hold at the pixel clock the old size is on
	int delta = o->render - PLAYER_LATENCY;
	bool hblank = t->hblank;
	if (o->divider == 1) {
		if (delta < (hblank ? 4 : 3)) {
			setDivider(o, o->dividerPending);
		} else {
			o->dividerChange = hblank ? (delta < 5 ? 1 : 0) : 1;
		}
	} else if (o->dividerPending == 1) {
		if (delta < (hblank ? 4 : 3)) {
			setDivider(o, o->dividerPending);
		} else if (delta < (hblank ? 6 : 5)) {
			setDivider(o, o->dividerPending);
			o->render--;
		} else {
			o->dividerChange = hblank ? 0 : 1;
		}
	} else if (o->render < 1 || (hblank && o->render % o->divider == 1)) {
		setDivider(o, o->dividerPending);
	} else {
		o->dividerChange = o->divider - (o->render - 1) % o->divider;
	}
}

void tiaWrite(struct A26* a, uint16_t address, uint8_t value) {
	struct Tia* t = &a->tia;
	static const uint8_t widths[4] = { 1, 2, 4, 8 };
	uint8_t reg = address & 0x3F;
	switch (reg) {
	case VSYNC:
		// A television takes VSYNC as the start of a frame once it has lasted two scan lines; a
		// shorter pulse leaves it running on (see nextLine)
#ifdef TIA_DEBUG
		fprintf(stderr, "VSYNC %d at line %d h%d\n", value & 2, t->line, t->hctr);
#endif
		t->vsync = value & 2;
		t->vsyncLines = 0;
		break;
	case VBLANK:
		if ((value & 0x80) && !t->dump) {
			t->dump = true;
		} else if (!(value & 0x80) && t->dump) {
			t->dump = false;
			t->chargeStart = t->clock;
		}
		if ((value & 0x40) && !t->latch) {
			t->latched[0] = t->latched[1] = true;
		}
		t->latch = value & 0x40;
		push(t, VBLANK, value, 1);
		break;
	case WSYNC:
		a->wsync = true;
		break;
	case RSYNC:
		{
			// The horizontal counter restarts three clocks before the end of a line
			t->hctrDelta = TIA_LINE - 3 - t->hctr;
			if (t->line < A26_MAX_LINES) {
				int x = t->hctr > TIA_HBLANK ? t->hctr - TIA_HBLANK : 0;
				memset(a->lines[t->line] + x, 0, TIA_WIDTH - x);
			}
			t->hctr = TIA_LINE - 3;
		}
		break;
	case NUSIZ0:
	case NUSIZ1: {
		int i = reg - NUSIZ0;
		struct TiaObject* m = &t->m[i];
		m->decodes = value & 7;
		m->width = widths[value >> 4 & 3];
		if (m->rendering && m->render >= (int8_t) m->width) {
			m->rendering = false;
		}
		nusizPlayer(t, i, value);
		break;
	}
	case COLUP0:
	case COLUP1:
		t->colup[reg - COLUP0] = value & 0xFE;
		break;
	case COLUPF:
		t->colupf = value & 0xFE;
		break;
	case COLUBK:
		t->colubk = value & 0xFE;
		break;
	case CTRLPF:
		t->pfReflect = value & 1;
		t->score = value & 2;
		t->pfPriority = value & 4;
		t->bl.width = widths[value >> 4 & 3];
		break;
	case REFP0:
	case REFP1:
		push(t, reg, value, 1);
		break;
	case PF0:
	case PF1:
	case PF2:
		push(t, reg, value, 2);
		break;
	case RESP0:
	case RESP1: {
		struct TiaObject* o = &t->p[reg - RESP0];
		uint8_t counter = resetCounter(t);
		o->counter = counter;
		// A copy about to start is pushed back by the reset
		if (o->rendering && o->render - PLAYER_LATENCY < 4) {
			o->render = PLAYER_LATENCY + (counter - 157);
		}
		break;
	}
	case RESM0:
	case RESM1: {
		struct TiaObject* o = &t->m[reg - RESM0];
		uint8_t counter = resetCounter(t);
		o->counter = counter;
		if (o->rendering) {
			if (o->render < 0) {
				o->render = MISSILE_LATENCY + (counter - 157);
			} else if (o->width == 8) {
				o->render = (counter - 157) + (o->render >= 4 ? 4 : 0);
			} else if (o->width == 4) {
				o->render = counter - 157;
			} else if (o->width == 2) {
				if (t->hblank) {
					o->rendering = o->render > 1;
				} else if (o->render == 0) {
					o->render++;
				}
			} else if (t->hblank) {
				o->rendering = o->render > 0;
			}
		}
		break;
	}
	case RESBL: {
		uint8_t counter = resetCounter(t);
		t->bl.counter = counter;
		t->bl.rendering = true;
		t->bl.render = MISSILE_LATENCY + (counter - 157);
		break;
	}
	case AUDC0:
	case AUDC1:
		t->sound.channel[reg - AUDC0].audc = value & 15;
		break;
	case AUDF0:
	case AUDF1:
		t->sound.channel[reg - AUDF0].audf = value & 31;
		break;
	case AUDV0:
	case AUDV1:
		t->sound.channel[reg - AUDV0].audv = value & 15;
		break;
	case GRP0:
		push(t, GRP0, value, 1);
		push(t, SHUFFLE_P1, 0, 1);
		break;
	case GRP1:
		push(t, GRP1, value, 1);
		push(t, SHUFFLE_P0, 0, 1);
		push(t, SHUFFLE_BL, 0, 1);
		break;
	case ENAM0:
	case ENAM1:
	case ENABL:
		push(t, reg, value, 1);
		break;
	case HMP0:
	case HMP1:
	case HMM0:
	case HMM1:
	case HMBL:
	case HMCLR:
		push(t, reg, value, 2);
		break;
	case VDELP0:
	case VDELP1:
		t->vdel[reg - VDELP0] = value & 1;
		updatePattern(t, reg - VDELP0);
		break;
	case VDELBL:
		t->vdelBl = value & 1;
		break;
	case RESMP0:
	case RESMP1:
		t->resmp[reg - RESMP0] = value & 2;
		break;
	case HMOVE:
		push(t, HMOVE, value, 6);
		break;
	case CXCLR:
		t->collisions = 0;
		break;
	}
}

void tiaReset(struct A26* a) {
	struct Tia* t = &a->tia;
	memset(t, 0, sizeof(*t));
	t->hblank = true;
	if (!startIn[0][0]) {
		startTable();
	}
	for (int i = 0; i < 2; i++) {
		setDivider(&t->p[i], 1);
		t->p[i].dividerPending = 1;
		t->p[i].dividerChange = -1;
		t->p[i].hmClocks = t->m[i].hmClocks = 8;
		t->m[i].width = 1;
	}
	t->bl.width = 1;
	t->bl.hmClocks = 8;
	tiaSoundReset(&t->sound);
}

void tiaLoaded(struct Tia* t) {
	STATE_WITHIN(t->hctr, 0, TIA_LINE - 1);
	STATE_WITHIN(t->hctrDelta, 0, TIA_LINE);
	STATE_WITHIN(t->line, 0, A26_MAX_LINES);
	struct TiaObject* const objects[5] = { &t->p[0], &t->p[1], &t->m[0], &t->m[1], &t->bl };
	for (int i = 0; i < 5; i++) {
		struct TiaObject* o = objects[i];
		// A player's pixels are one, two or four clocks wide (the others' divider is unused); a
		// missile or the ball up to eight
		STATE_BELOW(o->counter, TIA_WIDTH);
		STATE_BELOW(o->lastMove, TIA_WIDTH);
		o->decodes &= 7;
		STATE_BELOW(o->sample, 9);
		if (i < 2 && o->divider != 1 && o->divider != 2 && o->divider != 4) {
			o->divider = 1;
		}
		if (i < 2 && o->dividerPending != 1 && o->dividerPending != 2 && o->dividerPending != 4) {
			o->dividerPending = 1;
		}
		o->trip &= 1;
		STATE_BELOW(o->width, 9);
		STATE_BELOW(o->effectiveWidth, 9);
		o->hmClocks &= 15;
		STATE_BOOL(o->rendering);
		STATE_BOOL(o->moving);
		STATE_BOOL(o->on);
	}
	STATE_WITHIN(t->queued, 0, 16);
	for (int i = 0; i < t->queued; i++) {
		STATE_WITHIN(t->queue[i].delay, 0, 15);
	}
	STATE_WITHIN(t->soundLevel, 0, 30000);
	bool* const flags[] = { &t->hblank, &t->extendedHblank, &t->movement, &t->vdel[0], &t->vdel[1], &t->reflect[0],
		&t->reflect[1], &t->enam[0], &t->enam[1], &t->resmp[0], &t->resmp[1], &t->enablNew, &t->enablOld, &t->vdelBl,
		&t->pfReflect, &t->pfReflectLatched, &t->pfOn, &t->score, &t->pfPriority, &t->vsync, &t->vblank, &t->dump,
		&t->latch, &t->latched[0], &t->latched[1] };
	for (unsigned i = 0; i < sizeof(flags) / sizeof(flags[0]); i++) {
		STATE_BOOL(*flags[i]);
	}
	tiaSoundLoaded(&t->sound);
}
