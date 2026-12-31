// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <limits.h>
#define DAV_MAX 32
typedef struct { char root[PATH_MAX], vname[NAME_MAX + 1]; int index; } DavShare;
typedef struct { DavShare share[DAV_MAX]; int n; } DavShares;
int dav_shares_set(const char *spec);
char *dav_shares_get(void);
int dav_shares_list(const char *spec, DavShares *sh);
void share_control(const char *command);
void dav_serve(int fd, const char *root);
void dav_start(int fd, const char *root);
void dav_pause(int pause); // suspend: no request progresses while paused
