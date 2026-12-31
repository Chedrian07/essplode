// SPDX-License-Identifier: GPL-3.0-only
// Tiny local WebDAV server for manual curl tests: build/dav_serve PORT ROOT
#include "../src/dav.h"
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: %s PORT ROOT\n", argv[0]);
        return 2;
    }
    int port = atoi(argv[1]);
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) { perror("socket"); return 1; }
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((unsigned short)port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    if (bind(s, (void *)&a, sizeof a) || listen(s, 16)) { perror("bind/listen"); return 1; }
    printf("serving %s on 127.0.0.1:%d\n", argv[2], port);
    fflush(stdout);
    for (;;) {
        int fd = accept(s, 0, 0);
        if (fd < 0) continue;
        dav_start(fd, argv[2]);
    }
}
