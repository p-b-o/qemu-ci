/*
 * Rockchip RK3588 General Register Files
 *
 * Copyright (c) 2026 Process Mission
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * PMU0_GRF, PMU1_GRF and SYS_GRF registers follow RK3588 TRM v1.0,
 * Part 1, sections 6.3--6.5. Clock, reset, memory tuning and pin control
 * outputs are not connected. External status inputs and SD detection
 * are not modeled; status registers retain their reset values.
 */

#include "qemu/osdep.h"
#include "hw/core/register.h"
#include "hw/core/sysbus.h"
#include "hw/misc/rk3588-grf.h"
#include "migration/vmstate.h"
#include "qemu/module.h"

REG32(PMU1_RST_STS, 0x230)
REG32(PMU1_RST_CLR, 0x234)
REG32(PMU1_SD_DETECT_STS, 0x390)
REG32(PMU1_SD_DETECT_CLR, 0x3a0)
REG32(SYS_CHIP_ID, 0x600)

#define RK3588_GRF_REG_WORDS (R_SYS_CHIP_ID + 1)

struct RK3588GRFState {
    SysBusDevice parent_obj;

    RegisterInfoArray *reg_array[RK3588_GRF_COUNT];
    RegisterInfo regs_info[RK3588_GRF_COUNT][RK3588_GRF_REG_WORDS];
    uint32_t regs[RK3588_GRF_COUNT][RK3588_GRF_REG_WORDS];
};

static uint64_t rk3588_grf_hiword_pre_write(RegisterInfo *reg, uint64_t value)
{
    uint32_t old = *(uint32_t *)reg->data;
    uint32_t mask = value >> 16;

    return (old & ~mask) | (value & mask);
}

static void rk3588_grf_rst_clear(RegisterInfo *reg, uint64_t value)
{
    RK3588GRFState *s = RK3588_GRF(reg->opaque);

    s->regs[RK3588_GRF_PMU1][R_PMU1_RST_STS] &= ~value;
    s->regs[RK3588_GRF_PMU1][R_PMU1_RST_CLR] = 0;
}

static void rk3588_grf_sd_clear(RegisterInfo *reg, uint64_t value)
{
    RK3588GRFState *s = RK3588_GRF(reg->opaque);

    s->regs[RK3588_GRF_PMU1][R_PMU1_SD_DETECT_STS] &= ~value;
    s->regs[RK3588_GRF_PMU1][R_PMU1_SD_DETECT_CLR] = 0;
}

/* Preserve the upper write enables until pre_write applies the HIWORD mask. */
#define GRF_HIWORD(reg, offset, mask, rst) { \
    .name = #reg, .addr = offset, .reset = rst, \
    .ro = (uint16_t)~(mask), .pre_write = rk3588_grf_hiword_pre_write, \
}
#define GRF_RW(reg, offset, mask, rst) { \
    .name = #reg, .addr = offset, .reset = rst, .ro = (uint32_t)~(mask), \
}
#define GRF_RO(reg, offset, rst) GRF_RW(reg, offset, 0, rst)

static const RegisterAccessInfo rk3588_pmu0_grf_regs[] = {
    GRF_HIWORD(SOC_CON0,    0x000, 0xc761, 0x0001),
    GRF_HIWORD(SOC_CON1,    0x004, 0xffff, 0x0000),
    GRF_HIWORD(SOC_CON2,    0x008, 0x3fff, 0x1410),
    GRF_HIWORD(SOC_CON3,    0x00c, 0x07ff, 0x0000),
    GRF_HIWORD(IO_RET_CON0, 0x020, 0x00ff, 0x0000),
    GRF_HIWORD(IO_RET_CON1, 0x024, 0x00ff, 0x0000),
    GRF_RW(OS_REG8,  0x080, UINT32_MAX, 0),
    GRF_RW(OS_REG9,  0x084, UINT32_MAX, 0),
    GRF_RW(OS_REG10, 0x088, UINT32_MAX, 0),
    GRF_RW(OS_REG11, 0x08c, UINT32_MAX, 0),
};

