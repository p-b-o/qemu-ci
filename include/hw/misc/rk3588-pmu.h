/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef HW_MISC_RK3588_PMU_H
#define HW_MISC_RK3588_PMU_H

#include "qom/object.h"

#define TYPE_RK3588_PMU "rk3588-pmu"
OBJECT_DECLARE_SIMPLE_TYPE(RK3588PMUState, RK3588_PMU)

enum {
    RK3588_PMU_REGS,
    RK3588_PMU0_SGRF,
    RK3588_DSU_SGRF,
    RK3588_PMU_SRAM,
    RK3588_BOOT_REMAP,
};

#endif
