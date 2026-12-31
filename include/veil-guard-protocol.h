/* SPDX-License-Identifier: MIT
 *
 * Wire protocol between the streaming app and the scanner process.
 * One slot in shared memory. The app owns it in IDLE, the scanner in SUBMITTED, the app again in DONE. */
#pragma once
#include <stdint.h>

#define VEIL_PROTOCOL_MAGIC 0x4C494556u /* "VEIL" */
#define VEIL_PROTOCOL_VERSION 2u
#define VEIL_MAX_WIDTH 2560u
#define VEIL_MAX_HEIGHT 1440u
#define VEIL_REASON_SIZE 128

enum veil_slot_state { VEIL_SLOT_IDLE = 0, VEIL_SLOT_SUBMITTED = 1, VEIL_SLOT_DONE = 2 };

/* Zero is not a verdict, so untouched memory never reads as clean. */
enum veil_verdict { VEIL_VERDICT_NONE = 0, VEIL_VERDICT_CLEAN = 1, VEIL_VERDICT_DANGER = 2, VEIL_VERDICT_ERROR = 3 };

struct veil_shared {
	uint32_t magic;
	uint32_t version;
	volatile long state;
	uint32_t width;
	uint32_t height;
	uint32_t captures_windows; /* nonzero when a visible source captures windows, a game or a monitor */
	int32_t verdict;
	char reason[VEIL_REASON_SIZE]; /* UTF-8. Names the rule that matched, never the matched text. */
	uint8_t pixels[VEIL_MAX_WIDTH * VEIL_MAX_HEIGHT * 4]; /* BGRA, tightly packed */
};