static const RegisterAccessInfo rk3588_pmu1_grf_regs[] = {
    GRF_HIWORD(SOC_CON0,  0x000, 0x0b7f, 0x0210),
    GRF_HIWORD(SOC_CON1,  0x004, 0xffff, 0x0000),
    GRF_HIWORD(SOC_CON2,  0x008, 0xffff, 0x0000),
    GRF_HIWORD(SOC_CON3,  0x00c, 0x0011, 0x0000),
    GRF_HIWORD(SOC_CON4,  0x010, 0xf00f, 0x000f),
    GRF_HIWORD(SOC_CON5,  0x014, 0xf00f, 0x0000),
    GRF_HIWORD(SOC_CON6,  0x018, 0xffff, 0x0ff0),
    GRF_HIWORD(SOC_CON7,  0x01c, 0xffff, 0x0000),
    GRF_HIWORD(SOC_CON8,  0x020, 0xffff, 0x0000),
    GRF_HIWORD(SOC_CON9,  0x024, 0x00ff, 0x0000),
    GRF_HIWORD(SOC_CON10, 0x028, 0xfff0, 0x0ff0),
    GRF_RW(SOC_CON11, 0x02c, UINT32_MAX, UINT32_MAX),
    GRF_HIWORD(BIU_CON, 0x050, 0x000c, 0x0000),
    GRF_RO(BIU_STS, 0x054, 0),
    GRF_RO(SOC_STS, 0x060, 0),
    GRF_HIWORD(MEM_CON0, 0x080, 0xffff, 0x1410),
    GRF_HIWORD(MEM_CON1, 0x084, 0xffff, 0x1410),
    GRF_HIWORD(MEM_CON2, 0x088, 0xffff, 0x8010),
    GRF_HIWORD(MEM_CON3, 0x08c, 0x01ff, 0x0010),
    GRF_RW(OS_REG0, 0x200, UINT32_MAX, 0),
    GRF_RW(OS_REG1, 0x204, UINT32_MAX, 0),
    GRF_RW(OS_REG2, 0x208, UINT32_MAX, 0),
    GRF_RW(OS_REG3, 0x20c, UINT32_MAX, 0),
    GRF_RW(OS_REG4, 0x210, UINT32_MAX, 0),
    GRF_RW(OS_REG5, 0x214, UINT32_MAX, 0),
    GRF_RW(OS_REG6, 0x218, UINT32_MAX, 0),
    GRF_RW(OS_REG7, 0x21c, UINT32_MAX, 0),
    GRF_RO(RST_STS, A_PMU1_RST_STS, 0),
    {
        .name = "RST_CLR", .addr = A_PMU1_RST_CLR,
        .ro = 0xffffff80,
        .post_write = rk3588_grf_rst_clear,
    },
    GRF_HIWORD(SD_DETECT_CON, 0x380, 0x0003, 0x0000),
    GRF_RO(SD_DETECT_STS, A_PMU1_SD_DETECT_STS, 0),
    {
        .name = "SD_DETECT_CLR", .addr = A_PMU1_SD_DETECT_CLR,
        .ro = 0x0000fffc,
        .pre_write = rk3588_grf_hiword_pre_write,
        .post_write = rk3588_grf_sd_clear,
    },
    GRF_RW(SD_DETECT_CNT, 0x3b0, 0x003fffff, 0x000003e8),
};

