// SPDX-License-Identifier: GPL-3.0-only
// Host battery bridge for q35 guests. Reads macOS power state via IOKit on a
// background thread every few seconds (never on a vCPU thread) and publishes
// read-only 32-bit registers at BATTERY_IO_BASE (0x680..0x69f) for ACPI AML.
#include "battery.h"
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/ps/IOPowerSources.h>
#include <IOKit/ps/IOPSKeys.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define BATT_POLL_SECS 5

static _Atomic int batt_on;
static _Atomic u32 batt_regs[BATTERY_IO_SIZE / 4] = {BATT_PRES_AC};

static pthread_mutex_t batt_mu = PTHREAD_MUTEX_INITIALIZER;
static int batt_thread_started;
static int batt_test_active;
static int batt_have_host;
static BatteryHost batt_last_host;

int battery_enabled(void) {
    const char *e = getenv("SF_BATTERY");
    return !e || !*e || strcmp(e, "0") != 0;
}

void battery_encode(const BatteryHost *h, BatteryRegs *out) {
    memset(out, 0, sizeof *out);
    if (!h || !h->present || h->max_cap <= 0) {
        // Desktop Mac (or no readable battery): hide BAT0 (_STA = 0) and report AC online.
        out->regs[BATT_REG_PRES / 4] = BATT_PRES_AC;
        return;
    }

    u32 max = (u32)h->max_cap;
    u32 cur = h->current_cap <= 0 ? 0u : (u32)h->current_cap;
    if (cur > max)
        cur = max;

    u32 dcap, fcap, rcap;
    if (max <= 100u) {
        // IOKit normally reports capacities as a percentage (0..100).
        // Scale to a nominal 50 Wh pack so rate-derived time remaining avoids quantization.
        dcap = BATT_NOMINAL_MWH;
        fcap = BATT_NOMINAL_MWH;
        rcap = (u32)(((u64)cur * BATT_NOMINAL_MWH + (u64)max / 2u) / (u64)max);
    } else {
        dcap = max;
        fcap = max;
        rcap = cur;
    }

    u32 pres = BATT_PRES_BATTERY | (h->ac_online ? BATT_PRES_AC : 0u);
    u32 stat = 0;
    if (h->charging) {
        stat = BATT_STAT_CHARGE;
    } else if (!h->ac_online) {
        stat = BATT_STAT_DISCHRG;
        if ((u64)cur * 100u <= (u64)max * 5u)
            stat |= BATT_STAT_CRITICAL;
    }

    u32 rate = 0;
    if (stat & BATT_STAT_DISCHRG) {
        if (h->time_to_empty > 0 && rcap > 0) {
            u64 r = ((u64)rcap * 60u + (u64)h->time_to_empty / 2u) / (u64)h->time_to_empty;
            rate = r == 0 ? 1u : r >= BATT_UNKNOWN ? BATT_UNKNOWN - 1u : (u32)r;
        } else {
            rate = BATT_UNKNOWN;
        }
    } else if (stat & BATT_STAT_CHARGE) {
        if (h->time_to_full > 0 && fcap > rcap) {
            u64 r = ((u64)(fcap - rcap) * 60u + (u64)h->time_to_full / 2u) / (u64)h->time_to_full;
            rate = r == 0 ? 1u : r >= BATT_UNKNOWN ? BATT_UNKNOWN - 1u : (u32)r;
        } else {
            rate = 0;
        }
    }

    out->regs[BATT_REG_PRES / 4] = pres;
    out->regs[BATT_REG_STAT / 4] = stat;
    out->regs[BATT_REG_RCAP / 4] = rcap;
    out->regs[BATT_REG_FCAP / 4] = fcap;
    out->regs[BATT_REG_DCAP / 4] = dcap;
    out->regs[BATT_REG_RATE / 4] = rate;
    out->regs[BATT_REG_VOLT / 4] = BATT_NOMINAL_MV;
    out->regs[BATT_REG_DVLT / 4] = BATT_NOMINAL_MV;
}

static void publish_regs(const BatteryRegs *r) {
    for (int i = 0; i < (int)(BATTERY_IO_SIZE / 4); i++)
        atomic_store_explicit(&batt_regs[i], r->regs[i], memory_order_release);
}

static int cf_int(CFDictionaryRef d, CFStringRef key, int def) {
    CFTypeRef v = CFDictionaryGetValue(d, key);
    if (!v || CFGetTypeID(v) != CFNumberGetTypeID())
        return def;
    int x = def;
    return CFNumberGetValue((CFNumberRef)v, kCFNumberIntType, &x) ? x : def;
}

static int cf_bool(CFDictionaryRef d, CFStringRef key, int def) {
    CFTypeRef v = CFDictionaryGetValue(d, key);
    if (!v || CFGetTypeID(v) != CFBooleanGetTypeID())
        return def;
    return CFBooleanGetValue((CFBooleanRef)v) ? 1 : 0;
}

