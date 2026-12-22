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

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <jansson.h>

#include "datum_logger.h"
#include "datum_share_log.h"
#include "datum_utils.h"

// Records held between writes (about one second's worth). Beyond this, they are dropped.
#define SHARE_LOG_QUEUE_MAX 8192
#define SHARE_LOG_WORKER_MAX 192
#define SHARE_LOG_NAME_FMT "shares-%04d-%02d-%02d.jsonl"
#define SHARE_LOG_NAME_LEN 23

typedef struct {
	char worker[SHARE_LOG_WORKER_MAX];
	double diff;
	uint64_t target_pdiff;
	uint64_t height;
	uint64_t tsms;
	datum_share_block_status block;
} T_SHARE_LOG_RECORD;

static char share_log_dir[1024];
static int share_log_keep_days;
static bool share_log_enabled = false;

// Shares are added to the active queue. The writer swaps queues, then works on the other
// one without holding share_log_queue_lock, so the disk never holds up a Stratum thread.
static pthread_mutex_t share_log_queue_lock = PTHREAD_MUTEX_INITIALIZER;
static T_SHARE_LOG_RECORD *share_log_queue[2];
static int share_log_active = 0;
static size_t share_log_queued = 0;
static uint64_t share_log_overflowed = 0;

// Everything below is guarded by share_log_write_lock
static pthread_mutex_t share_log_write_lock = PTHREAD_MUTEX_INITIALIZER;
static FILE *share_log_file = NULL;
static char share_log_file_name[32];
static uint64_t share_log_unwritten = 0;	// records lost since writing began to fail
static bool share_log_failing = false;

bitcoin_difficulty_typ datum_share_hash_difficulty(const unsigned char * const hash_le) {
	double h = 0.0;
	for (int i = 31; i >= 0; --i) {
		h = h * 256.0 + hash_le[i];
	}
	if (h < 1.0) h = 1.0;
	return ldexp(1.0, 256) / h;
}

bool datum_share_log_enabled(void) {
	return share_log_enabled;
}

// Copy a name, without leaving part of a UTF-8 character at the end if it has to be cut short
static void share_log_copy_worker(char * const out, const char * const worker) {
	size_t len = strnlen(worker, SHARE_LOG_WORKER_MAX);
	if (len >= SHARE_LOG_WORKER_MAX) {
		len = SHARE_LOG_WORKER_MAX - 1;
		while (len > 0 && ((unsigned char)worker[len] & 0xC0) == 0x80) --len;
	}
	memcpy(out, worker, len);
	out[len] = 0;
}

void datum_share_log_submit(const char * const worker, const unsigned char * const share_hash, const uint64_t target_pdiff, const uint64_t height, const uint64_t tsms, const datum_share_block_status block) {
	if (!share_log_enabled) return;
	
	T_SHARE_LOG_RECORD r = {
		.diff = datum_share_hash_difficulty(share_hash),
		.target_pdiff = target_pdiff,
		.height = height,
		.tsms = tsms,
		.block = block,
	};
	share_log_copy_worker(r.worker, worker);
	
	pthread_mutex_lock(&share_log_queue_lock);
	if (share_log_queued < SHARE_LOG_QUEUE_MAX) {
		share_log_queue[share_log_active][share_log_queued++] = r;
	} else {
		++share_log_overflowed;
	}
	pthread_mutex_unlock(&share_log_queue_lock);
}

static bool share_log_is_our_file(const char * const name) {
	static const char pattern[] = "shares-dddd-dd-dd.jsonl";
	_Static_assert(sizeof(pattern) == SHARE_LOG_NAME_LEN + 1, "share log name length mismatch");
	if (strlen(name) != SHARE_LOG_NAME_LEN) return false;
	for (size_t i = 0; i < SHARE_LOG_NAME_LEN; ++i) {
		if (pattern[i] == 'd' ? (name[i] < '0' || name[i] > '9') : (name[i] != pattern[i])) return false;
	}
	return true;
}

