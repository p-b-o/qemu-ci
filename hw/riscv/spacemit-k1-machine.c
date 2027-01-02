/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Common machine support for boards based on the SpacemiT K1 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "qemu/units.h"
#include "hw/core/loader.h"
#include "hw/intc/sifive_plic.h"
#include "hw/riscv/boot.h"
#include "hw/riscv/fdt-common.h"
#include "hw/riscv/spacemit-k1.h"
#include "hw/riscv/spacemit-k1-machine.h"
#include "system/address-spaces.h"
#include "system/device_tree.h"
#include "system/memory.h"
#include "system/qtest.h"
#include "target/riscv/cpu.h"
#include "target/riscv/cpu-qom.h"

#include <libfdt.h>

enum {
    K1_DRAM_LOW,
    K1_DRAM_HIGH,
    K1_DRAM_NUM,
};

static const MemMapEntry k1_dram_map[K1_DRAM_NUM] = {
    [K1_DRAM_LOW] = { .base = 0, .size = 2 * GiB },
    [K1_DRAM_HIGH] = { .base = 4 * GiB, .size = 0 },
};

static void spacemit_k1_create_fdt(SpacemitK1MachineState *s,
                                   const char *model, const char *compatible)
{
    MachineState *ms = MACHINE(s);
    const MemMapEntry *plic = &spacemit_k1_memmap[K1_DEV_PLIC];
    const MemMapEntry *clint = &spacemit_k1_memmap[K1_DEV_CLINT];
    const MemMapEntry *uart = &spacemit_k1_memmap[K1_DEV_UART0];
    const MemMapEntry *low = &k1_dram_map[K1_DRAM_LOW];
    const MemMapEntry *high = &k1_dram_map[K1_DRAM_HIGH];
    g_autofree char *name = riscv_fdt_get_uart_nodename(uart->base);
    uint32_t intc[SPACEMIT_K1_NUM_HARTS];
    const SiFivePLICState *plic_dev = SIFIVE_PLIC(s->soc.plic);
    size_t ncells = 2 * plic_dev->num_addrs;
    g_autofree uint32_t *cells = g_new(uint32_t, ncells);
    uint32_t phandle = 1;
    void *fdt = riscv_create_board_device_tree(model, compatible, &s->fdt_size);

    ms->fdt = fdt;
    riscv_create_fdt_socket_memory(fdt, low->base, low->size, 0, false);
    riscv_create_fdt_socket_memory(fdt, high->base, ms->ram_size - low->size,
                                   0, false);

    riscv_fdt_create_cpu_socket_subnode(fdt, SPACEMIT_K1_TIMEBASE_FREQ);
    for (int i = 0; i < SPACEMIT_K1_NUM_CLUSTERS; i++) {
        int base = i * SPACEMIT_K1_HARTS_PER_CLUSTER;

        riscv_create_fdt_socket_cpus(fdt, s->soc.cpus[i].harts, i,
                                     SPACEMIT_K1_HARTS_PER_CLUSTER, base,
                                     &phandle, &intc[base], false, false);
    }

    riscv_create_fdt_socket_clint(fdt, clint->base, clint->size, 0, intc,
                                  SPACEMIT_K1_NUM_HARTS, false);

    /* The order of interrupts-extended defines the PLIC context IDs. */
    for (unsigned int i = 0; i < plic_dev->num_addrs; i++) {
        const PLICAddr *ctx = &plic_dev->addr_config[i];
        int irq = ctx->mode == PLICMode_M ? IRQ_M_EXT : IRQ_S_EXT;

        cells[2 * i] = cpu_to_be32(intc[ctx->hartid]);
        cells[2 * i + 1] = cpu_to_be32(irq);
    }
    riscv_create_fdt_plic(fdt, plic->base, plic->size, phandle,
                          FDT_PLIC_INT_CELLS, FDT_PLIC_ADDR_CELLS,
                          cells, ncells * sizeof(*cells),
                          SPACEMIT_K1_PLIC_NUM_SOURCES - 1, false, 0);

    riscv_create_fdt_uart(fdt, uart, SPACEMIT_K1_UART0_IRQ,
                          AIA_TYPE_NONE, SPACEMIT_K1_UART0_CLOCK_FREQ / 16,
                          phandle);
    qemu_fdt_setprop_cell(fdt, name, "reg-shift", 2);
    qemu_fdt_setprop_cell(fdt, name, "reg-io-width", 4);
    qemu_fdt_add_subnode(fdt, "/chosen");
    qemu_fdt_setprop_string(fdt, "/chosen", "stdout-path", name);
}

