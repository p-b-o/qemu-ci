/*
 * Radxa ROCK 5B Board emulation
 *
 * Copyright (C) 2026 Process Mission
 *
 * Authors:
 *    Chao Liu <chao.liu@processmission.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/datadir.h"
#include "qemu/error-report.h"
#include "qemu/host-utils.h"
#include "qemu/module.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/arm/boot.h"
#include "hw/arm/rk3588.h"
#include "hw/core/boards.h"
#include "hw/core/loader.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/core/sysbus.h"
#include "hw/misc/rk3588-scmci.h"
#include "hw/ssi/ssi.h"
#include "hw/timer/rockchip-hptimer.h"
#include "system/address-spaces.h"
#include "system/block-backend.h"
#include "system/blockdev.h"
#include "system/device_tree.h"
#include "system/kvm.h"
#include "system/qtest.h"
#include "system/reset.h"
#include "system/system.h"

#define TYPE_ROCK5B_MACHINE MACHINE_TYPE_NAME("rock-5b")
OBJECT_DECLARE_SIMPLE_TYPE(Rock5BMachineState, ROCK5B_MACHINE)

enum {
    ROCK5B_LOW_RAM,
    ROCK5B_HIGH_RAM,
};

static const MemMapEntry rock5b_memmap[] = {
    [ROCK5B_LOW_RAM]  = { 0x000000000, 0x0f0000000 },
    [ROCK5B_HIGH_RAM] = { 0x100000000, 0x310000000 },
};

#define ROCK5B_SPL_ADDR   0x00000000
#define ROCK5B_SPL_SIZE   (4 * MiB)
#define ROCK5B_BOOTSOURCE_ADDR (RK3588_SRAM_BASE + 0x10)
#define ROCK5B_BOOTSOURCE_ID  3 /* BROM_BOOTSOURCE_FSPI_M0 */
#define ROCK5B_FLASH_SIZE (16 * MiB)
/* Match the low-memory reservation made by Rockchip U-Boot for BL31. */
#define ROCK5B_FIRMWARE_RESERVED_SIZE (2 * MiB)
/* UART2 drives the board's debug header. */
#define ROCK5B_CONSOLE_UART 2
#define ROCK5B_ATAGS_ADDR  (2 * MiB - 8 * KiB)
#define ROCK5B_SCMI_SHMEM_BASE 0x0010f000
#define ROCKCHIP_ATAG_CORE 0x54410001
#define ROCKCHIP_ATAG_DDR_MEM 0x54410052

/* Rockchip DDR firmware's ATAG_DDR_MEM layout, in little-endian order. */
typedef struct RockchipDDRMemTag {
    uint32_t size;
    uint32_t magic;
    uint32_t count;
    uint32_t version;
    uint64_t bank[20];
    uint32_t flags;
    uint32_t data[2];
    uint32_t hash;
} RockchipDDRMemTag;

struct Rock5BMachineState {
    MachineState parent_obj;

    RK3588SoCState soc;
    MemoryRegion low_ram;
    MemoryRegion high_ram;
    uint64_t low_ram_size;
    uint64_t high_ram_size;
    struct arm_boot_info binfo;
};

/* Round down to a power-of-two capacity or its 3/4-density counterpart. */
static uint64_t rock5b_ddr_capacity_floor(uint64_t size)
{
    uint64_t capacity = pow2floor(size);

    if (size >= capacity + capacity / 2) {
        capacity += capacity / 2;
    }
    return capacity;
}

static void rock5b_ddr_encode_group(uint64_t size, uint32_t regs[2])
{
    bool row_3_4 = !is_power_of_2(size);
    uint64_t geometry = row_3_4 ? size / 3 * 4 : size;
    unsigned channels = geometry >= 128 * MiB ? 2 : 1;
    unsigned row = ctz64(geometry) - (channels == 2) - 10 - 3 - 1;
    /* Rockchip's format uses row code 7 for 12 row bits. */
    unsigned row_code = row == 12 ? 7 : row - 13;
    uint32_t channel;

    /* One rank, 10 column bits, 8 banks and 16-bit channels/SDRAM devices. */
    channel = 1 << 9;                  /* Column bits minus 9. */
    channel |= (row_code & 3) << 6;    /* CS0 row bits, low two bits. */
    channel |= 1 << 2;                /* Channel width: 16 bits. */
    channel |= 1;                     /* SDRAM device width: 16 bits. */
    regs[0] = (channels - 1) << 12;    /* Channel count minus 1. */
    regs[1] = (3U << 28) | (1 << 12); /* Format version 3, LPDDR4X. */
    for (unsigned ch = 0; ch < channels; ch++) {
        unsigned shift = 16 * ch;

        regs[0] |= 1U << (28 + ch);   /* Channel present. */
        regs[0] |= channel << shift;
        regs[0] |= (uint32_t)row_3_4 << (30 + ch);
        regs[1] |= (row_code >> 2) << (5 + 2 * ch); /* CS0 row high bit. */
        regs[1] |= 1 << (2 * ch);     /* CS1 column bits minus 9. */
    }
}

