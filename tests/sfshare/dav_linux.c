// SPDX-License-Identifier: GPL-3.0-only
// Stand-ins for src/drop.c, which stages Mac drag and drop: nothing is staged unless a test sets SFSHARE_TEST_DROP.
#include "../../src/drop.h"
#include <signal.h>
#include <stdlib.h>
__attribute__((constructor)) static void no_sigpipe(void) { signal(SIGPIPE, SIG_IGN); }
const char *drop_root(void) { return getenv("SFSHARE_TEST_DROP"); }
int drop_out_begin(const char *id) { (void)id; return 0; }
void drop_out_end(const char *id) { (void)id; }
