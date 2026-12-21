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

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "datum_leaderboard.h"
#include "datum_utils.h"

static void datum_leaderboard_difficulty_tests(void) {
	unsigned char hash[32];
	
	// Hash at the difficulty-1 share target (2^224) has difficulty 2^32,
	// which is how a pool difficulty of 1 is displayed (datum_pdiff_to_diff).
	memset(hash, 0, sizeof(hash));
	hash[28] = 1;
	datum_test(datum_share_hash_difficulty(hash) == datum_pdiff_to_diff(1));
	
	// Halving the hash doubles the difficulty.
	memset(hash, 0, sizeof(hash));
	hash[27] = 0x80;
	datum_test(datum_share_hash_difficulty(hash) == datum_pdiff_to_diff(2));
	
	// Hash value 1 (best possible) is 2^256; zero is clamped to the same.
	memset(hash, 0, sizeof(hash));
	hash[0] = 1;
	datum_test(datum_share_hash_difficulty(hash) == ldexpl(1.0L, 256));
	hash[0] = 0;
	datum_test(datum_share_hash_difficulty(hash) == ldexpl(1.0L, 256));
	
	// Worst possible hash is difficulty ~1.
	memset(hash, 0xff, sizeof(hash));
	const bitcoin_difficulty_typ d = datum_share_hash_difficulty(hash);
	datum_test(d > 0.999L && d <= 1.0L);
}

static void datum_leaderboard_ranking_tests(void) {
	T_DATUM_LEADERBOARD_ENTRY out[DATUM_LEADERBOARD_MAX_ENTRIES];
	char name[32];
	size_t n;
	
	datum_leaderboard_reset();
	datum_test(datum_leaderboard_snapshot(out, DATUM_LEADERBOARD_MAX_ENTRIES) == 0);
	
	// one worker can hold several places
	datum_test(datum_leaderboard_submit("alice.rig1", 100, 900000, 1000));
	datum_test(datum_leaderboard_submit("bob.rig1", 500, 900001, 2000));
	datum_test(datum_leaderboard_submit("alice.rig1", 1000, 900002, 3000));
	datum_test(datum_leaderboard_submit("alice.rig1", 50, 900003, 4000));
	datum_test(!datum_leaderboard_submit("carol", 0, 900003, 4000));
	datum_test(!datum_leaderboard_submit(NULL, 10, 900003, 4000));
	
	n = datum_leaderboard_snapshot(out, DATUM_LEADERBOARD_MAX_ENTRIES);
	datum_test(n == 4);
	datum_test(!strcmp(out[0].worker, "alice.rig1") && out[0].diff == 1000 && out[0].block_height == 900002 && out[0].tsms == 3000);
	datum_test(!strcmp(out[1].worker, "bob.rig1") && out[1].diff == 500);
	datum_test(!strcmp(out[2].worker, "alice.rig1") && out[2].diff == 100);
	datum_test(!strcmp(out[3].worker, "alice.rig1") && out[3].diff == 50);
	
	// snapshot honours max
	datum_test(datum_leaderboard_snapshot(out, 1) == 1);
	datum_test(out[0].diff == 1000);
	
	// Fill the table with 10..19, then check the lowest share falls off.
	datum_leaderboard_reset();
	for (int i = 0; i < DATUM_LEADERBOARD_MAX_ENTRIES; ++i) {
		snprintf(name, sizeof(name), "w%d", i);
		datum_test(datum_leaderboard_submit(name, 10 + i, 1, i));
	}
	datum_test(!datum_leaderboard_submit("late", 5, 1, 9999)); // below the lowest
	datum_test(!datum_leaderboard_submit("late", 10, 1, 9999)); // ties the lowest: earlier share keeps it
	datum_test(datum_leaderboard_submit("late", 14.5L, 1, 9999)); // places, w0 (10) falls off
	n = datum_leaderboard_snapshot(out, DATUM_LEADERBOARD_MAX_ENTRIES);
	datum_test(n == DATUM_LEADERBOARD_MAX_ENTRIES);
	for (size_t i = 1; i < n; ++i) datum_test(out[i - 1].diff >= out[i].diff);
	datum_test(out[n - 1].diff == 11);
	bool found_late = false;
	for (size_t i = 0; i < n; ++i) {
		datum_test(strcmp(out[i].worker, "w0") != 0);
		if (!strcmp(out[i].worker, "late")) found_late = (out[i].diff == 14.5L);
	}
	datum_test(found_late);
	// a new best goes to the top
	datum_test(datum_leaderboard_submit("late", 1e9L, 1, 10000));
	datum_test(datum_leaderboard_snapshot(out, 1) == 1 && out[0].diff == 1e9L);
	
	// equal shares: the earlier one ranks first
	datum_leaderboard_reset();
	datum_test(datum_leaderboard_submit("first", 7, 1, 1));
	datum_test(datum_leaderboard_submit("second", 7, 1, 2));
	n = datum_leaderboard_snapshot(out, DATUM_LEADERBOARD_MAX_ENTRIES);
	datum_test(n == 2 && !strcmp(out[0].worker, "first") && !strcmp(out[1].worker, "second"));
	
	// Long worker names are truncated.
	datum_leaderboard_reset();
	char longname[300];
	memset(longname, 'x', sizeof(longname) - 1);
	longname[sizeof(longname) - 1] = 0;
	datum_test(datum_leaderboard_submit(longname, 10, 1, 1));
	n = datum_leaderboard_snapshot(out, DATUM_LEADERBOARD_MAX_ENTRIES);
	datum_test(n == 1 && strlen(out[0].worker) == DATUM_LEADERBOARD_WORKER_MAX - 1);
	
	// reset clears the fast-path threshold too
	datum_leaderboard_reset();
	datum_test(datum_leaderboard_submit("small", 1, 1, 1));
	datum_leaderboard_reset();
}