static void rock5b_ddr_encode(uint64_t ram_size, uint32_t regs[4])
{
    uint64_t best_size = 0, first = 0, second = 0;

    /* Each OS_REG pair describes up to two channels. Prefer an even split. */
    for (uint64_t geometry = 64 * MiB; geometry <= 8 * GiB; geometry *= 2) {
        for (unsigned quarters = 3; quarters <= 4; quarters++) {
            uint64_t a = geometry / 4 * quarters;
            uint64_t b;

            if (a > ram_size / 2) {
                continue;
            }
            b = rock5b_ddr_capacity_floor(MIN(ram_size - a, 8 * GiB));
            if (a + b >= best_size) {
                first = a;
                second = b;
                best_size = a + b;
            }
        }
    }

    rock5b_ddr_encode_group(first, regs);
    rock5b_ddr_encode_group(second, regs + 2);
}

static void rock5b_ddr_handoff(Rock5BMachineState *s)
{
    struct {
        uint32_t core[5];
        RockchipDDRMemTag ddr;
        uint32_t end[2];
    } QEMU_PACKED tags = { 0 };
    uint32_t regs[RK3588_PMU1GRF_DDR_REGS];
    unsigned count = s->high_ram_size ? 2 : 1;
    uint32_t hash = 0x47c6a7e6;
    const uint8_t *bytes = (const uint8_t *)&tags.ddr;

    /* OS_REG bounds early relocation; DDR_MEM describes all usable RAM. */
    rock5b_ddr_encode(MACHINE(s)->ram_size, regs);
    for (unsigned i = 0; i < ARRAY_SIZE(regs); i++) {
        address_space_stl_le(&address_space_memory,
                             RK3588_PMU1GRF_OS_REG2 + i * sizeof(uint32_t),
                             regs[i], MEMTXATTRS_UNSPECIFIED, NULL);
    }

    tags.core[0] = cpu_to_le32(ARRAY_SIZE(tags.core));
    tags.core[1] = cpu_to_le32(ROCKCHIP_ATAG_CORE);
    tags.ddr.size = cpu_to_le32(sizeof(tags.ddr) / sizeof(uint32_t));
    tags.ddr.magic = cpu_to_le32(ROCKCHIP_ATAG_DDR_MEM);
    tags.ddr.count = cpu_to_le32(count);
    /* Bank start addresses precede bank sizes. */
    tags.ddr.bank[0] = cpu_to_le64(rock5b_memmap[ROCK5B_LOW_RAM].base);
    tags.ddr.bank[count] = cpu_to_le64(s->low_ram_size);
    if (s->high_ram_size) {
        tags.ddr.bank[1] = cpu_to_le64(rock5b_memmap[ROCK5B_HIGH_RAM].base);
        tags.ddr.bank[count + 1] = cpu_to_le64(s->high_ram_size);
    }
    for (size_t i = 0; i < offsetof(RockchipDDRMemTag, hash); i++) {
        hash ^= (hash << 5) + bytes[i] + (hash >> 2);
    }
    tags.ddr.hash = cpu_to_le32(hash);
    address_space_write(&address_space_memory, ROCK5B_ATAGS_ADDR,
                        MEMTXATTRS_UNSPECIFIED, &tags, sizeof(tags));
}

static void rock5b_reset(void *opaque)
{
    Rock5BMachineState *s = opaque;

    /* Restore the firmware handoff state before entering SPL. */
    rock5b_ddr_handoff(s);
    address_space_stl_le(&address_space_memory, ROCK5B_BOOTSOURCE_ADDR,
                         ROCK5B_BOOTSOURCE_ID, MEMTXATTRS_UNSPECIFIED, NULL);
    address_space_stl_le(&address_space_memory,
                         RK3588_HPTIMER_BASE + ROCKCHIP_HPTIMER_CTRL,
                         ROCKCHIP_HPTIMER_ENABLE, MEMTXATTRS_UNSPECIFIED, NULL);

    for (unsigned int i = 0; i < RK3588_NUM_CPUS; i++) {
        ARMCPU *cpu = &s->soc.cpu[i];

        cpu_reset(CPU(cpu));
        arm_emulate_firmware_reset(CPU(cpu), 3);
        arm_rebuild_hflags(&cpu->env);
        if (i == 0) {
            cpu_set_pc(CPU(cpu), ROCK5B_SPL_ADDR);
        }
    }
}

