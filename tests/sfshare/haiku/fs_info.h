// SPDX-License-Identifier: GPL-3.0-only
// For check_haiku.cpp only; see fs_interface.h here.
#pragma once
#include <sys/types.h>
#define B_FS_IS_PERSISTENT 4
#define B_FS_IS_SHARED 8
struct fs_info { unsigned flags; off_t block_size, io_size, total_blocks, free_blocks, total_nodes, free_nodes; char device_name[128], volume_name[256]; };
