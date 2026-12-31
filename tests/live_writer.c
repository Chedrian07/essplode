// SPDX-License-Identifier: GPL-3.0-only
// The machine's side of src/live.h for tests/check_app.sh: one-colored pictures of changing size, as fast as someone asks for them.
// With FILE.ppm it shows that picture instead. Ends after 60 s.
#include "../src/live.h"
#include <stdlib.h>
#include <time.h>
static uint8_t px[1920 * 1200 * 4];
int main(int n, char **a) {
    static const int size[][2] = {{720, 400}, {1024, 768}, {1920, 1200}};
    Live *l = live_open();
    if (!l)
        return perror("live_open"), 1;
    int w = 0, h = 0;
    if (n > 1) {
        FILE *f = fopen(a[1], "rb");
        if (!f || fscanf(f, "P6 %d %d 255", &w, &h) != 2 || w > 1920 || h > 1200 || fgetc(f) == EOF)
            return 1;
        for (int i = 0; i < w * h; i++)
            for (int k = 2; k >= 0; k--)
                px[i * 4 + k] = fgetc(f);
        fclose(f);
    }
    printf("ready\n"), fflush(stdout);
    for (unsigned k = 0; k < 60000; k++, usleep(1000)) {
        if (!live_wanted(l, clock_gettime_nsec_np(CLOCK_UPTIME_RAW)))
            continue;
        if (n < 2) {
            w = size[k / 100 % 3][0], h = size[k / 100 % 3][1];
            memset(px, k % 255 + 1, (size_t)w * h * 4);
        }
        live_put(l, px, w, h, w * 4);
    }
    live_close(l);
}
