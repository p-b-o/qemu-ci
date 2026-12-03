/*
 * RK3588 CPU power control and boot remapping
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * CPU power controls follow TF-A's rk3588/drivers/pmu implementation.
 * Boot remapping follows RK3588 TRM Part 1, section 1.1.
 * The crypto-disable latch follows TF-A's cold boot sequence; crypto
 * instruction gating is not modeled.
 * Peripheral power domains, suspend and security firewalls are not modeled.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/arm/rk3588.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "hw/misc/rk3588-pmu.h"
#include "migration/vmstate.h"
#include "target/arm/arm-powerctl.h"
#include "target/arm/cpregs.h"
#include "target/arm/internals.h"

#define PMU2_CPU_AUTO_PWR_CON0 0x8010
#define PMU2_CLUSTER_ST       0x8080
#define CORE_PM_EN            BIT(0)
#define CORE_PM_INT_WAKEUP_EN BIT(1)
#define CORE_PM_SFT_WAKEUP_EN BIT(3)
#define CORE_PWRDN_EN        BIT(0)
#define PMU0_SGRF_SOC_CON2    0x8
#define DSU_SGRF_SOC_CON4     0x10
#define DSU_CRYPTO_DISABLE    BIT(4)
#define RK3588_BOOT_ADDR      0xffff0000
#define RK3588_PMU_SRAM_SIZE  (8 * KiB)

struct RK3588PMUState {
    SysBusDevice parent_obj;
    ARMCPU *cpu[RK3588_NUM_CPUS];
    MemoryRegion pmu_regs;
    MemoryRegion pmu0_sgrf;
    MemoryRegion dsu_sgrf;
    MemoryRegion pmu_sram;
    MemoryRegion boot_remap;
    QEMUTimer power_timer;
    uint32_t cpu_auto[RK3588_NUM_CPUS];
    uint32_t remap;
    uint32_t crypto_disable;
};

static uint32_t rk3588_pmu_hiword(uint32_t old, uint32_t value, uint32_t mask)
{
    mask &= value >> 16;
    return (old & ~mask) | (value & mask);
}

static void rk3588_pmu_update_remap(RK3588PMUState *s)
{
    memory_region_set_enabled(&s->boot_remap, s->remap == 1);
}

static void rk3588_pmu_powerdown(void *opaque)
{
    RK3588PMUState *s = opaque;
    bool pending = false;

    for (unsigned i = 0; i < RK3588_NUM_CPUS; i++) {
        ARMCPU *cpu = s->cpu[i];

        if (!(s->cpu_auto[i] & CORE_PM_EN) ||
            (s->cpu_auto[i] & CORE_PM_INT_WAKEUP_EN) ||
            cpu->power_state != PSCI_ON) {
            continue;
        }
        /* Power removal follows the core's WFI acknowledgement. */
        if ((qatomic_read(&cpu->env.cp15.c15_power_control) & CORE_PWRDN_EN) &&
            qatomic_read(&cpu->env.halt_reason) == HALT_WFI) {
            arm_set_cpu_off(arm_cpu_mp_affinity(cpu));
        } else {
            pending = true;
        }
    }
    if (pending) {
        /* Poll the core's acknowledgement at one-microsecond intervals. */
        timer_mod(&s->power_timer,
                  qemu_clock_get_us(QEMU_CLOCK_VIRTUAL) + 1);
    }
}

static uint64_t rk3588_pmu_read(void *opaque, hwaddr addr, unsigned size)
{
    RK3588PMUState *s = opaque;
    uint32_t value = 0;

    if (addr == PMU2_CLUSTER_ST) {
        for (unsigned i = 0; i < RK3588_NUM_CPUS; i++) {
            if (s->cpu[i]->power_state == PSCI_OFF) {
                value |= BIT(i);
            }
        }
        return value;
    }
    if (addr >= PMU2_CPU_AUTO_PWR_CON0 &&
        addr < PMU2_CPU_AUTO_PWR_CON0 + 4 * RK3588_NUM_CPUS) {
        return s->cpu_auto[(addr - PMU2_CPU_AUTO_PWR_CON0) / 4];
    }
    qemu_log_mask(LOG_UNIMP, "%s: read at 0x%" HWADDR_PRIx "\n",
                  TYPE_RK3588_PMU, addr);
    return 0;
}

