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

#ifndef _DATUM_SHARE_LOGGER_H_
#define _DATUM_SHARE_LOGGER_H_

#include <stddef.h>
#include <stdint.h>

// Shares waiting to be written; more than this are dropped rather than holding up mining
#define DATUM_SHARE_LOGGER_MAX_QUEUED 16384
// The file is moved to <file>.1 (replacing the previous one) once it reaches this size
#define DATUM_SHARE_LOGGER_MAX_BYTES (10 * 1024 * 1024)

// Start logging accepted shares to path, one JSON object per line. Blank leaves it disabled.
void datum_share_logger_init(const char *path);

// Queue an accepted share for the log. Never waits for the disk. Does nothing when disabled.
void datum_share_logger_submit(const char *worker, const unsigned char *share_hash_le, uint64_t job_diff, uint64_t height, uint64_t tsms);

void datum_share_logger_tests(void);

#endif