static void spacemit_k1_map_memory(SpacemitK1MachineState *s)
{
    MachineState *machine = MACHINE(s);
    MemoryRegion *system_memory = get_system_memory();
    const MemMapEntry *low_dram =
        &k1_dram_map[K1_DRAM_LOW];
    const MemMapEntry *high_dram =
        &k1_dram_map[K1_DRAM_HIGH];
    uint64_t low_size = MIN(machine->ram_size, low_dram->size);
    uint64_t high_size = machine->ram_size - low_size;

    memory_region_init_alias(&s->low_ram, OBJECT(machine),
                             "spacemit-k1.low-ram", machine->ram,
                             0, low_size);
    memory_region_add_subregion(system_memory, low_dram->base, &s->low_ram);

    if (high_size) {
        memory_region_init_alias(&s->high_ram, OBJECT(machine),
                                 "spacemit-k1.high-ram", machine->ram,
                                 low_size, high_size);
        memory_region_add_subregion(system_memory, high_dram->base,
                                    &s->high_ram);
    }
}

static bool spacemit_k1_validate_machine(MachineState *machine)
{
    const CpuTopology *smp = &machine->smp;

    if (machine->cpu_type &&
        strcmp(machine->cpu_type, TYPE_RISCV_CPU_BASE64)) {
        error_report("spacemit-k1 requires the generic rv64 CPU model");
        return false;
    }

    if (smp->cpus != SPACEMIT_K1_NUM_HARTS ||
        smp->max_cpus != SPACEMIT_K1_NUM_HARTS ||
        smp->sockets != 1 ||
        smp->clusters != SPACEMIT_K1_NUM_CLUSTERS ||
        smp->cores != SPACEMIT_K1_HARTS_PER_CLUSTER ||
        smp->threads != 1) {
        error_report("spacemit-k1 requires "
                     "cpus=8,sockets=1,clusters=2,cores=4,threads=1,maxcpus=8");
        return false;
    }

    return true;
}