static void rk3588_pmu_write(void *opaque, hwaddr addr, uint64_t value,
                             unsigned size)
{
    RK3588PMUState *s = opaque;

    if (addr >= PMU2_CPU_AUTO_PWR_CON0 &&
        addr < PMU2_CPU_AUTO_PWR_CON0 + 4 * RK3588_NUM_CPUS) {
        unsigned i = (addr - PMU2_CPU_AUTO_PWR_CON0) / 4;
        uint32_t old = s->cpu_auto[i];

        s->cpu_auto[i] = rk3588_pmu_hiword(old, value,
                                          CORE_PM_EN | CORE_PM_INT_WAKEUP_EN |
                                          CORE_PM_SFT_WAKEUP_EN);
        if ((s->cpu_auto[i] & ~old) & CORE_PM_SFT_WAKEUP_EN) {
            arm_set_cpu_on_and_reset(arm_cpu_mp_affinity(s->cpu[i]));
        }
        timer_del(&s->power_timer);
        rk3588_pmu_powerdown(s);
        return;
    }
    qemu_log_mask(LOG_UNIMP, "%s: write at 0x%" HWADDR_PRIx
                  " = 0x%" PRIx64 "\n", TYPE_RK3588_PMU, addr, value);
}

static uint64_t rk3588_pmu0_sgrf_read(void *opaque, hwaddr addr, unsigned size)
{
    RK3588PMUState *s = opaque;

    if (addr == PMU0_SGRF_SOC_CON2) {
        return s->remap;
    }
    qemu_log_mask(LOG_UNIMP, "rk3588-pmu0-sgrf: read at 0x%" HWADDR_PRIx "\n",
                  addr);
    return 0;
}

static void rk3588_pmu0_sgrf_write(void *opaque, hwaddr addr, uint64_t value,
                                  unsigned size)
{
    RK3588PMUState *s = opaque;

    if (addr == PMU0_SGRF_SOC_CON2) {
        s->remap = rk3588_pmu_hiword(s->remap, value, 3);
        rk3588_pmu_update_remap(s);
        if (s->remap > 1) {
            qemu_log_mask(LOG_UNIMP, "rk3588-pmu: boot remap mode %u\n",
                          s->remap);
        }
        return;
    }
    qemu_log_mask(LOG_UNIMP, "rk3588-pmu0-sgrf: write at 0x%" HWADDR_PRIx "\n",
                  addr);
}

static uint64_t rk3588_dsu_sgrf_read(void *opaque, hwaddr addr, unsigned size)
{
    RK3588PMUState *s = opaque;

    if (addr == DSU_SGRF_SOC_CON4) {
        return s->crypto_disable;
    }
    qemu_log_mask(LOG_UNIMP, "rk3588-dsu-sgrf: read at 0x%" HWADDR_PRIx "\n",
                  addr);
    return 0;
}

static void rk3588_dsu_sgrf_write(void *opaque, hwaddr addr, uint64_t value,
                                 unsigned size)
{
    RK3588PMUState *s = opaque;

    if (addr == DSU_SGRF_SOC_CON4) {
        s->crypto_disable = rk3588_pmu_hiword(s->crypto_disable, value,
                                             DSU_CRYPTO_DISABLE);
        return;
    }
    qemu_log_mask(LOG_UNIMP, "rk3588-dsu-sgrf: write at 0x%" HWADDR_PRIx "\n",
                  addr);
}

/* c15_power_control is otherwise unused by the RK3588's A55/A76 CPUs. */
static uint64_t rk3588_cpupwrctlr_read(CPUARMState *env, const ARMCPRegInfo *ri)
{
    return qatomic_read(&env->cp15.c15_power_control);
}