static const RegisterAccessInfo rk3588_sys_grf_regs[] = {
    GRF_HIWORD(WDT_CON0,     0x000, 0x0001, 0x0000),
    GRF_HIWORD(UART_CON0,    0x010, 0x01ff, 0x0000),
    GRF_HIWORD(UART_CON1,    0x014, 0x01ff, 0x0000),
    GRF_HIWORD(GIC_CON0,     0x0c0, 0xff02, 0x0002),
    GRF_HIWORD(MEMCFG_CON0,  0x200, 0xffff, 0x1410),
    GRF_HIWORD(MEMCFG_CON1,  0x204, 0xffff, 0x8010),
    GRF_HIWORD(MEMCFG_CON2,  0x208, 0x0007, 0x0000),
    GRF_HIWORD(MEMCFG_CON3,  0x20c, 0xffff, 0x0010),
    GRF_HIWORD(MEMCFG_CON4,  0x210, 0x00ff, 0x0011),
    GRF_HIWORD(MEMCFG_CON5,  0x214, 0xffff, 0x1410),
    GRF_HIWORD(MEMCFG_CON6,  0x218, 0xffff, 0x8010),
    GRF_HIWORD(MEMCFG_CON7,  0x21c, 0x0007, 0x0000),
    GRF_HIWORD(MEMCFG_CON8,  0x220, 0xffff, 0x0010),
    GRF_HIWORD(MEMCFG_CON9,  0x224, 0x00ff, 0x0011),
    GRF_HIWORD(MEMCFG_CON10, 0x228, 0xffff, 0x1410),
    GRF_HIWORD(MEMCFG_CON11, 0x22c, 0xffff, 0x8010),
    GRF_HIWORD(MEMCFG_CON12, 0x230, 0x0007, 0x0000),
    GRF_HIWORD(MEMCFG_CON13, 0x234, 0xffff, 0x0010),
    GRF_HIWORD(MEMCFG_CON14, 0x238, 0x00ff, 0x0011),
    GRF_HIWORD(MEMCFG_CON15, 0x23c, 0x00ff, 0x0008),
    GRF_HIWORD(MEMCFG_CON16, 0x240, 0xffff, 0x0010),
    GRF_HIWORD(MEMCFG_CON17, 0x244, 0x07ff, 0x0011),
    GRF_HIWORD(MEMCFG_CON18, 0x248, 0xffff, 0x8010),
    GRF_HIWORD(MEMCFG_CON19, 0x24c, 0xffff, 0x1410),
    GRF_HIWORD(MEMCFG_CON20, 0x250, 0x00ff, 0x0008),
    GRF_HIWORD(MEMCFG_CON21, 0x254, 0xffff, 0x1410),
    GRF_HIWORD(MEMCFG_CON22, 0x258, 0xffff, 0x0010),
    GRF_HIWORD(MEMCFG_CON23, 0x25c, 0x00ff, 0x0011),
    GRF_HIWORD(MEMCFG_CON24, 0x260, 0xffff, 0x2010),
    GRF_HIWORD(MEMCFG_CON26, 0x268, 0xffff, 0x8010),
    GRF_HIWORD(MEMCFG_CON27, 0x26c, 0x01ff, 0x0010),
    GRF_HIWORD(MEMCFG_CON28, 0x270, 0xffff, 0x1410),
    GRF_HIWORD(MEMCFG_CON29, 0x274, 0xffff, 0x0010),
    GRF_HIWORD(MEMCFG_CON30, 0x278, 0x00ff, 0x0011),
    GRF_HIWORD(MEMCFG_CON31, 0x27c, 0xffff, 0x2010),
    GRF_HIWORD(SOC_CON1,  0x304, 0xfc03, 0x0000),
    GRF_HIWORD(SOC_CON2,  0x308, 0xfff0, 0x8000),
    GRF_HIWORD(SOC_CON3,  0x30c, 0xffff, 0x0000),
    GRF_HIWORD(SOC_CON6,  0x318, 0xffc7, 0x4600),
    GRF_HIWORD(SOC_CON7,  0x31c, 0xffff, 0x0a00),
    GRF_HIWORD(SOC_CON8,  0x320, 0xffff, 0x0000),
    GRF_HIWORD(SOC_CON9,  0x324, 0xffff, 0x0000),
    GRF_HIWORD(SOC_CON10, 0x328, 0xffff, 0x0300),
    GRF_RW(SOC_CON11, 0x32c, UINT32_MAX, 0x00092820),
    GRF_HIWORD(SOC_CON12, 0x330, 0xffff, 0x0000),
    GRF_HIWORD(SOC_CON13, 0x334, 0xffff, 0x0000),
    GRF_RO(SOC_STATUS0, 0x380, 0),
    GRF_RO(SOC_STATUS1, 0x384, 0),
    GRF_RO(SOC_STATUS2, 0x388, 0),
    GRF_RO(SOC_STATUS3, 0x38c, 0),
    GRF_RO(OTP_KEY08, 0x500, 0),
    GRF_RO(OTP_KEY0D, 0x504, 0),
    GRF_RO(OTP_KEY0E, 0x508, 0),
    GRF_RO(CHIP_ID, A_SYS_CHIP_ID, 0x3588),
};

