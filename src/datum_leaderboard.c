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

#include <errno.h>
#include <fcntl.h>
#include <jansson.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "datum_leaderboard.h"
#include "datum_logger.h"
#include "datum_utils.h"

static pthread_mutex_t leaderboard_lock = PTHREAD_MUTEX_INITIALIZER;
// Kept sorted, best share first.
static T_DATUM_LEADERBOARD_ENTRY leaderboard[DATUM_LEADERBOARD_MAX_ENTRIES];
static size_t leaderboard_count = 0;
static bool leaderboard_dirty = false;
// The last save failed; repeats are logged at DEBUG only (guarded by leaderboard_save_lock)
static bool leaderboard_save_failing = false;

// Lowest difficulty that can still place: 0 until the table is full, then the
// last entry's. Read without the lock so most shares skip it; rechecked under it.
static _Atomic double leaderboard_threshold = 0.0;

// serialises writers of the file
static pthread_mutex_t leaderboard_save_lock = PTHREAD_MUTEX_INITIALIZER;
static char leaderboard_path[1024];

bitcoin_difficulty_typ datum_share_hash_difficulty(const unsigned char * const hash_le) {
	// double, not long double: this runs for every accepted share, long double is
	// software-emulated on some targets (aarch64), and double is ample for ranking
	double h = 0.0;
	for (int i = 31; i >= 0; --i) {
		h = h * 256.0 + hash_le[i];
	}
	if (h < 1.0) h = 1.0;
	return ldexp(1.0, 256) / h;
}

// Caller holds leaderboard_lock.
static void leaderboard_update_threshold_locked(void) {
	atomic_store_explicit(&leaderboard_threshold,
		(leaderboard_count < DATUM_LEADERBOARD_MAX_ENTRIES) ? 0.0 : (double)leaderboard[leaderboard_count - 1].diff,
		memory_order_relaxed);
}

// Place an entry by difficulty; an equal share ranks below those already there,
// so the earlier one keeps its place. Caller holds leaderboard_lock.
static bool leaderboard_insert_locked(const T_DATUM_LEADERBOARD_ENTRY * const src) {
	size_t pos = leaderboard_count;
	while (pos > 0 && src->diff > leaderboard[pos - 1].diff) --pos;
	if (pos >= DATUM_LEADERBOARD_MAX_ENTRIES) return false;
	
	// when full, the lowest entry falls off
	const size_t n = (leaderboard_count < DATUM_LEADERBOARD_MAX_ENTRIES) ? leaderboard_count + 1 : DATUM_LEADERBOARD_MAX_ENTRIES;
	memmove(&leaderboard[pos + 1], &leaderboard[pos], (n - 1 - pos) * sizeof(leaderboard[0]));
	leaderboard[pos] = *src;
	leaderboard_count = n;
	leaderboard_update_threshold_locked();
	return true;
}

// Drop an incomplete UTF-8 character left at the end of a name that was cut off,
// which the JSON file could not store.
static void leaderboard_trim_partial_utf8(char * const s) {
	const size_t len = strlen(s);
	size_t start = len;
	while (start > 0 && ((unsigned char)s[start - 1] & 0xC0) == 0x80) --start; // continuation bytes
	if (start == 0) return;
	--start; // the character's first byte
	const unsigned char c = (unsigned char)s[start];
	const size_t need = (c < 0x80) ? 1 : ((c & 0xE0) == 0xC0) ? 2 : ((c & 0xF0) == 0xE0) ? 3 : ((c & 0xF8) == 0xF0) ? 4 : 0;
	if (len - start < need || need == 0) s[start] = 0;
}

static T_DATUM_LEADERBOARD_ENTRY leaderboard_entry(const char * const worker, const bitcoin_difficulty_typ diff, const uint64_t block_height, const uint64_t tsms) {
	T_DATUM_LEADERBOARD_ENTRY e = { .diff = diff, .tsms = tsms, .block_height = block_height };
	strncpy(e.worker, worker, sizeof(e.worker) - 1);
	leaderboard_trim_partial_utf8(e.worker);
	return e;
}

bool datum_leaderboard_submit(const char * const worker, const bitcoin_difficulty_typ diff, const uint64_t block_height, const uint64_t tsms) {
	if (!worker || !(diff > 0)) return false;
	// fast path: cannot place
	if (diff <= (bitcoin_difficulty_typ)atomic_load_explicit(&leaderboard_threshold, memory_order_relaxed)) return false;
	
	const T_DATUM_LEADERBOARD_ENTRY e = leaderboard_entry(worker, diff, block_height, tsms);
	pthread_mutex_lock(&leaderboard_lock);
	const bool changed = leaderboard_insert_locked(&e);
	if (changed) leaderboard_dirty = true;
	pthread_mutex_unlock(&leaderboard_lock);
	return changed;
}