static void datum_leaderboard_utf8_tests(void) {
	T_DATUM_LEADERBOARD_ENTRY out[1];
	char name[DATUM_LEADERBOARD_WORKER_MAX + 8];
	
	// "é" (2 bytes) straddles the cut: the partial character is dropped
	memset(name, 'a', DATUM_LEADERBOARD_WORKER_MAX - 2);
	strcpy(&name[DATUM_LEADERBOARD_WORKER_MAX - 2], "\xc3\xa9" "b");
	datum_leaderboard_reset();
	datum_test(datum_leaderboard_submit(name, 1, 1, 1));
	datum_test(datum_leaderboard_snapshot(out, 1) == 1);
	datum_test(strlen(out[0].worker) == DATUM_LEADERBOARD_WORKER_MAX - 2);
	
	// complete multi-byte characters are kept
	datum_leaderboard_reset();
	datum_test(datum_leaderboard_submit("rig-\xc3\xa9-\xe2\x82\xac-\xf0\x9f\x98\x80", 1, 1, 1));
	datum_test(datum_leaderboard_snapshot(out, 1) == 1 && !strcmp(out[0].worker, "rig-\xc3\xa9-\xe2\x82\xac-\xf0\x9f\x98\x80"));
	datum_leaderboard_reset();
}

