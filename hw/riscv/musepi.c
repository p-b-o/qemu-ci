/* SPDX-License-Identifier: GPL-2.0-or-later */
/* SpacemiT MusePi Pro board */

#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "qemu/units.h"
#include "hw/riscv/spacemit-k1-machine.h"

#define MUSEPI_PRO_DEFAULT_RAM_SIZE         (8 * GiB)
#define MUSEPI_PRO_LARGE_RAM_SIZE           (16 * GiB)

static void musepi_pro_machine_init(MachineState *machine)
{
    if (machine->ram_size != MUSEPI_PRO_DEFAULT_RAM_SIZE &&
        machine->ram_size != MUSEPI_PRO_LARGE_RAM_SIZE) {
        error_report("musepi-pro supports 8 GiB or 16 GiB of RAM");
        exit(EXIT_FAILURE);
    }

    /*
     * Do not advertise the "spacemit,k1" fallback. It selects OpenSBI
     * platform code that accesses X60 CSRs and power management registers.
     */
    spacemit_k1_machine_init(machine, "SpacemiT MusePi Pro",
                             "spacemit,musepi-pro");
}

static void musepi_pro_machine_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "SpacemiT MusePi Pro (K1 Linux boot subset)";
    mc->init = musepi_pro_machine_init;
    mc->default_ram_size = MUSEPI_PRO_DEFAULT_RAM_SIZE;
    mc->default_ram_id = "musepi-pro.ram";
}

static const TypeInfo musepi_pro_machine_type = {
    .name = MACHINE_TYPE_NAME("musepi-pro"),
    .parent = TYPE_SPACEMIT_K1_MACHINE,
    .class_init = musepi_pro_machine_class_init,
};

static void musepi_pro_machine_register_types(void)
{
    type_register_static(&musepi_pro_machine_type);
}

type_init(musepi_pro_machine_register_types)
