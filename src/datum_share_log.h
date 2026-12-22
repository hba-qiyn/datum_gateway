/*
 *
 * DATUM Gateway
 * Decentralized Alternative Templates for Universal Mining
 *
 * This file is part of CONVOY's Bitcoin mining decentralization
 * project, DATUM.
 *
 * https://convoy.xyz
 *
 * ---
 *
 * Copyright (c) 2026 individual contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 */

#ifndef _DATUM_SHARE_LOG_H_
#define _DATUM_SHARE_LOG_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "datum_utils.h"

// Optional log of accepted shares, one JSON object per line, for other programs to read.
// See doc/share_log.md for the format.

typedef enum {
	DATUM_SHARE_BLOCK_NO = 0,
	DATUM_SHARE_BLOCK_YES,
	DATUM_SHARE_BLOCK_UNKNOWN,	// anti-withholding work: only the pool can tell
} datum_share_block_status;

// Difficulty of a share hash (32 bytes, least significant byte first): 2^256 / hash
bitcoin_difficulty_typ datum_share_hash_difficulty(const unsigned char *hash_le);

// Start logging to dir (blank disables it), keeping the newest keep_days daily files (0 = all).
// Call before any shares are submitted. Returns 0 on success, or if disabled.
int datum_share_log_init(const char *dir, int keep_days);
bool datum_share_log_enabled(void);

// Queue an accepted share. Thread-safe, and never waits for the disk. No-op if disabled.
void datum_share_log_submit(const char *worker, const unsigned char *share_hash, uint64_t target_pdiff, uint64_t height, uint64_t tsms, datum_share_block_status block);

// Write out everything queued so far. Thread-safe.
void datum_share_log_flush(void);

void datum_share_log_tests(void);

#endif
