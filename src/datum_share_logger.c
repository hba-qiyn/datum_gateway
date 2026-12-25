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

// Optional log of accepted shares for other software to read, one JSON object per line:
//   tsms      when the share was accepted (Unix time in milliseconds)
//   worker    username the miner authorized with
//   diff      difficulty the share achieved
//   job_diff  difficulty the share was required to meet
//   height    height of the block being worked on
// Both difficulties are in expected hashes, so job_diff summed over time is the hashrate.

#include <errno.h>
#include <jansson.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "datum_logger.h"
#include "datum_queue.h"
#include "datum_share_logger.h"
#include "datum_utils.h"

typedef struct {
	char worker[192];
	unsigned char hash_le[32];
	uint64_t job_diff;
	uint64_t height;
	uint64_t tsms;
} T_DATUM_SHARE_LOGGER_ENTRY;

DATUM_QUEUE share_log_queue;
static size_t share_log_queued = 0;
static uint64_t share_log_dropped = 0;

// Only used by the thread writing the log
static const char *share_log_path;
static FILE *share_log_batch;
static bool share_log_failing = false;

static double share_log_hash_difficulty(const unsigned char * const hash_le) {
	double h = 0.0;
	for (int i = 31; i >= 0; --i) {
		h = h * 256.0 + hash_le[i];
	}
	return ldexp(1.0, 256) / fmax(h, 1.0);
}

// Only formats to memory: the queue can hold up miners while this runs, so no file access here
static int share_log_format(void * const item) {
	const T_DATUM_SHARE_LOGGER_ENTRY * const e = item;
	
	// a long name may have been cut in the middle of a UTF-8 character
	size_t len = strlen(e->worker);
	json_t *worker;
	while (!(worker = json_stringn(e->worker, len)) && len) --len;
	
	json_t * const j = json_object();
	json_object_set_new(j, "tsms", json_integer((json_int_t)e->tsms));
	json_object_set_new(j, "worker", worker);
	json_object_set_new(j, "diff", json_real(share_log_hash_difficulty(e->hash_le)));
	json_object_set_new(j, "job_diff", json_real((double)datum_pdiff_to_diff(e->job_diff)));
	json_object_set_new(j, "height", json_integer((json_int_t)e->height));
	json_dumpf(j, share_log_batch, JSON_COMPACT | JSON_PRESERVE_ORDER);
	fputc('\n', share_log_batch);
	json_decref(j);
	
	__atomic_sub_fetch(&share_log_queued, 1, __ATOMIC_RELAXED);
	return 0;
}

static bool share_log_append(const char * const data, const size_t len) {
	FILE * const f = fopen(share_log_path, "a");
	if (!f) return false;
	bool ok = fwrite(data, 1, len, f) == len;
	const long size = ftell(f);
	ok = !fclose(f) && ok;
	
	if (ok && size >= DATUM_SHARE_LOGGER_MAX_BYTES) {
		char old[1024 + 2];
		snprintf(old, sizeof(old), "%s.1", share_log_path);
		ok = !rename(share_log_path, old);
	}
	return ok;
}

void datum_share_logger_write(void) {
	char *data = NULL;
	size_t len = 0;
	share_log_batch = open_memstream(&data, &len);
	if (!share_log_batch) return;
	const size_t n = datum_queue_process(&share_log_queue);
	fclose(share_log_batch);
	
	if (n) {
		const bool ok = share_log_append(data, len);
		if (!ok && !share_log_failing) {
			DLOG_ERROR("Could not write to share log %s: %s. Shares will be missing from it until this is fixed.", share_log_path, strerror(errno));
		} else if (ok && share_log_failing) {
			DLOG_INFO("Writing to share log %s again", share_log_path);
		}
		share_log_failing = !ok;
	}
	free(data);
	
	const uint64_t dropped = __atomic_exchange_n(&share_log_dropped, 0, __ATOMIC_RELAXED);
	if (dropped) {
		DLOG_WARN("Left %llu shares out of the share log because it could not keep up", (unsigned long long)dropped);
	}
}

static void *share_log_thread(void * const ptr) {
	while (1) {
		sleep(1);
		datum_share_logger_write();
	}
	return NULL;
}

bool datum_share_logger_prep(const char * const path) {
	share_log_path = path;
	return !datum_queue_prep(&share_log_queue, DATUM_SHARE_LOGGER_MAX_QUEUED, sizeof(T_DATUM_SHARE_LOGGER_ENTRY), share_log_format);
}

void datum_share_logger_init(const char * const path) {
	pthread_t thread;
	if (!path[0]) return;
	if (!datum_share_logger_prep(path)) return;
	if (datum_thread_create(&thread, share_log_thread, NULL)) {
		DLOG_ERROR("Could not start the share log thread; shares will not be logged");
		datum_queue_free(&share_log_queue);
		return;
	}
	DLOG_INFO("Logging accepted shares to %s", path);
}

void datum_share_logger_submit(const char * const worker, const unsigned char * const share_hash_le, const uint64_t job_diff, const uint64_t height, const uint64_t tsms) {
	if (!share_log_queue.initialized) return;
	
	if (__atomic_add_fetch(&share_log_queued, 1, __ATOMIC_RELAXED) > DATUM_SHARE_LOGGER_MAX_QUEUED) {
		__atomic_sub_fetch(&share_log_queued, 1, __ATOMIC_RELAXED);
		__atomic_add_fetch(&share_log_dropped, 1, __ATOMIC_RELAXED);
		return;
	}
	
	T_DATUM_SHARE_LOGGER_ENTRY e = { .job_diff = job_diff, .height = height, .tsms = tsms };
	strncpy(e.worker, worker, sizeof(e.worker) - 1);
	memcpy(e.hash_le, share_hash_le, sizeof(e.hash_le));
	if (datum_queue_add_item(&share_log_queue, &e)) {
		__atomic_sub_fetch(&share_log_queued, 1, __ATOMIC_RELAXED);
	}
}