static void rk3588_cpupwrctlr_write(CPUARMState *env, const ARMCPRegInfo *ri,
                                   uint64_t value)
{
    qatomic_set(&env->cp15.c15_power_control, value & CORE_PWRDN_EN);
}

static void rk3588_cpupwrctlr_reset(CPUARMState *env, const ARMCPRegInfo *ri)
{
    qatomic_set(&env->cp15.c15_power_control, 0);
}

static CPAccessResult rk3588_cpupwrctlr_access(CPUARMState *env,
                                             const ARMCPRegInfo *ri, bool read)
{
    if (!read) {
        int el = arm_current_el(env);

        /* ACTLR_EL2 and ACTLR_EL3 are RAZ/WI in these CPU models. */
        if (el < 2 && arm_is_el2_enabled(env)) {
            return CP_ACCESS_TRAP_EL2;
        }
        if (el < 3 && arm_feature(env, ARM_FEATURE_EL3)) {
            return CP_ACCESS_TRAP_EL3;
        }
    }
    return CP_ACCESS_OK;
}

static uint64_t rk3588_rmr_read(CPUARMState *env, const ARMCPRegInfo *ri)
{
    return 1; /* Reset into AArch64. */
}

static void rk3588_cpu_warm_reset(CPUState *cs, run_on_cpu_data data)
{
    cpu_reset(cs);
    /* A core warm reset leaves the CPU powered on. */
    cs->halted = 0;
    arm_set_cpu_power_state(ARM_CPU(cs), PSCI_ON);
}

static void rk3588_rmr_write(CPUARMState *env, const ARMCPRegInfo *ri,
                             uint64_t value)
{
    if (value & 2) {
        if (!(value & 1)) {
            qemu_log_mask(LOG_UNIMP, "rk3588: AArch32 reset is unsupported\n");
            return;
        }
        async_run_on_cpu(CPU(env_archcpu(env)), rk3588_cpu_warm_reset,
                         RUN_ON_CPU_NULL);
    }
}

#define PMU_OPS(name) \
    static const MemoryRegionOps name##_ops = { \
        .read = name##_read, .write = name##_write, \
        .endianness = DEVICE_LITTLE_ENDIAN, \
        .valid = { .min_access_size = 4, .max_access_size = 4 }, \
    }

PMU_OPS(rk3588_pmu);
PMU_OPS(rk3588_pmu0_sgrf);
PMU_OPS(rk3588_dsu_sgrf);

#undef PMU_OPS

static void rk3588_pmu_reset_enter(Object *obj, ResetType type)
{
    RK3588PMUState *s = RK3588_PMU(obj);

    timer_del(&s->power_timer);
    memset(s->cpu_auto, 0, sizeof(s->cpu_auto));
    s->remap = 0;
    s->crypto_disable = DSU_CRYPTO_DISABLE;
}

static void rk3588_pmu_reset_hold(Object *obj, ResetType type)
{
    rk3588_pmu_update_remap(RK3588_PMU(obj));
}