static void read_host_battery(BatteryHost *out) {
    *out = (BatteryHost){
        .present = 0,
        .ac_online = 1,
        .charging = 0,
        .current_cap = 0,
        .max_cap = 0,
        .time_to_empty = -1,
        .time_to_full = -1,
    };
    CFTypeRef info = IOPSCopyPowerSourcesInfo();
    if (!info)
        return;
    CFArrayRef list = IOPSCopyPowerSourcesList(info);
    if (!list) {
        CFRelease(info);
        return;
    }
    CFIndex count = CFArrayGetCount(list);
    for (CFIndex i = 0; i < count; i++) {
        CFTypeRef src = CFArrayGetValueAtIndex(list, i);
        CFDictionaryRef desc = IOPSGetPowerSourceDescription(info, src);
        if (!desc)
            continue;
        CFTypeRef type = CFDictionaryGetValue(desc, CFSTR(kIOPSTypeKey));
        if (type && CFGetTypeID(type) == CFStringGetTypeID() &&
            CFStringCompare((CFStringRef)type, CFSTR(kIOPSInternalBatteryType), 0) != kCFCompareEqualTo)
            continue;
        if (!cf_bool(desc, CFSTR(kIOPSIsPresentKey), 1))
            continue;
        int max = cf_int(desc, CFSTR(kIOPSMaxCapacityKey), 0);
        if (max <= 0)
            continue;
        int cur = cf_int(desc, CFSTR(kIOPSCurrentCapacityKey), 0);
        int charging = cf_bool(desc, CFSTR(kIOPSIsChargingKey), 0);
        int ac_online = 1;
        CFTypeRef state = CFDictionaryGetValue(desc, CFSTR(kIOPSPowerSourceStateKey));
        if (state && CFGetTypeID(state) == CFStringGetTypeID()) {
            if (CFStringCompare((CFStringRef)state, CFSTR(kIOPSBatteryPowerValue), 0) == kCFCompareEqualTo)
                ac_online = 0;
            else if (CFStringCompare((CFStringRef)state, CFSTR(kIOPSACPowerValue), 0) == kCFCompareEqualTo)
                ac_online = 1;
        }
        out->present = 1;
        out->ac_online = ac_online;
        out->charging = charging;
        out->current_cap = cur;
        out->max_cap = max;
        out->time_to_empty = cf_int(desc, CFSTR(kIOPSTimeToEmptyKey), -1);
        out->time_to_full = cf_int(desc, CFSTR(kIOPSTimeToFullChargeKey), -1);
        break;
    }
    CFRelease(list);
    CFRelease(info);
}

static void poll_once(void) {
    BatteryHost h;
    read_host_battery(&h);
    pthread_mutex_lock(&batt_mu);
    batt_last_host = h;
    batt_have_host = 1;
    if (!batt_test_active) {
        BatteryRegs r;
        battery_encode(&h, &r);
        publish_regs(&r);
    }
    pthread_mutex_unlock(&batt_mu);
}

static void *battery_thread(void *arg) {
    (void)arg;
    for (;;) {
        struct timespec ts = {.tv_sec = BATT_POLL_SECS, .tv_nsec = 0};
        nanosleep(&ts, NULL);
        if (atomic_load_explicit(&batt_on, memory_order_acquire))
            poll_once();
    }
    return NULL;
}

void battery_init(void) {
    int on = battery_enabled();
    atomic_store_explicit(&batt_on, on, memory_order_release);
    if (!on)
        return;
    // Do the initial read synchronously before vCPUs start (never on a vCPU thread),
    // so snapshot resume and early boot never observe zeroed placeholder registers.
    pthread_mutex_lock(&batt_mu);
    int need_poll = !batt_have_host && !batt_test_active;
    pthread_mutex_unlock(&batt_mu);
    if (need_poll)
        poll_once();
    pthread_mutex_lock(&batt_mu);
    if (!batt_thread_started) {
        pthread_t th;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&th, &attr, battery_thread, NULL) == 0)
            batt_thread_started = 1;
        pthread_attr_destroy(&attr);
    }
    pthread_mutex_unlock(&batt_mu);
}

void battery_test_set(const BatteryHost *h) {
    BatteryRegs r;
    battery_encode(h, &r);
    pthread_mutex_lock(&batt_mu);
    batt_test_active = 1;
    publish_regs(&r);
    pthread_mutex_unlock(&batt_mu);
}

void battery_test_clear(void) {
    pthread_mutex_lock(&batt_mu);
    batt_test_active = 0;
    BatteryHost empty = {.present = 0, .ac_online = 1};
    BatteryRegs r;
    battery_encode(batt_have_host ? &batt_last_host : &empty, &r);
    publish_regs(&r);
    pthread_mutex_unlock(&batt_mu);
}

int battery_io(u32 port, int n, int wr, u64 *v) {
    if (!atomic_load_explicit(&batt_on, memory_order_acquire))
        return 0;
    if (port < BATTERY_IO_BASE || port >= BATTERY_IO_BASE + BATTERY_IO_SIZE)
        return 0;
    if (wr)
        return 1;
    u32 off = port - BATTERY_IO_BASE;
    if (n == 4 && !(off & 3u)) {
        *v = atomic_load_explicit(&batt_regs[off >> 2], memory_order_acquire);
        return 1;
    }
    int cnt = n < 1 ? 1 : n > 8 ? 8 : n;
    u64 out = 0;
    u32 cached_idx = ~0u, reg = 0;
    for (int i = 0; i < cnt; i++) {
        u32 a = off + (u32)i;
        if (a >= BATTERY_IO_SIZE)
            break;
        u32 idx = a >> 2;
        if (idx != cached_idx) {
            reg = atomic_load_explicit(&batt_regs[idx], memory_order_acquire);
            cached_idx = idx;
        }
        out |= (u64)((reg >> ((a & 3u) * 8u)) & 0xffu) << (i * 8);
    }
    *v = out;
    return 1;
}