static void datum_leaderboard_persist_tests(void) {
	T_DATUM_LEADERBOARD_ENTRY out[DATUM_LEADERBOARD_MAX_ENTRIES];
	char path[] = "/tmp/datum_leaderboard_test_XXXXXX";
	char bad[sizeof(path) + 16];
	const int fd = mkstemp(path);
	datum_test(fd >= 0);
	if (fd < 0) return;
	close(fd);
	unlink(path);
	snprintf(bad, sizeof(bad), "%s.corrupt", path);
	
	// missing file: nothing loaded, not an error
	datum_leaderboard_reset();
	datum_test(datum_leaderboard_load(path) == 0);
	
	// round trip, including a name that needs JSON escaping and a repeated worker
	datum_test(datum_leaderboard_submit("alice.rig1", 123456789.0L, 900000, 1700000000123ULL));
	datum_test(datum_leaderboard_submit("bob \"quoted\" <b>", 6e40L, 900002, 1700000000789ULL));
	datum_test(datum_leaderboard_submit("alice.rig1", 5e20L, 900001, 1700000000456ULL));
	datum_test(datum_leaderboard_save(path));
	datum_leaderboard_reset();
	datum_test(datum_leaderboard_snapshot(out, DATUM_LEADERBOARD_MAX_ENTRIES) == 0);
	datum_test(datum_leaderboard_load(path) == 1);
	size_t n = datum_leaderboard_snapshot(out, DATUM_LEADERBOARD_MAX_ENTRIES);
	datum_test(n == 3);
	datum_test(!strcmp(out[0].worker, "bob \"quoted\" <b>"));
	datum_test(fabsl(out[0].diff - 6e40L) / 6e40L < 1e-12L);
	datum_test(out[0].tsms == 1700000000789ULL);
	datum_test(out[0].block_height == 900002);
	datum_test(!strcmp(out[1].worker, "alice.rig1") && out[1].block_height == 900001);
	datum_test(!strcmp(out[2].worker, "alice.rig1") && out[2].diff == 123456789.0L);
	
	// loaded entries keep competing normally
	datum_test(datum_leaderboard_submit("carol", 1e50L, 900003, 2));
	datum_test(datum_leaderboard_snapshot(out, 1) == 1 && !strcmp(out[0].worker, "carol"));
	
	// reset from the dashboard empties both the list and the file straight away
	datum_leaderboard_init(path, NULL);
	datum_test(datum_leaderboard_snapshot(out, DATUM_LEADERBOARD_MAX_ENTRIES) > 0);
	datum_leaderboard_clear();
	datum_test(datum_leaderboard_snapshot(out, DATUM_LEADERBOARD_MAX_ENTRIES) == 0);
	datum_leaderboard_reset();
	datum_test(datum_leaderboard_load(path) == 1);
	datum_test(datum_leaderboard_snapshot(out, DATUM_LEADERBOARD_MAX_ENTRIES) == 0);
	datum_test(datum_leaderboard_submit("dave", 1, 900004, 3)); // anything places again
	datum_leaderboard_init(NULL, NULL); // back to no file for the rest of the tests
	
	// files from the earlier per-worker format still load; invalid entries are skipped
	FILE *f = fopen(path, "w");
	datum_test(f != NULL);
	if (f) {
		fputs("{\"version\":1,\"entries\":[{\"worker\":\"old\",\"best_diff\":10,\"best_tsms\":5,\"block_height\":7,\"updates\":3},"
			"{\"worker\":\"new\",\"diff\":20,\"tsms\":6,\"block_height\":8},"
			"{\"worker\":\"\",\"diff\":10},{\"worker\":\"neg\",\"diff\":-1},"
			"{\"diff\":10},{\"worker\":\"str\",\"diff\":\"10\"}]}", f);
		fclose(f);
	}
	datum_leaderboard_reset();
	datum_test(datum_leaderboard_load(path) == 1);
	n = datum_leaderboard_snapshot(out, DATUM_LEADERBOARD_MAX_ENTRIES);
	datum_test(n == 2);
	datum_test(!strcmp(out[0].worker, "new") && out[0].diff == 20 && out[0].tsms == 6);
	datum_test(!strcmp(out[1].worker, "old") && out[1].diff == 10 && out[1].tsms == 5 && out[1].block_height == 7);
	
	// a file with more entries than fit keeps only the best
	f = fopen(path, "w");
	datum_test(f != NULL);
	if (f) {
		fputs("{\"version\":2,\"entries\":[", f);
		for (int i = 0; i < DATUM_LEADERBOARD_MAX_ENTRIES + 5; ++i) {
			fprintf(f, "%s{\"worker\":\"w%d\",\"diff\":%d}", i ? "," : "", i, 100 + i);
		}
		fputs("]}", f);
		fclose(f);
	}
	datum_leaderboard_reset();
	datum_test(datum_leaderboard_load(path) == 1);
	n = datum_leaderboard_snapshot(out, DATUM_LEADERBOARD_MAX_ENTRIES);
	datum_test(n == DATUM_LEADERBOARD_MAX_ENTRIES);
	datum_test(out[0].diff == 100 + DATUM_LEADERBOARD_MAX_ENTRIES + 4);
	datum_test(out[n - 1].diff == 105);
	
	// unparseable file is moved aside, not loaded
	f = fopen(path, "w");
	datum_test(f != NULL);
	if (f) {
		fputs("{not json", f);
		fclose(f);
	}
	datum_leaderboard_reset();
	datum_test(datum_leaderboard_load(path) == -1);
	datum_test(access(path, F_OK) != 0);
	datum_test(access(bad, F_OK) == 0);
	datum_test(datum_leaderboard_snapshot(out, DATUM_LEADERBOARD_MAX_ENTRIES) == 0);
	
	// a name cut inside a multi-byte character still saves and loads
	char longname[DATUM_LEADERBOARD_WORKER_MAX + 8];
	memset(longname, 'z', DATUM_LEADERBOARD_WORKER_MAX - 2);
	strcpy(&longname[DATUM_LEADERBOARD_WORKER_MAX - 2], "\xc3\xa9");
	datum_leaderboard_reset();
	datum_test(datum_leaderboard_submit(longname, 5, 1, 1));
	datum_test(datum_leaderboard_save(path));
	datum_leaderboard_reset();
	datum_test(datum_leaderboard_load(path) == 1);
	datum_test(datum_leaderboard_snapshot(out, 1) == 1 && out[0].diff == 5);
	
	// an existing file that can't be read is left alone: persistence is turned off
	if (geteuid() != 0) { // root can read it anyway
		datum_test(!chmod(path, 0));
		datum_leaderboard_init(path, NULL);
		datum_test(datum_leaderboard_submit("frank", 1e60L, 1, 1));
		datum_leaderboard_save_if_dirty(); // must not replace the unreadable file
		datum_test(!chmod(path, 0600));
		datum_leaderboard_reset();
		datum_test(datum_leaderboard_load(path) == 1);
		datum_test(datum_leaderboard_snapshot(out, 1) == 1 && out[0].diff == 5);
		datum_leaderboard_init(NULL, NULL);
	}
	
	// a file that can't be written: each save fails (logged once), then saving recovers
	datum_test(datum_leaderboard_submit("erin", 42, 900005, 7));
	datum_test(!datum_leaderboard_save("/nonexistent-datum-dir/datum_leaderboard.json"));
	datum_test(!datum_leaderboard_save("/nonexistent-datum-dir/datum_leaderboard.json"));
	datum_test(datum_leaderboard_save(path));
	datum_leaderboard_reset();
	datum_test(datum_leaderboard_load(path) == 1);
	datum_test(datum_leaderboard_snapshot(out, 1) == 1 && !strcmp(out[0].worker, "erin"));
	
	unlink(path);
	unlink(bad);
	datum_leaderboard_reset();
}

void datum_leaderboard_tests(void) {
	datum_leaderboard_difficulty_tests();
	datum_leaderboard_ranking_tests();
	datum_leaderboard_utf8_tests();
	datum_leaderboard_persist_tests();
}