size_t datum_leaderboard_snapshot(T_DATUM_LEADERBOARD_ENTRY * const out, const size_t max) {
	if (!out || !max) return 0;
	pthread_mutex_lock(&leaderboard_lock);
	const size_t n = (leaderboard_count < max) ? leaderboard_count : max;
	memcpy(out, leaderboard, n * sizeof(*out));
	pthread_mutex_unlock(&leaderboard_lock);
	return n;
}

void datum_leaderboard_reset(void) {
	pthread_mutex_lock(&leaderboard_lock);
	leaderboard_count = 0;
	leaderboard_dirty = false;
	leaderboard_update_threshold_locked();
	pthread_mutex_unlock(&leaderboard_lock);
}

// Reads a number field, falling back to the name an earlier file format used.
static json_t *leaderboard_json_field(json_t * const item, const char * const key, const char * const old_key) {
	json_t * const v = json_object_get(item, key);
	return v ? v : json_object_get(item, old_key);
}

int datum_leaderboard_load(const char * const path) {
	if (!path || !path[0]) return 0;
	
	FILE * const f = fopen(path, "r");
	if (!f) {
		if (errno == ENOENT) return 0;
		DLOG_ERROR("Could not open leaderboard file %s: %s", path, strerror(errno));
		return -1;
	}
	json_error_t err;
	json_t * const root = json_loadf(f, 0, &err);
	fclose(f);
	
	json_t * const entries = root ? json_object_get(root, "entries") : NULL;
	if (!json_is_array(entries)) {
		char bad[sizeof(leaderboard_path) + 16];
		snprintf(bad, sizeof(bad), "%s.corrupt", path);
		if (root) {
			DLOG_ERROR("Leaderboard file %s has no entries list; moving it to %s", path, bad);
		} else {
			DLOG_ERROR("Could not parse leaderboard file %s (line %d: %s); moving it to %s", path, err.line, err.text, bad);
		}
		if (rename(path, bad)) {
			DLOG_ERROR("Could not move %s to %s: %s", path, bad, strerror(errno));
		}
		json_decref(root);
		return -1;
	}
	
	size_t index, skipped = 0;
	json_t *item;
	pthread_mutex_lock(&leaderboard_lock);
	json_array_foreach(entries, index, item) {
		const char * const worker = json_string_value(json_object_get(item, "worker"));
		json_t * const jdiff = leaderboard_json_field(item, "diff", "best_diff");
		const double diff = json_number_value(jdiff);
		if (!worker || !worker[0] || !json_is_number(jdiff) || !isfinite(diff) || !(diff > 0)) {
			++skipped;
			continue;
		}
		const T_DATUM_LEADERBOARD_ENTRY e = leaderboard_entry(worker, diff,
			(uint64_t)json_integer_value(json_object_get(item, "block_height")),
			(uint64_t)json_integer_value(leaderboard_json_field(item, "tsms", "best_tsms")));
		leaderboard_insert_locked(&e);
	}
	const size_t n = leaderboard_count;
	pthread_mutex_unlock(&leaderboard_lock);
	json_decref(root);
	
	if (skipped) {
		DLOG_WARN("Skipped %zu invalid entr%s in leaderboard file %s", skipped, (skipped == 1) ? "y" : "ies", path);
	}
	DLOG_INFO("Loaded %zu leaderboard share%s from %s", n, (n == 1) ? "" : "s", path);
	return 1;
}

