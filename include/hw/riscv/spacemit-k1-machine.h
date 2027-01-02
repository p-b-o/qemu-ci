/* SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef HW_RISCV_SPACEMIT_K1_MACHINE_H
#define HW_RISCV_SPACEMIT_K1_MACHINE_H

#include "hw/riscv/spacemit-k1.h"

#define TYPE_SPACEMIT_K1_MACHINE MACHINE_TYPE_NAME("spacemit-k1")

OBJECT_DECLARE_SIMPLE_TYPE(SpacemitK1MachineState, SPACEMIT_K1_MACHINE)

struct SpacemitK1MachineState {
    MachineState parent_obj;

    SpacemitK1SoCState soc;
    MemoryRegion low_ram;
    MemoryRegion high_ram;
    int fdt_size;
};

void spacemit_k1_machine_init(MachineState *machine, const char *model,
                              const char *compatible);

#endif
