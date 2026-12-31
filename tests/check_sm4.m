// SPDX-License-Identifier: GPL-3.0-only
// Translates every shader container given on the command line (or every *.dxbc in a folder) and has Metal compile the result.
#import <Metal/Metal.h>
#include "../src/sm4.h"

static const uint8_t *chunk(const uint8_t *b, size_t n, const char *name, uint32_t *size) {
    uint32_t c, o;
    memcpy(&c, b + 28, 4);
    for (uint32_t i = 0; i < c && 36 + 4 * (size_t)i <= n; i++) {
        memcpy(&o, b + 32 + 4 * i, 4);
        if (o + 8 <= n && !memcmp(b + o, name, 4)) {
            memcpy(size, b + o + 4, 4);
            return o + 8 + (size_t)*size <= n ? b + o + 8 : 0;
        }
    }
    return 0;
}
static int sig(const uint8_t *p, uint32_t n, SmSig *s, uint8_t *type) {
    uint32_t c;
    if (!p || n < 8)
        return 0;
    memcpy(&c, p, 4);
    int k = 0;
    for (uint32_t i = 0; i < c && k < 32 && 8 + 24 * (i + 1) <= n; i++) {
        uint32_t e[6];
        memcpy(e, p + 8 + 24 * i, 24);
        if (e[4] < 32 && type && !type[e[4]])
            type[e[4]] = e[3] == 1 ? 4 : e[3] == 2 ? 3 : 5;
        s[k++] = (SmSig){e[2], e[4], e[5] & 15};
    }
    return k;
}
int main(int argc, char **argv) {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        MTLCompileOptions *opt = [MTLCompileOptions new];
        opt.mathMode = MTLMathModeSafe;
        NSMutableArray *files = [NSMutableArray array];
        for (int i = 1; i < argc; i++) {
            NSString *p = @(argv[i]);
            BOOL dir;
            if ([NSFileManager.defaultManager fileExistsAtPath:p isDirectory:&dir] && dir) {
                for (NSString *f in [[NSFileManager.defaultManager contentsOfDirectoryAtPath:p error:0] sortedArrayUsingSelector:@selector(compare:)])
                    if ([f hasSuffix:@".dxbc"])
                        [files addObject:[p stringByAppendingPathComponent:f]];
            } else
                [files addObject:p];
        }
        NSLock *lock = [NSLock new];
        __block int ok = 0, no = 0, bad = 0;
        NSMutableDictionary *why = [NSMutableDictionary dictionary];
        dispatch_apply(files.count, DISPATCH_APPLY_AUTO, ^(size_t i) {
            @autoreleasepool {
                NSData *d = [NSData dataWithContentsOfFile:files[i]];
                const uint8_t *b = d.bytes;
                uint32_t n = 0, sn = 0, in = 0;
                const uint8_t *c = chunk(b, d.length, "SHDR", &n);
                if (!c)
                    c = chunk(b, d.length, "SHEX", &n);
                if (!c || n < 8 || c[2] > SM_CS || c[3])
                    return;
                SmSig out[32], ins[32];
                SmLink l = {.rt = {5, 5, 5, 5, 5, 5, 5, 5}};
                const uint8_t *s = chunk(b, d.length, "OSGN", &sn), *t = chunk(b, d.length, "ISGN", &in);
                sig(t, in, ins, l.intype);
                uint8_t ot[32] = {0};
                int no_ = sig(s, sn, out, ot);
                if (c[2] == 0)
                    for (int k = 0; k < 8; k++)
                        l.rt[k] = ot[k] ? ot[k] : 5;
                for (int k = 0; k < no_; k++)
                    if (c[2] == 1 && out[k].sysval != 1)
                        l.in |= 1u << out[k].reg;
                SmInfo info;
                char err[160];
                uint32_t *code = malloc(n);
                memcpy(code, c, n);
                char *m = sm4_msl(code, n / 4, out, no_, &l, &info, err);
                free(code);
                NSString *e = 0;
                if (m) {
                    NSError *x = 0;
                    if (dev && ![dev newLibraryWithSource:@(m) options:opt error:&x]) {
                        NSString *q = x.localizedDescription;
                        NSRange r = [q rangeOfString:@"error: "];
                        e = r.length ? [q substringFromIndex:r.location] : q;
                        e = [[e componentsSeparatedByString:@"\n"] firstObject];
                        [@(m) writeToFile:[files[i] stringByAppendingString:@".metal"] atomically:NO encoding:NSUTF8StringEncoding error:0];
                    }
                    free(m);
                }
                [lock lock];
                if (!m)
                    no++, e = @(err);
                else if (e)
                    bad++;
                else
                    ok++;
                if (e) {
                    if (!why[e])
                        why[e] = [NSMutableArray array];
                    [why[e] addObject:[files[i] lastPathComponent]];
                }
                [lock unlock];
            }
        });
        for (NSString *k in [why keysSortedByValueUsingComparator:^(NSArray *a, NSArray *b) { return [@(b.count) compare:@(a.count)]; }])
            printf("%5lu  %s   (%s)\n", [why[k] count], k.UTF8String, [why[k][0] UTF8String]);
        if (!dev) { printf("No Metal device: %d translated, %d failed\n", ok, no); return no ? 1 : 77; }
        printf("%s %d compiled, %d not translated, %d rejected by Metal\n", no || bad ? "SM4 BAD" : "SM4 OK", ok, no, bad);
        return no || bad;
    }
}
