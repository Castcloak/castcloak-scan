/* SPDX-License-Identifier: MIT
 *
 * Wire protocol between the streaming app and the scanner process.
 * One slot in shared memory. The app owns it in IDLE, the scanner in SUBMITTED, the app again in DONE. */
#pragma once
#include <stdint.h>

#define CLOAK_PROTOCOL_MAGIC 0x4B4F4C43u /* "CLOK" */
#define CLOAK_PROTOCOL_VERSION 2u
#define CLOAK_MAX_WIDTH 2560u
#define CLOAK_MAX_HEIGHT 1440u
#define CLOAK_REASON_SIZE 128

enum cloak_slot_state { CLOAK_SLOT_IDLE = 0, CLOAK_SLOT_SUBMITTED = 1, CLOAK_SLOT_DONE = 2 };

/* Zero is not a verdict, so untouched memory never reads as clean. */
enum cloak_verdict { CLOAK_VERDICT_NONE = 0, CLOAK_VERDICT_CLEAN = 1, CLOAK_VERDICT_DANGER = 2, CLOAK_VERDICT_ERROR = 3 };

struct cloak_shared {
	uint32_t magic;
	uint32_t version;
	volatile long state;
	uint32_t width;
	uint32_t height;
	uint32_t captures_windows; /* nonzero when a visible source captures windows, a game or a monitor */
	int32_t verdict;
	char reason[CLOAK_REASON_SIZE]; /* UTF-8. Names the rule that matched, never the matched text. */
	uint8_t pixels[CLOAK_MAX_WIDTH * CLOAK_MAX_HEIGHT * 4]; /* BGRA, tightly packed */
};
