/*
 * x8h7_phase - implementation. See x8h7_phase.h for the model and why.
 *
 * SPDX-License-Identifier: MIT
 */

#include "x8h7_phase.h"

static void arm_header(const struct x8h7p *p, struct x8h7p_arm *arm)
{
	arm->offset = 0u;
	arm->len = X8H7_HDR_BYTES;
	arm->buf = p->active;
}

static void arm_payload(const struct x8h7p *p, struct x8h7p_arm *arm)
{
	arm->offset = X8H7_HDR_BYTES;
	arm->len = X8H7P_PAYLOAD_BYTES;
	arm->buf = p->active;
}

void x8h7p_init(struct x8h7p *p, struct x8h7p_arm *arm)
{
	if (p == NULL) {
		return;
	}
	p->phase = X8H7P_HEADER;
	p->active = 0u;
	p->ready = 0u;
	p->stats.exchanges = 0u;
	p->stats.resyncs = 0u;
	p->stats.short_header = 0u;
	p->stats.short_payload = 0u;
	p->stats.overruns = 0u;

	if (arm != NULL) {
		arm_header(p, arm);
	}
}

uint8_t x8h7p_build_target(const struct x8h7p *p)
{
	/* The set that is NOT being clocked. */
	return (p == NULL) ? 0u : (uint8_t)(p->active ^ 1u);
}

void x8h7p_buffer_ready(struct x8h7p *p)
{
	if (p != NULL) {
		p->ready = 1u;
	}
}

int x8h7p_phase_done(struct x8h7p *p, uint16_t moved, struct x8h7p_arm *arm)
{
	int completed = 0;

	if (p == NULL || arm == NULL) {
		return 0;
	}

	switch (p->phase) {
	case X8H7P_HEADER:
		if (moved < X8H7_HDR_BYTES) {
			/*
			 * The controller released slave-select before a whole
			 * header. There is nothing to act on and, more
			 * importantly, nothing to GUESS at: re-arm the header
			 * phase from offset zero so the next falling edge
			 * starts clean.
			 *
			 * This is the case the single-long-transfer design
			 * could not express, and the reason this file exists.
			 */
			p->stats.short_header++;
			p->stats.resyncs++;
			p->phase = X8H7P_HEADER;
			arm_header(p, arm);
			return 0;
		}

		/*
		 * A full header went both ways. The payload phase follows, at
		 * a length that needs no knowledge of what just arrived -
		 * which is what keeps this function out of the window.
		 */
		p->phase = X8H7P_PAYLOAD;
		arm_payload(p, arm);
		return 0;

	case X8H7P_PAYLOAD:
		if (moved < X8H7P_PAYLOAD_BYTES) {
			/*
			 * A short payload phase. The controller does this
			 * deliberately when it has nothing to send and read
			 * our header as zero-length, and accidentally when it
			 * rejected our header's checksum - in which case it
			 * skips the payload phase and sends another header
			 * instead.
			 *
			 * Both are handled the same way, because this side
			 * cannot tell them apart and does not need to: count
			 * it, take whatever arrived as the whole exchange, and
			 * go back to the header phase.
			 */
			p->stats.short_payload++;
			p->stats.resyncs++;
		}

		p->stats.exchanges++;
		completed = 1;
		p->phase = X8H7P_HEADER;

		/*
		 * SWAP ONLY IF THERE IS SOMETHING TO SWAP TO. If the protocol
		 * layer has not finished building the next superframe, the
		 * same buffer is armed again - the controller gets a repeat of
		 * what it already has, which is harmless because subframes are
		 * idempotent reads of a queue that has not moved.
		 *
		 * The alternative - arming the half-built set - would transmit
		 * a superframe whose header and body disagree, and the far end
		 * has no way to detect that: the only checksum in this
		 * protocol covers the length.
		 */
		if (p->ready) {
			p->active ^= 1u;
			p->ready = 0u;
		} else {
			p->stats.overruns++;
		}

		arm_header(p, arm);
		return completed;

	default:
		/* Unreachable, and if it happens, resynchronize rather than
		 * carry an impossible state forward. */
		p->stats.resyncs++;
		p->phase = X8H7P_HEADER;
		arm_header(p, arm);
		return 0;
	}
}