// Delete all but the newest daily files. Going by count rather than age means a clock
// that jumps ahead cannot wipe out the whole log.
static void share_log_prune(void) {
	if (share_log_keep_days <= 0) return;
	
	while (true) {
		DIR * const d = opendir(share_log_dir);
		if (!d) return;
		int count = 0;
		char oldest[SHARE_LOG_NAME_LEN + 1] = "";
		for (struct dirent *ent; (ent = readdir(d)) != NULL; ) {
			if (!share_log_is_our_file(ent->d_name)) continue;
			++count;
			if (!strcmp(ent->d_name, share_log_file_name)) continue; // in use
			if (!oldest[0] || strcmp(ent->d_name, oldest) < 0) memcpy(oldest, ent->d_name, sizeof(oldest));
		}
		closedir(d);
		if (count <= share_log_keep_days || !oldest[0]) return;
		
		char path[sizeof(share_log_dir) + 64];
		snprintf(path, sizeof(path), "%s/%s", share_log_dir, oldest);
		if (unlink(path)) {
			DLOG_WARN("Could not delete old share log %s: %s", path, strerror(errno));
			return;
		}
		DLOG_DEBUG("Deleted old share log %s", path);
	}
}

static bool share_log_close(void) {
	if (!share_log_file) return true;
	const bool ok = !fclose(share_log_file);
	share_log_file = NULL;
	share_log_file_name[0] = 0;
	return ok;
}

