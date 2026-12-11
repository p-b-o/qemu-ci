/*
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "cpu.h"
#include "monitor/monitor.h"
#include "monitor/hmp.h"
#include "hex_mmu.h"

#ifdef CONFIG_HMP
void hmp_info_tlb(MonitorHMP *hmp, const QDict *qdict)
{
    CPUArchState *env = monitor_hmp_get_cpu_env(hmp);

    if (!env) {
        monitor_hmp_printf(hmp, "No CPU available\n");
        return;
    }

    hexagon_dump_mmu(hmp, env);
}
#endif