// Caller holds leaderboard_save_lock.
static bool leaderboard_write(const char * const path, const T_DATUM_LEADERBOARD_ENTRY * const entries, const size_t n) {
	json_t * const root = json_object();
	json_t * const arr = json_array();
	if (!root || !arr) {
		json_decref(root);
		json_decref(arr);
		return false;
	}
	json_object_set_new(root, "version", json_integer(2));
	json_object_set_new(root, "entries", arr);
	for (size_t i = 0; i < n; ++i) {
		json_t * const o = json_object();
		json_object_set_new(o, "worker", json_string(entries[i].worker));
		json_object_set_new(o, "diff", json_real((double)entries[i].diff));
		json_object_set_new(o, "tsms", json_integer((json_int_t)entries[i].tsms));
		json_object_set_new(o, "block_height", json_integer((json_int_t)entries[i].block_height));
		json_array_append_new(arr, o);
	}
	
	// after the first failure in a row, repeats only go to DEBUG
	const int level = leaderboard_save_failing ? DLOG_LEVEL_DEBUG : DLOG_LEVEL_ERROR;
	
	// Write <file>.new, flush it to disk, then rename it over the old file and flush
	// the directory, so a crash or power cut leaves either the old file or the new one.
	char tmp[sizeof(leaderboard_path) + 8];
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	FILE * const f = fopen(tmp, "w");
	bool ok = f && !json_dumpf(root, f, JSON_INDENT(1));
	json_decref(root);
	if (f) {
		ok = !fflush(f) && !fsync(fileno(f)) && ok;
		ok = !fclose(f) && ok;
	}
	if (!ok) {
		DLOG(level, "Could not write leaderboard file %s: %s", tmp, strerror(errno));
		if (f) unlink(tmp);
		return false;
	}
	if (rename(tmp, path)) {
		DLOG(level, "Could not move %s to %s: %s", tmp, path, strerror(errno));
		unlink(tmp);
		return false;
	}
	
	char dir[sizeof(leaderboard_path)];
	const char * const slash = strrchr(path, '/');
	if (!slash) {
		snprintf(dir, sizeof(dir), ".");
	} else {
		snprintf(dir, sizeof(dir), "%.*s", (slash == path) ? 1 : (int)(slash - path), path);
	}
	const int dfd = open(dir, O_RDONLY | O_DIRECTORY);
	if (dfd >= 0) {
		fsync(dfd); // best effort: the new file is already in place
		close(dfd);
	}
	return true;
}

bool datum_leaderboard_save(const char * const path) {
	if (!path || !path[0]) return false;
	
	T_DATUM_LEADERBOARD_ENTRY entries[DATUM_LEADERBOARD_MAX_ENTRIES];
	
	pthread_mutex_lock(&leaderboard_save_lock);
	
	pthread_mutex_lock(&leaderboard_lock);
	const size_t n = leaderboard_count;
	memcpy(entries, leaderboard, n * sizeof(*entries));
	leaderboard_dirty = false;
	pthread_mutex_unlock(&leaderboard_lock);
	
	const bool ok = leaderboard_write(path, entries, n);
	if (!ok) {
		// try again next time, but only report the first failure in a row
		if (!leaderboard_save_failing) {
			DLOG_ERROR("The leaderboard will not be kept across restarts until %s can be written. Set api.leaderboard_file to a writable path, or blank to disable it. Retrying quietly.", path);
			leaderboard_save_failing = true;
		}
		pthread_mutex_lock(&leaderboard_lock);
		leaderboard_dirty = true;
		pthread_mutex_unlock(&leaderboard_lock);
	} else if (leaderboard_save_failing) {
		DLOG_INFO("Leaderboard file %s saved again", path);
		leaderboard_save_failing = false;
	}
	
	pthread_mutex_unlock(&leaderboard_save_lock);
	return ok;
}

void datum_leaderboard_clear(void) {
	datum_leaderboard_reset();
	DLOG_INFO("Leaderboard reset from the dashboard");
	// save now, so the old shares don't come back on the next start (a failed save retries later)
	if (leaderboard_path[0]) datum_leaderboard_save(leaderboard_path);
}

void datum_leaderboard_save_if_dirty(void) {
	if (!leaderboard_path[0]) return;
	pthread_mutex_lock(&leaderboard_lock);
	const bool dirty = leaderboard_dirty;
	pthread_mutex_unlock(&leaderboard_lock);
	if (dirty) datum_leaderboard_save(leaderboard_path);
}

void datum_leaderboard_init(const char * const configured_file, const char * const config_filename) {
	leaderboard_path[0] = 0;
	if (!configured_file || !configured_file[0]) {
		DLOG_INFO("Leaderboard file disabled; the leaderboard will not be kept across restarts");
		return;
	}
	
	int len;
	const char * const slash = config_filename ? strrchr(config_filename, '/') : NULL;
	if (configured_file[0] == '/' || !slash) {
		len = snprintf(leaderboard_path, sizeof(leaderboard_path), "%s", configured_file);
	} else {
		len = snprintf(leaderboard_path, sizeof(leaderboard_path), "%.*s/%s", (int)(slash - config_filename), config_filename, configured_file);
	}
	if (len < 0 || (size_t)len >= sizeof(leaderboard_path)) {
		DLOG_ERROR("Leaderboard file path is too long; the leaderboard will not be kept across restarts");
		leaderboard_path[0] = 0;
		return;
	}
	
	const int rv = datum_leaderboard_load(leaderboard_path);
	if (rv == 0) {
		DLOG_INFO("No leaderboard file at %s yet; starting a new leaderboard", leaderboard_path);
	} else if (rv < 0 && access(leaderboard_path, F_OK) == 0) {
		// still there (not moved aside): don't replace shares we couldn't read
		DLOG_ERROR("Leaving %s untouched, and not saving the leaderboard until the gateway is restarted with it readable", leaderboard_path);
		leaderboard_path[0] = 0;
	}
}