#undef GRF_HIWORD
#undef GRF_RW
#undef GRF_RO

static const MemoryRegionOps rk3588_grf_ops = {
    .read = register_read_memory,
    .write = register_write_memory,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = {
        .min_access_size = 4,
        .max_access_size = 4,
    },
    .impl = {
        .min_access_size = 4,
        .max_access_size = 4,
    },
};

static void rk3588_grf_reset_enter(Object *obj, ResetType type)
{
    RK3588GRFState *s = RK3588_GRF(obj);

    for (unsigned bank = 0; bank < RK3588_GRF_COUNT; bank++) {
        RegisterInfoArray *array = s->reg_array[bank];

        for (unsigned i = 0; i < array->num_elements; i++) {
            register_reset(array->r[i]);
        }
    }
}

static const VMStateDescription vmstate_rk3588_grf = {
    .name = TYPE_RK3588_GRF,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_2DARRAY(regs, RK3588GRFState,
                              RK3588_GRF_COUNT, RK3588_GRF_REG_WORDS),
        VMSTATE_END_OF_LIST(),
    },
};

static void rk3588_grf_init(Object *obj)
{
    RK3588GRFState *s = RK3588_GRF(obj);
    static const struct {
        const char *name;
        const RegisterAccessInfo *regs;
        unsigned count;
    } banks[] = {
        [RK3588_GRF_PMU0] = {
            "rk3588.pmu0-grf", rk3588_pmu0_grf_regs,
            ARRAY_SIZE(rk3588_pmu0_grf_regs),
        },
        [RK3588_GRF_PMU1] = {
            "rk3588.pmu1-grf", rk3588_pmu1_grf_regs,
            ARRAY_SIZE(rk3588_pmu1_grf_regs),
        },
        [RK3588_GRF_SYS] = {
            "rk3588.sys-grf", rk3588_sys_grf_regs,
            ARRAY_SIZE(rk3588_sys_grf_regs),
        },
    };

    for (unsigned bank = 0; bank < RK3588_GRF_COUNT; bank++) {
        s->reg_array[bank] = register_init_block32(
            DEVICE(obj), banks[bank].regs, banks[bank].count,
            s->regs_info[bank], s->regs[bank], &rk3588_grf_ops, false, 0x1000);
        s->reg_array[bank]->prefix = banks[bank].name;
        sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->reg_array[bank]->mem);
    }
}

static void rk3588_grf_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "RK3588 PMU0, PMU1 and SYS general register files";
    dc->vmsd = &vmstate_rk3588_grf;
    rc->phases.enter = rk3588_grf_reset_enter;
}

static const TypeInfo rk3588_grf_info = {
    .name = TYPE_RK3588_GRF,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(RK3588GRFState),
    .instance_init = rk3588_grf_init,
    .class_init = rk3588_grf_class_init,
};

static void rk3588_grf_register_types(void)
{
    type_register_static(&rk3588_grf_info);
}

type_init(rk3588_grf_register_types)
