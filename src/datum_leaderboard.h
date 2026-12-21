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

#ifndef _DATUM_LEADERBOARD_H_
#define _DATUM_LEADERBOARD_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "datum_utils.h"

// The best accepted shares from any worker (a worker can hold several places).
// When the table is full, a better share displaces the lowest one.
#define DATUM_LEADERBOARD_MAX_ENTRIES 10
#define DATUM_LEADERBOARD_WORKER_MAX 192

typedef struct {
	char worker[DATUM_LEADERBOARD_WORKER_MAX];
	bitcoin_difficulty_typ diff;
	uint64_t tsms;
	uint64_t block_height;
} T_DATUM_LEADERBOARD_ENTRY;

// Difficulty of a share hash (32 bytes, least significant byte first),
// on the same scale as the dashboard's other difficulties: 2^256 / hash.
bitcoin_difficulty_typ datum_share_hash_difficulty(const unsigned char *hash_le);

// Record an accepted share. Thread-safe; shares that cannot place return
// without taking the lock. Returns true if the leaderboard changed.
bool datum_leaderboard_submit(const char *worker, bitcoin_difficulty_typ diff, uint64_t block_height, uint64_t tsms);

// Copy up to max entries into out, best share first. Thread-safe.
size_t datum_leaderboard_snapshot(T_DATUM_LEADERBOARD_ENTRY *out, size_t max);

// Empty the leaderboard in memory only (tests)
void datum_leaderboard_reset(void);
// Reset from the dashboard: empty it, and save the empty list right away
void datum_leaderboard_clear(void);

// Persistence. Saving happens off the share path: call save_if_dirty periodically.
// Work out the leaderboard file from the configured value (blank disables it;
// relative paths are relative to the config file's directory), then load it.
void datum_leaderboard_init(const char *configured_file, const char *config_filename);
// 1 = loaded, 0 = no file yet, -1 = unreadable (the bad file is moved aside to <file>.corrupt)
int datum_leaderboard_load(const char *path);
bool datum_leaderboard_save(const char *path);
// Save to the configured file if anything changed since the last save. Thread-safe.
void datum_leaderboard_save_if_dirty(void);

void datum_leaderboard_tests(void);

#endif
