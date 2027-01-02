/* SPDX-License-Identifier: GPL-2.0-or-later */
/* SpacemiT K1 SoC */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "hw/intc/riscv_aclint.h"
#include "hw/intc/sifive_plic.h"
#include "hw/riscv/boot.h"
#include "hw/riscv/spacemit-k1.h"
#include "system/address-spaces.h"
#include "system/system.h"

const MemMapEntry spacemit_k1_memmap[K1_DEV_NUM] = {
    [K1_DEV_SRAM] = { .base = 0xc0800000, .size = 0x40000 },
    [K1_DEV_UART0] = { .base = 0xd4017000, .size = 0x100 },
    [K1_DEV_PLIC] = { .base = 0xe0000000, .size = 0x4000000 },
    [K1_DEV_CLINT] = { .base = 0xe4000000, .size = 0x10000 },
};

static void spacemit_k1_soc_realize(DeviceState *dev, Error **errp)
{
    SpacemitK1SoCState *s = SPACEMIT_K1_SOC(dev);
    MachineState *machine = MACHINE(qdev_get_machine());
    const MemMapEntry *sram = &spacemit_k1_memmap[K1_DEV_SRAM];
    const MemMapEntry *uart0 = &spacemit_k1_memmap[K1_DEV_UART0];
    const MemMapEntry *plic = &spacemit_k1_memmap[K1_DEV_PLIC];
    const MemMapEntry *clint = &spacemit_k1_memmap[K1_DEV_CLINT];
    unsigned int cluster;
    g_autofree char *plic_hart_config = NULL;

    if (!memory_region_init_ram(&s->sram, OBJECT(dev), "spacemit-k1.sram",
                                sram->size, errp)) {
        return;
    }
    memory_region_add_subregion(get_system_memory(), sram->base, &s->sram);

    for (cluster = 0; cluster < SPACEMIT_K1_NUM_CLUSTERS; cluster++) {
        qdev_prop_set_string(DEVICE(&s->cpus[cluster]), "cpu-type",
                             machine->cpu_type);
        if (!sysbus_realize(SYS_BUS_DEVICE(&s->cpus[cluster]), errp)) {
            return;
        }
    }

    for (cluster = 0; cluster < SPACEMIT_K1_NUM_CLUSTERS; cluster++) {
        if (!qdev_realize(DEVICE(&s->clusters[cluster]), NULL, errp)) {
            return;
        }
    }

    plic_hart_config = riscv_plic_hart_config_string(SPACEMIT_K1_NUM_HARTS);
    s->plic = sifive_plic_create(get_system_memory(),
        plic->base, plic_hart_config, SPACEMIT_K1_NUM_HARTS, 0,
        SPACEMIT_K1_PLIC_NUM_SOURCES,
        SPACEMIT_K1_PLIC_NUM_PRIORITIES,
        0x0, 0x1000, 0x2000, 0x80, 0x200000, 0x1000,
        plic->size);

    s->swi = riscv_aclint_swi_create(get_system_memory(), clint->base, 0,
                                     SPACEMIT_K1_NUM_HARTS, false);
    s->mtimer = riscv_aclint_mtimer_create(get_system_memory(),
        clint->base + RISCV_ACLINT_SWI_SIZE,
        RISCV_ACLINT_DEFAULT_MTIMER_SIZE, 0, SPACEMIT_K1_NUM_HARTS,
        RISCV_ACLINT_DEFAULT_MTIMECMP, RISCV_ACLINT_DEFAULT_MTIME,
        SPACEMIT_K1_TIMEBASE_FREQ, true);

    memory_region_init(&s->uart0_mem, OBJECT(dev), "spacemit-k1.uart0",
                       uart0->size);
    memory_region_add_subregion(get_system_memory(), uart0->base,
                                &s->uart0_mem);
    s->uart0 = serial_mm_init(
        &s->uart0_mem, 0, 2,
        qdev_get_gpio_in(s->plic, SPACEMIT_K1_UART0_IRQ),
        115200, serial_hd(0), DEVICE_LITTLE_ENDIAN);
}

static void spacemit_k1_soc_instance_init(Object *obj)
{
    SpacemitK1SoCState *s = SPACEMIT_K1_SOC(obj);
    unsigned int cluster;

    for (cluster = 0; cluster < SPACEMIT_K1_NUM_CLUSTERS; cluster++) {
        g_autofree char *cluster_name = g_strdup_printf("cluster%u", cluster);

        object_initialize_child(obj, cluster_name, &s->clusters[cluster],
                                TYPE_CPU_CLUSTER);
        object_initialize_child(OBJECT(&s->clusters[cluster]), "cpus",
                                &s->cpus[cluster], TYPE_RISCV_HART_ARRAY);
        qdev_prop_set_uint32(DEVICE(&s->clusters[cluster]), "cluster-id",
                             cluster);
        qdev_prop_set_uint32(DEVICE(&s->cpus[cluster]), "num-harts",
                             SPACEMIT_K1_HARTS_PER_CLUSTER);
        qdev_prop_set_uint32(DEVICE(&s->cpus[cluster]), "hartid-base",
                             cluster * SPACEMIT_K1_HARTS_PER_CLUSTER);
        qdev_prop_set_uint64(DEVICE(&s->cpus[cluster]), "resetvec",
                             spacemit_k1_memmap[K1_DEV_SRAM].base);
    }
}

static void spacemit_k1_soc_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = spacemit_k1_soc_realize;
    dc->user_creatable = false;
}

static const TypeInfo spacemit_k1_soc_type = {
    .name = TYPE_SPACEMIT_K1_SOC,
    .parent = TYPE_DEVICE,
    .instance_size = sizeof(SpacemitK1SoCState),
    .instance_init = spacemit_k1_soc_instance_init,
    .class_init = spacemit_k1_soc_class_init,
};

static void spacemit_k1_soc_register_types(void)
{
    type_register_static(&spacemit_k1_soc_type);
}

type_init(spacemit_k1_soc_register_types)
