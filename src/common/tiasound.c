/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "tiasound.h"
#include "state.h"

#include <string.h>

void tiaSoundReset(struct TiaSound* s) {
	memset(s, 0, sizeof(*s));
}

static void phase0(struct TiaChannel* c) {
	if (c->enable) {
		c->noiseBit = c->noise & 1;
		switch (c->audc & 3) {
		case 2:
			c->hold = (c->noise & 0x1E) != 0x02;
			break;
		case 3:
			c->hold = !c->noiseBit;
			break;
		default:
			c->hold = false;
			break;
		}
		if (c->audc & 3) {
			c->noiseFeedback = ((c->noise >> 2 ^ c->noise) & 1) || !c->noise;
		} else {
			c->noiseFeedback = ((c->pulse ^ c->noise) & 1) || !(c->noise || c->pulse != 0x0A) || !(c->audc & 0x0C);
		}
	}
	c->enable = c->divider == c->audf;
	if (c->divider == c->audf || c->divider == 0x1F) {
		c->divider = 0;
	} else {
		c->divider++;
	}
}

static void phase1(struct TiaChannel* c) {
	if (!c->enable) {
		return;
	}
	bool feedback;
	switch (c->audc >> 2) {
	case 0:
		feedback = ((c->pulse >> 1 ^ c->pulse) & 1) && c->pulse != 0x0A && (c->audc & 3);
		break;
	case 1:
		feedback = !(c->pulse & 8);
		break;
	case 2:
		feedback = !c->noiseBit;
		break;
	default:
		feedback = !((c->pulse & 2) || !(c->pulse & 0x0E));
		break;
	}
	c->noise >>= 1;
	if (c->noiseFeedback) {
		c->noise |= 0x10;
	}
	if (!c->hold) {
		c->pulse = ~(c->pulse >> 1) & 7;
		if (feedback) {
			c->pulse |= 8;
		}
	}
}

void tiaSoundPhase0(struct TiaSound* s) {
	phase0(&s->channel[0]);
	phase0(&s->channel[1]);
}

void tiaSoundPhase1(struct TiaSound* s) {
	phase1(&s->channel[0]);
	phase1(&s->channel[1]);
}

int tiaSoundLevel(const struct TiaSound* s) {
	// The two channels' volume resistors feed one output, which saturates a little as they add
	int v = (s->channel[0].pulse & 1) * s->channel[0].audv + (s->channel[1].pulse & 1) * s->channel[1].audv;
	return v * 30000 / (30 + v);
}

void tiaSoundLoaded(struct TiaSound* s) {
	for (int i = 0; i < 2; i++) {
		struct TiaChannel* c = &s->channel[i];
		c->audc &= 0x0F;
		c->audf &= 0x1F;
		c->audv &= 0x0F;
		c->divider &= 0x1F;
		c->noise &= 0x1F;
		c->pulse &= 0x0F;
		STATE_BOOL(c->enable);
		STATE_BOOL(c->noiseFeedback);
		STATE_BOOL(c->noiseBit);
		STATE_BOOL(c->hold);
	}
}