// Make sure the file for this record's (UTC) day is the one open
static bool share_log_open_for(const uint64_t tsms) {
	const time_t t = (time_t)(tsms / 1000);
	struct tm tm;
	if (!gmtime_r(&t, &tm)) return false;
	char name[64];
	snprintf(name, sizeof(name), SHARE_LOG_NAME_FMT, tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
	if (!share_log_is_our_file(name)) {
		errno = ERANGE;
		return false;
	}
	if (share_log_file && !strcmp(name, share_log_file_name)) return true;
	if (!share_log_close()) return false;
	
	if (mkdir(share_log_dir, 0755) && errno != EEXIST) return false;
	char path[sizeof(share_log_dir) + 64];
	snprintf(path, sizeof(path), "%s/%s", share_log_dir, name);
	share_log_file = fopen(path, "a+");
	if (!share_log_file) return false;
	memcpy(share_log_file_name, name, SHARE_LOG_NAME_LEN + 1);
	
	// If the last write was cut short, end that line so it can't spoil the next one
	if (!fseek(share_log_file, -1, SEEK_END)) {
		const int c = fgetc(share_log_file);
		fseek(share_log_file, 0, SEEK_END);
		if (c != '\n' && c != EOF) fputc('\n', share_log_file);
	}
	
	share_log_prune();
	return true;
}

static bool share_log_write_record(const T_SHARE_LOG_RECORD * const r) {
	json_t * const block = (r->block == DATUM_SHARE_BLOCK_UNKNOWN) ? json_null() : json_boolean(r->block == DATUM_SHARE_BLOCK_YES);
	json_t * const j = json_pack("{s:i, s:I, s:s, s:f, s:f, s:I, s:o}",
		"v", 1,
		"ts", (json_int_t)r->tsms,
		"worker", r->worker,
		"diff", r->diff,
		"target", (double)datum_pdiff_to_diff(r->target_pdiff),
		"height", (json_int_t)r->height,
		"block", block);
	if (!j) {
		errno = EINVAL;
		return false;
	}
	const bool ok = !json_dumpf(j, share_log_file, JSON_COMPACT | JSON_PRESERVE_ORDER) && fputc('\n', share_log_file) != EOF;
	json_decref(j);
	return ok;
}

void datum_share_log_flush(void) {
	if (!share_log_enabled) return;
	
	pthread_mutex_lock(&share_log_write_lock);
	
	pthread_mutex_lock(&share_log_queue_lock);
	const T_SHARE_LOG_RECORD * const records = share_log_queue[share_log_active];
	const size_t n = share_log_queued;
	const uint64_t overflowed = share_log_overflowed;
	share_log_active = !share_log_active;
	share_log_queued = 0;
	share_log_overflowed = 0;
	pthread_mutex_unlock(&share_log_queue_lock);
	
	if (overflowed) {
		DLOG_WARN("Share log could not keep up; %"PRIu64" shares were not logged", overflowed);
	}
	
	if (n) {
		bool ok = true;
		errno = 0;
		for (size_t i = 0; ok && i < n; ++i) {
			ok = share_log_open_for(records[i].tsms) && share_log_write_record(&records[i]);
		}
		if (ok) ok = !fflush(share_log_file);
		
		if (!ok) {
			const int err = errno;
			share_log_close(); // reopening next time repairs any partial line
			share_log_unwritten += n;
			if (!share_log_failing) {
				DLOG_ERROR("Could not write share log in %s: %s. Mining is not affected, but shares are not being logged. Retrying quietly.", share_log_dir, strerror(err));
				share_log_failing = true;
			}
		} else if (share_log_failing) {
			DLOG_WARN("Share log is working again; up to %"PRIu64" shares were not logged", share_log_unwritten);
			share_log_failing = false;
			share_log_unwritten = 0;
		}
	}
	
	pthread_mutex_unlock(&share_log_write_lock);
}

static void *share_log_thread(void * const ptr) {
	while (true) {
		sleep(1);
		datum_share_log_flush();
	}
	return NULL;
}

// Everything but the writer thread
static int share_log_setup(const char * const dir, const int keep_days) {
	const int len = snprintf(share_log_dir, sizeof(share_log_dir), "%s", dir);
	if (len < 0 || (size_t)len >= sizeof(share_log_dir)) return ENAMETOOLONG;
	share_log_keep_days = keep_days;
	for (int i = 0; i < 2; ++i) {
		if (!share_log_queue[i]) share_log_queue[i] = calloc(SHARE_LOG_QUEUE_MAX, sizeof(T_SHARE_LOG_RECORD));
		if (!share_log_queue[i]) return ENOMEM;
	}
	share_log_enabled = true;
	return 0;
}

int datum_share_log_init(const char * const dir, const int keep_days) {
	if (!dir || !dir[0]) return 0;
	
	int ret = share_log_setup(dir, keep_days);
	if (ret) return ret;
	
	pthread_t thread;
	ret = datum_thread_create(&thread, share_log_thread, NULL);
	if (ret) {
		share_log_enabled = false;
		return ret;
	}
	pthread_detach(thread);
	DLOG_INFO("Logging accepted shares to %s", share_log_dir);
	return 0;
}

static size_t share_log_test_read(const char * const dir, const char * const name, char * const out, const size_t out_sz) {
	char path[256];
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	FILE * const f = fopen(path, "r");
	if (!f) {
		out[0] = 0;
		return 0;
	}
	const size_t n = fread(out, 1, out_sz - 1, f);
	fclose(f);
	out[n] = 0;
	return n;
}

static void share_log_difficulty_tests(void) {
	unsigned char hash[32] = {0};
	hash[28] = 1; // 2^224
	datum_test(datum_share_hash_difficulty(hash) == datum_pdiff_to_diff(1));
	hash[28] = 0;
	hash[27] = 0x80; // half the hash is twice the difficulty
	datum_test(datum_share_hash_difficulty(hash) == datum_pdiff_to_diff(2));
	hash[27] = 0;
	datum_test(datum_share_hash_difficulty(hash) == ldexpl(1.0L, 256));
}

static void share_log_file_tests(void) {
	char dir[] = "/tmp/datum_share_log_test.XXXXXX";
	if (!datum_test(mkdtemp(dir) != NULL)) return;
	char logs[64], path[160];
	snprintf(logs, sizeof(logs), "%s/shares", dir);
	
	unsigned char hash[32] = {0};
	hash[27] = 0x80;
	static const uint64_t day1 = UINT64_C(1766361600000); // 2025-12-22 00:00:00 UTC
	static const uint64_t day_ms = 86400000;
	static char buf[0x4000];
	
	// Disabled: nothing happens
	datum_test(datum_share_log_init("", 7) == 0);
	datum_test(!datum_share_log_enabled());
	datum_share_log_submit("w", hash, 1, 1, day1, DATUM_SHARE_BLOCK_NO);
	datum_share_log_flush();
	
	datum_test(share_log_setup(logs, 2) == 0);
	datum_test(share_log_queued == 0);
	
	// Format, including names that need escaping
	datum_share_log_submit("addr.rig\"1\n", hash, 1, 928114, day1 + 123, DATUM_SHARE_BLOCK_NO);
	datum_share_log_submit("w", hash, 2, 5, day1 + 124, DATUM_SHARE_BLOCK_YES);
	datum_share_log_submit("w", hash, 2, 5, day1 + 125, DATUM_SHARE_BLOCK_UNKNOWN);
	datum_share_log_flush();
	share_log_test_read(logs, "shares-2025-12-22.jsonl", buf, sizeof(buf));
	datum_test(!strcmp(buf,
		"{\"v\":1,\"ts\":1766361600123,\"worker\":\"addr.rig\\\"1\\n\",\"diff\":8589934592.0,\"target\":4294967296.0,\"height\":928114,\"block\":false}\n"
		"{\"v\":1,\"ts\":1766361600124,\"worker\":\"w\",\"diff\":8589934592.0,\"target\":8589934592.0,\"height\":5,\"block\":true}\n"
		"{\"v\":1,\"ts\":1766361600125,\"worker\":\"w\",\"diff\":8589934592.0,\"target\":8589934592.0,\"height\":5,\"block\":null}\n"));
	
	// A new day starts a new file, and only the newest two are kept
	snprintf(path, sizeof(path), "%s/unrelated.txt", logs);
	FILE *f = fopen(path, "w");
	if (datum_test(f != NULL)) fclose(f);
	datum_share_log_submit("w", hash, 1, 1, day1 + day_ms - 1, DATUM_SHARE_BLOCK_NO);
	datum_share_log_submit("w", hash, 1, 1, day1 + day_ms, DATUM_SHARE_BLOCK_NO);
	datum_share_log_submit("w", hash, 1, 1, day1 + 2 * day_ms, DATUM_SHARE_BLOCK_NO);
	datum_share_log_flush();
	datum_test(share_log_test_read(logs, "shares-2025-12-22.jsonl", buf, sizeof(buf)) == 0);
	datum_test(share_log_test_read(logs, "shares-2025-12-23.jsonl", buf, sizeof(buf)) > 0);
	datum_test(share_log_test_read(logs, "shares-2025-12-24.jsonl", buf, sizeof(buf)) > 0);
	datum_test(access(path, F_OK) == 0);
	
	// A partial line left by an earlier failure is ended before anything is added
	share_log_close();
	snprintf(path, sizeof(path), "%s/shares-2025-12-24.jsonl", logs);
	f = fopen(path, "w");
	if (datum_test(f != NULL)) {
		fputs("{\"v\":1,\"ts", f);
		fclose(f);
	}
	datum_share_log_submit("w", hash, 1, 1, day1 + 2 * day_ms, DATUM_SHARE_BLOCK_NO);
	datum_share_log_flush();
	share_log_test_read(logs, "shares-2025-12-24.jsonl", buf, sizeof(buf));
	datum_test(!strncmp(buf, "{\"v\":1,\"ts\n{\"v\":1,\"ts\":", 23));
	
	// Long names are cut between characters, not inside one
	char longname[400], cut[SHARE_LOG_WORKER_MAX];
	memset(longname, 'a', sizeof(longname));
	memcpy(&longname[SHARE_LOG_WORKER_MAX - 2], "\xc3\xa9", 2);
	longname[sizeof(longname) - 1] = 0;
	share_log_copy_worker(cut, longname);
	datum_test(strlen(cut) == SHARE_LOG_WORKER_MAX - 2);
	
	// A full queue drops shares instead of blocking or overflowing
	for (int i = 0; i < SHARE_LOG_QUEUE_MAX + 3; ++i) {
		datum_share_log_submit("w", hash, 1, 1, day1 + 2 * day_ms, DATUM_SHARE_BLOCK_NO);
	}
	datum_test(share_log_queued == SHARE_LOG_QUEUE_MAX);
	datum_test(share_log_overflowed == 3);
	datum_share_log_flush();
	datum_test(share_log_queued == 0 && share_log_overflowed == 0);
	
	// Failure to write is survived, and logging resumes afterwards
	share_log_close();
	snprintf(share_log_dir, sizeof(share_log_dir), "%s/missing/shares", dir);
	datum_share_log_submit("w", hash, 1, 1, day1, DATUM_SHARE_BLOCK_NO);
	datum_share_log_flush();
	datum_test(share_log_failing && share_log_unwritten == 1);
	snprintf(share_log_dir, sizeof(share_log_dir), "%s", logs);
	datum_share_log_submit("w", hash, 1, 1, day1 + 2 * day_ms, DATUM_SHARE_BLOCK_NO);
	datum_share_log_flush();
	datum_test(!share_log_failing && share_log_unwritten == 0);
	
	// Clean up
	share_log_enabled = false;
	share_log_close();
	for (int i = 0; i < 2; ++i) {
		free(share_log_queue[i]);
		share_log_queue[i] = NULL;
	}
	static const char * const leftovers[] = {"shares-2025-12-23.jsonl", "shares-2025-12-24.jsonl", "unrelated.txt"};
	for (size_t i = 0; i < sizeof(leftovers) / sizeof(*leftovers); ++i) {
		snprintf(path, sizeof(path), "%s/%s", logs, leftovers[i]);
		unlink(path);
	}
	datum_test(rmdir(logs) == 0);
	datum_test(rmdir(dir) == 0);
}

void datum_share_log_tests(void) {
	share_log_difficulty_tests();
	share_log_file_tests();
}
