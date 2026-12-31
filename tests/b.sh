# SPDX-License-Identifier: GPL-3.0-only
clang -O1 -target x86_64-apple-macos13 tests/oracle.c src/decode.c -o build/oracle -w && clang -O2 -g -w tests/check_interp.c src/decode.c src/interp.c src/mmu.c -o build/check_interp && ./build/check_interp build/oracle ${1:-50} $2 2>&1 | head -${3:-110}
