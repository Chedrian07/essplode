// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "cpu.h"

// Fixed SystemIO register block exposing the Mac's power state to ACPI AML.
// Chosen in the PCI0 root port window (0-0xcf7), adjacent to PM/ACPI (0x600-0x67f)
// and reserved in MBRD when enabled. All registers are 32-bit little-endian, read-only.
#define BATTERY_IO_BASE 0x680u
#define BATTERY_IO_SIZE 0x20u

#define BATT_REG_PRES  0x00u // bit 0: battery present, bit 1: AC online
#define BATT_REG_STAT  0x04u // ACPI _BST state: bit 0 discharging, bit 1 charging, bit 2 critical
#define BATT_REG_RCAP  0x08u // remaining capacity (mWh)
#define BATT_REG_FCAP  0x0cu // last full charge capacity (mWh)
#define BATT_REG_DCAP  0x10u // design capacity (mWh)
#define BATT_REG_RATE  0x14u // present rate (mW, 0xffffffff if unknown)
#define BATT_REG_VOLT  0x18u // present voltage (mV)
#define BATT_REG_DVLT  0x1cu // design voltage (mV)

#define BATT_PRES_BATTERY  1u
#define BATT_PRES_AC       2u
#define BATT_STAT_DISCHRG  1u
#define BATT_STAT_CHARGE   2u
#define BATT_STAT_CRITICAL 4u
#define BATT_UNKNOWN       0xffffffffu

// Nominal battery pack parameters used when IOKit reports capacity as a percentage (0..100).
#define BATT_NOMINAL_MWH   50000u
#define BATT_NOMINAL_MV    11400u

typedef struct {
    int present;       // 1 if a battery is present, 0 if desktop / no battery
    int ac_online;     // 1 if connected to AC power, 0 if running on battery
    int charging;      // 1 if battery is charging
    int current_cap;   // kIOPSCurrentCapacityKey
    int max_cap;       // kIOPSMaxCapacityKey
    int time_to_empty; // kIOPSTimeToEmptyKey (minutes), or -1 if unknown / n/a
    int time_to_full;  // kIOPSTimeToFullChargeKey (minutes), or -1 if unknown / n/a
} BatteryHost;

typedef struct {
    u32 regs[BATTERY_IO_SIZE / 4];
} BatteryRegs;

int battery_enabled(void);                        // 1 unless SF_BATTERY=0
void battery_init(void);                          // refresh SF_BATTERY; start background poller once when enabled
int battery_io(u32 port, int n, int wr, u64 *v);  // 1 if handled, 0 if disabled or out of range

// Pure conversion and test hooks (do not touch IOKit).
void battery_encode(const BatteryHost *h, BatteryRegs *out);
void battery_test_set(const BatteryHost *h);
void battery_test_clear(void);