static void rk3588_pmu_realize(DeviceState *dev, Error **errp)
{
    RK3588PMUState *s = RK3588_PMU(dev);
    const ARMCPRegInfo cpupwrctlr = {
        .name = "CPUPWRCTLR_EL1", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 0, .crn = 15, .crm = 2, .opc2 = 7,
        .access = PL1_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .accessfn = rk3588_cpupwrctlr_access,
        .readfn = rk3588_cpupwrctlr_read,
        .writefn = rk3588_cpupwrctlr_write,
        .resetfn = rk3588_cpupwrctlr_reset,
    };
    const ARMCPRegInfo rmr = {
        .name = "RMR_EL3", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 6, .crn = 12, .crm = 0, .opc2 = 2,
        .access = PL3_RW,
        .type = ARM_CP_OVERRIDE | ARM_CP_IO | ARM_CP_NO_RAW,
        .readfn = rk3588_rmr_read, .writefn = rk3588_rmr_write,
    };

    for (unsigned i = 0; i < RK3588_NUM_CPUS; i++) {
        if (!s->cpu[i]) {
            error_setg(errp, "rk3588-pmu: cpu%u link is required", i);
            return;
        }
    }
    if (!memory_region_init_ram(&s->pmu_sram, OBJECT(dev), "rk3588.pmu-sram",
                                RK3588_PMU_SRAM_SIZE, errp)) {
        return;
    }
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->pmu_sram);
    memory_region_init_alias(&s->boot_remap, OBJECT(dev), "rk3588.pmu-remap",
                             &s->pmu_sram, 0, RK3588_PMU_SRAM_SIZE);
    rk3588_pmu_update_remap(s);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->boot_remap);

    for (unsigned i = 0; i < RK3588_NUM_CPUS; i++) {
        object_property_set_int(OBJECT(s->cpu[i]), "rvbar", RK3588_BOOT_ADDR,
                                &error_abort);
        define_one_arm_cp_reg(s->cpu[i], &rmr);
        define_one_arm_cp_reg(s->cpu[i], &cpupwrctlr);
    }
}

static void rk3588_pmu_init(Object *obj)
{
    RK3588PMUState *s = RK3588_PMU(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    timer_init_us(&s->power_timer, QEMU_CLOCK_VIRTUAL, rk3588_pmu_powerdown, s);
    memory_region_init_io(&s->pmu_regs, obj, &rk3588_pmu_ops, s,
                          "rk3588.pmu", 64 * KiB);
    sysbus_init_mmio(sbd, &s->pmu_regs);
    memory_region_init_io(&s->pmu0_sgrf, obj, &rk3588_pmu0_sgrf_ops, s,
                          "rk3588.pmu0-sgrf", 8 * KiB);
    sysbus_init_mmio(sbd, &s->pmu0_sgrf);
    memory_region_init_io(&s->dsu_sgrf, obj, &rk3588_dsu_sgrf_ops, s,
                          "rk3588.dsu-sgrf", 4 * KiB);
    sysbus_init_mmio(sbd, &s->dsu_sgrf);
}

static void rk3588_pmu_finalize(Object *obj)
{
    RK3588PMUState *s = RK3588_PMU(obj);

    timer_del(&s->power_timer);
}

#define PMU_CPU_LINK(n) \
    DEFINE_PROP_LINK("cpu" #n, RK3588PMUState, cpu[n], TYPE_ARM_CPU, ARMCPU *)

static const Property rk3588_pmu_properties[] = {
    PMU_CPU_LINK(0), PMU_CPU_LINK(1), PMU_CPU_LINK(2), PMU_CPU_LINK(3),
    PMU_CPU_LINK(4), PMU_CPU_LINK(5), PMU_CPU_LINK(6), PMU_CPU_LINK(7),
};

#undef PMU_CPU_LINK

static const VMStateDescription vmstate_rk3588_pmu = {
    .name = TYPE_RK3588_PMU,
    .unmigratable = true,
};

static void rk3588_pmu_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->realize = rk3588_pmu_realize;
    dc->desc = "RK3588 CPU power control and boot remapping";
    dc->user_creatable = false;
    dc->vmsd = &vmstate_rk3588_pmu;
    rc->phases.enter = rk3588_pmu_reset_enter;
    rc->phases.hold = rk3588_pmu_reset_hold;
    device_class_set_props(dc, rk3588_pmu_properties);
}

static const TypeInfo rk3588_pmu_info = {
    .name = TYPE_RK3588_PMU,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(RK3588PMUState),
    .instance_init = rk3588_pmu_init,
    .instance_finalize = rk3588_pmu_finalize,
    .class_init = rk3588_pmu_class_init,
};

static void rk3588_pmu_register_types(void)
{
    type_register_static(&rk3588_pmu_info);
}

type_init(rk3588_pmu_register_types)