/*
 * The first -serial option drives the debug console; further options
 * connect to the remaining UARTs in index order.
 */
static void rock5b_connect_serial(Rock5BMachineState *s)
{
    unsigned int hd = 1;

    /* UART0 in the PMU power domain is not modeled. */
    for (unsigned int i = 1; i < RK3588_NUM_UARTS; i++) {
        g_autofree char *prop = g_strdup_printf("uart%u-chardev", i);

        qdev_prop_set_chr(DEVICE(&s->soc), prop,
                          serial_hd(i == ROCK5B_CONSOLE_UART ? 0 : hd++));
    }
}

static void rock5b_create_flash(Rock5BMachineState *s)
{
    DriveInfo *di = drive_get(IF_MTD, 0, 0);
    DeviceState *flash = qdev_new("xt25f128");

    object_property_add_child(OBJECT(s), "spi-nor", OBJECT(flash));
    if (di) {
        BlockBackend *blk = blk_by_legacy_dinfo(di);
        int64_t length = blk_getlength(blk);

        if (length != ROCK5B_FLASH_SIZE) {
            error_report("rock-5b: SPI NOR image must be exactly 16 MiB");
            exit(EXIT_FAILURE);
        }
        qdev_prop_set_drive_err(flash, "drive", blk, &error_fatal);
    }
    qdev_realize_and_unref(flash, qdev_get_child_bus(s->soc.sfc, "spi"),
                           &error_fatal);
    qdev_connect_gpio_out_named(s->soc.sfc, "cs", 0,
                                qdev_get_gpio_in_named(flash, SSI_GPIO_CS, 0));
}

/*
 * arm_load_dtb() replaces the memory nodes with a single node for low RAM;
 * add the RAM above the peripheral hole.
 */
static void rock5b_modify_dtb(const struct arm_boot_info *binfo, void *fdt)
{
    const Rock5BMachineState *s = container_of(binfo, Rock5BMachineState,
                                               binfo);
    hwaddr base = rock5b_memmap[ROCK5B_HIGH_RAM].base;
    g_autofree char *node = NULL;
    uint32_t acells, scells;

    if (!s->high_ram_size) {
        return;
    }

    acells = qemu_fdt_getprop_cell(fdt, "/", "#address-cells", NULL,
                                   &error_fatal);
    scells = qemu_fdt_getprop_cell(fdt, "/", "#size-cells", NULL,
                                   &error_fatal);
    node = g_strdup_printf("/memory@%" HWADDR_PRIx, base);
    qemu_fdt_add_subnode(fdt, node);
    qemu_fdt_setprop_string(fdt, node, "device_type", "memory");
    if (qemu_fdt_setprop_sized_cells(fdt, node, "reg", acells, base,
                                     scells, s->high_ram_size) < 0) {
        error_report("rock-5b: device tree cells cannot describe RAM "
                     "above 4 GiB");
        exit(EXIT_FAILURE);
    }
}

static void rock5b_firmware_boot(Rock5BMachineState *s)
{
    MachineState *ms = MACHINE(s);

    for (unsigned int i = 0; i < RK3588_NUM_CPUS; i++) {
        object_property_set_int(OBJECT(&s->soc.cpu[i]), "psci-conduit",
                                QEMU_PSCI_CONDUIT_DISABLED,
                                &error_abort);
    }

    if (ms->firmware) {
        g_autofree char *filename = qemu_find_file(QEMU_FILE_TYPE_BIOS,
                                                  ms->firmware);
        ssize_t size;

        if (!filename) {
            error_report("rock-5b: cannot find SPL '%s'", ms->firmware);
            exit(EXIT_FAILURE);
        }
        size = load_image_targphys(filename, ROCK5B_SPL_ADDR,
                                   ROCK5B_SPL_SIZE, &error_fatal);
        if (size <= 0) {
            error_report("rock-5b: SPL image is empty");
            exit(EXIT_FAILURE);
        }
    }
    /* Restore the firmware handoff state after device reset. */
    qemu_register_reset(rock5b_reset, s);
}

/*
 * arm_load_kernel() enters Linux at EL2, keeps the SMC PSCI conduit and
 * registers the CPU reset handlers.
 */
