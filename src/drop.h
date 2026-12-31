// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stddef.h>
char *drop_image(const void *png, size_t pn, const void *bmp, size_t bn);
int drop_off(void);
// Private DAV root containing _drop, valid until exit. NULL on setup failure.
const char *drop_root(void);
// Return a malloc'd batch ID followed by newline-separated UTF-8 basenames.
char *drop_stage(const char *const *paths, int n);
int drop_claim(const char *id); // fails while any WebDAV write into _out/<id> is in flight
// Around every WebDAV request into _out/<id>: begin refuses a claimed or discarded batch, so nothing writes into it after.
int drop_out_begin(const char *id);
void drop_out_end(const char *id);
// A Windows-to-Mac batch is finished with (failed, cancelled, pasted over, every promise written): its upload and claimed
// copies go, and later writes for it are refused.
void drop_discard(const char *id);  // only for a batch the Mac owns (claimed by it, on its pasteboard or in its drag)
void drop_discard_out(const char *id); // for any id the guest names: only the unclaimed upload goes
void drop_done(const char *id);
// Copy into an existing private directory, disambiguating duplicate basenames.
char *drop_copy(const char *dir, const char *const *paths, int n);