void spacemit_k1_machine_init(MachineState *machine, const char *model,
                              const char *compatible)
{
    SpacemitK1MachineState *s = SPACEMIT_K1_MACHINE(machine);
    const MemMapEntry *low_dram =
        &k1_dram_map[K1_DRAM_LOW];
    const MemMapEntry *sram = &spacemit_k1_memmap[K1_DEV_SRAM];
    RISCVBootInfo boot_info;
    hwaddr firmware_load_addr = 0;
    hwaddr firmware_end_addr;
    hwaddr fdt_load_addr;
    uint64_t kernel_entry = 0;
    Error *local_err = NULL;

    if (!spacemit_k1_validate_machine(machine)) {
        exit(EXIT_FAILURE);
    }

    spacemit_k1_map_memory(s);
    if (!qdev_realize(DEVICE(&s->soc), NULL, &local_err)) {
        error_report_err(local_err);
        exit(EXIT_FAILURE);
    }

    /* Device introspection needs the realized SoC but no boot payload. */
    if (qtest_enabled() && !machine->dtb && !machine->firmware &&
        !machine->kernel_filename && !machine->initrd_filename) {
        return;
    }

    riscv_boot_info_init_discontig_mem(
        &boot_info, &s->soc.cpus[0], low_dram->base, low_dram->size);

    if (machine->dtb) {
        machine->fdt = load_device_tree(machine->dtb, &s->fdt_size);
        if (!machine->fdt) {
            error_report("failed to load K1 device tree");
            exit(EXIT_FAILURE);
        }
        if (fdt_path_offset(machine->fdt, "/chosen") < 0) {
            qemu_fdt_add_subnode(machine->fdt, "/chosen");
        }
    } else {
        spacemit_k1_create_fdt(s, model, compatible);
    }

    firmware_end_addr = riscv_find_and_load_firmware(
        machine, &boot_info, riscv_default_firmware_name(&s->soc.cpus[0]),
        &firmware_load_addr, NULL);
    if (firmware_end_addr > low_dram->base + low_dram->size ||
        firmware_end_addr < firmware_load_addr) {
        error_report("K1 firmware must fit in the low 2 GiB RAM bank");
        exit(EXIT_FAILURE);
    }

    if (machine->kernel_filename) {
        if (machine->firmware && !strcmp(machine->firmware, "none")) {
            error_report("spacemit-k1 Linux boot requires OpenSBI firmware");
            exit(EXIT_FAILURE);
        }
        riscv_load_kernel(machine, &boot_info,
                          MAX(riscv_calc_kernel_start_addr(&boot_info,
                                                           firmware_end_addr),
                              low_dram->base),
                          true, NULL);
        if (boot_info.image_low_addr < firmware_end_addr ||
            boot_info.image_high_addr > low_dram->base + low_dram->size ||
            boot_info.image_high_addr < boot_info.image_low_addr) {
            error_report("K1 Linux image overlaps firmware or "
                         "does not fit in the low RAM bank");
            exit(EXIT_FAILURE);
        }
        if (boot_info.initrd_size &&
            (boot_info.initrd_start < boot_info.image_high_addr ||
             boot_info.initrd_start + boot_info.initrd_size >
                 low_dram->base + low_dram->size ||
             boot_info.initrd_start + boot_info.initrd_size <
                 boot_info.initrd_start)) {
            error_report("K1 initrd overlaps the Linux image or "
                         "does not fit in the low RAM bank");
            exit(EXIT_FAILURE);
        }
        kernel_entry = boot_info.image_low_addr;
    }

    fdt_load_addr = riscv_compute_fdt_addr(
        low_dram->base, low_dram->size, machine, &boot_info);
    if (fdt_load_addr + fdt_totalsize(machine->fdt) >
            low_dram->base + low_dram->size) {
        error_report("K1 DTB does not fit in the low RAM bank");
        exit(EXIT_FAILURE);
    }
    if ((boot_info.kernel_size &&
         boot_info.image_high_addr > fdt_load_addr) ||
        (boot_info.initrd_size &&
         boot_info.initrd_start + boot_info.initrd_size >
             fdt_load_addr)) {
        error_report("K1 DTB overlaps the Linux image or initrd");
        exit(EXIT_FAILURE);
    }
    riscv_load_fdt(fdt_load_addr, machine->fdt);

    riscv_setup_rom_reset_vec(machine, &s->soc.cpus[0], firmware_load_addr,
                              sram->base, sram->size,
                              kernel_entry, fdt_load_addr);
}

static void spacemit_k1_machine_instance_init(Object *obj)
{
    SpacemitK1MachineState *s = SPACEMIT_K1_MACHINE(obj);
    MachineState *machine = MACHINE(obj);

    object_initialize_child(obj, "soc", &s->soc, TYPE_SPACEMIT_K1_SOC);
    machine->smp.cpus = SPACEMIT_K1_NUM_HARTS;
    machine->smp.max_cpus = SPACEMIT_K1_NUM_HARTS;
    machine->smp.sockets = 1;
    machine->smp.clusters = SPACEMIT_K1_NUM_CLUSTERS;
    machine->smp.cores = SPACEMIT_K1_HARTS_PER_CLUSTER;
    machine->smp.threads = 1;
}

static void spacemit_k1_machine_class_init(ObjectClass *oc,
                                           const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);
    static const char *const valid_cpu_types[] = {
        TYPE_RISCV_CPU_BASE64,
        NULL,
    };

    mc->min_cpus = SPACEMIT_K1_NUM_HARTS;
    mc->max_cpus = SPACEMIT_K1_NUM_HARTS;
    mc->default_cpus = SPACEMIT_K1_NUM_HARTS;
    mc->default_cpu_type = TYPE_RISCV_CPU_BASE64;
    mc->valid_cpu_types = valid_cpu_types;
    mc->smp_props.clusters_supported = true;
}

static const TypeInfo spacemit_k1_machine_type = {
    .name = TYPE_SPACEMIT_K1_MACHINE,
    .parent = TYPE_MACHINE,
    .abstract = true,
    .instance_size = sizeof(SpacemitK1MachineState),
    .instance_init = spacemit_k1_machine_instance_init,
    .class_init = spacemit_k1_machine_class_init,
};

static void spacemit_k1_machine_register_types(void)
{
    type_register_static(&spacemit_k1_machine_type);
}

type_init(spacemit_k1_machine_register_types)
