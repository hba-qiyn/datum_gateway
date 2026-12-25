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

#include <jansson.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "datum_queue.h"
#include "datum_share_logger.h"
#include "datum_utils.h"

extern DATUM_QUEUE share_log_queue;
bool datum_share_logger_prep(const char *path);
void datum_share_logger_write(void);

// Number of lines in a file, all of which must be JSON objects; *last is the final one
static size_t share_log_read(const char * const path, json_t ** const last) {
	char line[2048];
	size_t n = 0;
	FILE * const f = fopen(path, "r");
	if (!f) return 0;
	while (fgets(line, sizeof(line), f)) {
		json_t * const j = json_loads(line, 0, NULL);
		datum_test(json_is_object(j));
		if (last) {
			json_decref(*last);
			*last = json_incref(j);
		}
		json_decref(j);
		++n;
	}
	fclose(f);
	return n;
}

static const char *share_log_str(const json_t * const j, const char * const key) {
	const char * const s = json_string_value(json_object_get(j, key));
	return s ? s : "";
}

void datum_share_logger_tests(void) {
	char dir[] = "/tmp/datum_share_logger_test_XXXXXX";
	char path[64], old[64], missing[64], name[256];
	unsigned char hash[32] = {0};
	json_t *j = NULL;
	struct stat st;
	
	// disabled: ignored
	datum_share_logger_submit("rig", hash, 1, 1, 1);
	
	if (!datum_test(mkdtemp(dir))) return;
	snprintf(path, sizeof(path), "%s/shares.jsonl", dir);
	snprintf(old, sizeof(old), "%s/shares.jsonl.1", dir);
	snprintf(missing, sizeof(missing), "%s/missing/shares.jsonl", dir);
	datum_test(datum_share_logger_prep(path));
	
	// nothing accepted yet: no file
	datum_share_logger_write();
	datum_test(access(path, F_OK));
	
	// a hash of 2^224 has pool difficulty 1, which is 2^32 expected hashes
	hash[28] = 1;
	datum_share_logger_submit("rig \"1\"\n", hash, 1, 900000, 1700000000123ULL);
	datum_share_logger_write();
	datum_test(share_log_read(path, &j) == 1);
	datum_test(json_integer_value(json_object_get(j, "tsms")) == 1700000000123LL);
	datum_test(!strcmp(share_log_str(j, "worker"), "rig \"1\"\n"));
	datum_test(json_number_value(json_object_get(j, "diff")) == 4294967296.0);
	datum_test(json_number_value(json_object_get(j, "job_diff")) == 4294967296.0);
	datum_test(json_integer_value(json_object_get(j, "height")) == 900000);
	
	// later shares are appended; an impossible zero hash is still a valid number
	memset(hash, 0, sizeof(hash));
	datum_share_logger_submit("rig2", hash, 1024, 900001, 2);
	datum_share_logger_write();
	datum_test(share_log_read(path, &j) == 2);
	datum_test(json_number_value(json_object_get(j, "diff")) == ldexp(1.0, 256));
	
	// a name too long to keep loses its last, partial character
	memset(name, 'a', 190);
	strcpy(&name[190], "\xc3\xa9");
	datum_share_logger_submit(name, hash, 1, 1, 1);
	datum_share_logger_write();
	datum_test(share_log_read(path, &j) == 3);
	datum_test(strlen(share_log_str(j, "worker")) == 190);
	
	// when the queue is full, more shares are dropped, then logging carries on
	unlink(path);
	for (int i = 0; i < DATUM_SHARE_LOGGER_MAX_QUEUED + 100; ++i) {
		datum_share_logger_submit("rig", hash, 1, 1, 1);
	}
	datum_share_logger_write();
	datum_test(share_log_read(path, NULL) == DATUM_SHARE_LOGGER_MAX_QUEUED);
	datum_share_logger_submit("rig", hash, 1, 1, 1);
	datum_share_logger_write();
	datum_test(share_log_read(path, NULL) == DATUM_SHARE_LOGGER_MAX_QUEUED + 1);
	
	// a full file is moved aside and the next share starts a new one
	datum_test(!truncate(path, DATUM_SHARE_LOGGER_MAX_BYTES));
	datum_share_logger_submit("rig", hash, 1, 1, 1);
	datum_share_logger_write();
	datum_test(access(path, F_OK));
	datum_test(!stat(old, &st) && st.st_size > DATUM_SHARE_LOGGER_MAX_BYTES);
	datum_share_logger_submit("rig", hash, 1, 1, 1);
	datum_share_logger_write();
	datum_test(share_log_read(path, NULL) == 1);
	datum_queue_free(&share_log_queue);
	
	// an unwritable path is not fatal
	datum_test(datum_share_logger_prep(missing));
	datum_share_logger_submit("rig", hash, 1, 1, 1);
	datum_share_logger_write();
	datum_queue_free(&share_log_queue);
	
	json_decref(j);
	unlink(path);
	unlink(old);
	rmdir(dir);
}