static void rock5b_direct_boot(Rock5BMachineState *s)
{
    s->binfo.ram_size = s->low_ram_size - ROCK5B_FIRMWARE_RESERVED_SIZE;
    s->binfo.loader_start = ROCK5B_FIRMWARE_RESERVED_SIZE;
    s->binfo.board_id = -1;
    s->binfo.psci_conduit = QEMU_PSCI_CONDUIT_SMC;
    s->binfo.modify_dtb = rock5b_modify_dtb;
    arm_load_kernel(&s->soc.cpu[0], MACHINE(s), &s->binfo);
}

static void rock5b_create_scmi(Rock5BMachineState *s)
{
    DeviceState *dev = qdev_new(TYPE_RK3588_SCMCI);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    object_property_add_child(OBJECT(s), "scmi", OBJECT(dev));
    object_unref(OBJECT(dev));
    sysbus_realize(sbd, &error_fatal);
    memory_region_add_subregion_overlap(get_system_memory(),
                                        ROCK5B_SCMI_SHMEM_BASE,
                                        sysbus_mmio_get_region(sbd, 0), 1);
}

static void rock5b_init(MachineState *ms)
{
    Rock5BMachineState *s = ROCK5B_MACHINE(ms);

    if (ms->ram_size < 128 * MiB || ms->ram_size > 16 * GiB) {
        error_report("rock-5b: memory size must be between "
                     "128 MiB and 16 GiB");
        exit(EXIT_FAILURE);
    }

    if (kvm_enabled()) {
        error_report("rock-5b: KVM is not supported");
        exit(EXIT_FAILURE);
    }

    /* Initialize the SoC object. */
    object_initialize_child(OBJECT(s), "soc", &s->soc, TYPE_RK3588_SOC);
    object_property_set_link(OBJECT(&s->soc), "memory",
                             OBJECT(get_system_memory()), &error_abort);
    qdev_prop_set_bit(DEVICE(&s->soc.gic), "has-security-extensions",
                      ms->firmware != NULL);
    rock5b_connect_serial(s);
    qdev_realize(DEVICE(&s->soc), NULL, &error_fatal);

    s->low_ram_size = MIN(ms->ram_size,
                          rock5b_memmap[ROCK5B_LOW_RAM].size);
    s->high_ram_size = ms->ram_size - s->low_ram_size;
    memory_region_init_alias(&s->low_ram, OBJECT(s), "rock-5b.low-ram",
                             ms->ram, 0, s->low_ram_size);
    memory_region_add_subregion(get_system_memory(),
                                rock5b_memmap[ROCK5B_LOW_RAM].base,
                                &s->low_ram);
    if (s->high_ram_size) {
        memory_region_init_alias(&s->high_ram, OBJECT(s),
                                 "rock-5b.high-ram", ms->ram,
                                 s->low_ram_size, s->high_ram_size);
        memory_region_add_subregion(get_system_memory(),
                                    rock5b_memmap[ROCK5B_HIGH_RAM].base,
                                    &s->high_ram);
    }

    rock5b_create_flash(s);

    if (ms->kernel_filename) {
        if (ms->firmware) {
            error_report("rock-5b: -bios and -kernel cannot be combined");
            exit(EXIT_FAILURE);
        }
        if (!ms->dtb) {
            error_report("rock-5b: direct Linux boot requires -dtb");
            exit(EXIT_FAILURE);
        }
        rock5b_create_scmi(s);
        rock5b_direct_boot(s);
    } else {
        if (!ms->firmware && !qtest_enabled()) {
            error_report("rock-5b: supply a U-Boot SPL image with -bios "
                         "or a Linux kernel with -kernel");
            exit(EXIT_FAILURE);
        }
        if (ms->dtb) {
            error_report("rock-5b: -dtb requires -kernel; U-Boot proper "
                         "passes the device tree from the FIT");
            exit(EXIT_FAILURE);
        }
        rock5b_firmware_boot(s);
    }
}

static void rock5b_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "Radxa ROCK 5B";
    mc->init = rock5b_init;
    mc->default_ram_size = 2 * GiB;
    mc->default_ram_id = "rock-5b.ram";
    mc->min_cpus = RK3588_NUM_CPUS;
    mc->default_cpus = RK3588_NUM_CPUS;
    mc->max_cpus = RK3588_NUM_CPUS;
    mc->default_cpu_type = ARM_CPU_TYPE_NAME("cortex-a55");
}

static const TypeInfo rock5b_typeinfo = {
    .name = TYPE_ROCK5B_MACHINE,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(Rock5BMachineState),
    .class_init = rock5b_class_init,
};

static void rock5b_register_types(void)
{
    type_register_static(&rock5b_typeinfo);
}

type_init(rock5b_register_types)
