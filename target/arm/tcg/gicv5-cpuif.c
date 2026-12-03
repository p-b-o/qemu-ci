/*
 * GICv5 CPU interface
 *
 * Copyright (c) 2025 Linaro Limited
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * The cpu interface is defined in IHI 111701
 * (ARM Generic Interrupt Controller Architecture Specification,
 * GIC architecture version 5):
 * https://developer.arm.com/documentation/111701/latest
 */

#include "qemu/osdep.h"
#include "cpu.h"
#include "internals.h"
#include "cpregs.h"
#include "hw/intc/arm_gicv5_stream.h"
#include "trace.h"

FIELD(GIC_CDPRI, ID, 0, 24)
FIELD(GIC_CDPRI, TYPE, 29, 3)
FIELD(GIC_CDPRI, PRIORITY, 35, 5)

FIELD(GIC_CDDI, ID, 0, 24)
FIELD(GIC_CDDI, TYPE, 29, 3)

FIELD(GIC_CDDIS, ID, 0, 24)
FIELD(GIC_CDDIS, TYPE, 29, 3)

FIELD(GIC_CDEN, ID, 0, 24)
FIELD(GIC_CDEN, TYPE, 29, 3)

FIELD(GIC_CDAFF, ID, 0, 24)
FIELD(GIC_CDAFF, IRM, 28, 1)
FIELD(GIC_CDAFF, TYPE, 29, 3)
FIELD(GIC_CDAFF, IAFFID, 32, 16)

FIELD(GIC_CDPEND, ID, 0, 24)
FIELD(GIC_CDPEND, TYPE, 29, 3)
FIELD(GIC_CDPEND, PENDING, 32, 1)

FIELD(GIC_VDPEND, ID, 0, 24)
FIELD(GIC_VDPEND, TYPE, 29, 3)
FIELD(GIC_VDPEND, VM, 32, 16)
FIELD(GIC_VDPEND, PENDING, 63, 1)

FIELD(GIC_CDHM, ID, 0, 24)
FIELD(GIC_CDHM, TYPE, 29, 3)
FIELD(GIC_CDHM, HM, 32, 1)

FIELD(GIC_CDRCFG, ID, 0, 24)
FIELD(GIC_CDRCFG, TYPE, 29, 3)

FIELD(GICR_CDIA, ID, 0, 24)
FIELD(GICR_CDIA, TYPE, 29, 3)
FIELD(GICR_CDIA, VALID, 32, 1)

FIELD(ICC_IDR0_EL1, ID_BITS, 0, 4)
FIELD(ICC_IDR0_EL1, PRI_BITS, 4, 4)
FIELD(ICC_IDR0_EL1, GCIE_LEGACY, 8, 4)

FIELD(ICC_CR0, EN, 0, 1)
FIELD(ICC_CR0, LINK, 1, 1)
FIELD(ICC_CR0, LINK_IDLE, 2, 1)
FIELD(ICC_CR0, IPPT, 32, 6)
FIELD(ICC_CR0, PID, 38, 1)

FIELD(ICC_PCR, PRIORITY, 0, 5)

FIELD(ICC_HPPIR_EL1, ID, 0, 24)
FIELD(ICC_HPPIR_EL1, TYPE, 29, 3)
FIELD(ICC_HPPIR_EL1, HPPIV, 32, 1)

FIELD(ICH_VMCR_EL2, EN, 0, 1)
FIELD(ICH_VMCR_EL2, VPMR, 27, 5)

FIELD(ICH_VCTLR_EL2, EN, 0, 1)
FIELD(ICH_VCTLR_EL2, V3, 1, 1)

FIELD(ICH_CONTEXTR_EL2, VM, 0, 16)
FIELD(ICH_CONTEXTR_EL2, VPE, 32, 16)
FIELD(ICH_CONTEXTR_EL2, DBPM, 55, 5)
FIELD(ICH_CONTEXTR_EL2, DB, 60, 1)
FIELD(ICH_CONTEXTR_EL2, IRICHPPIDIS, 61, 1)
FIELD(ICH_CONTEXTR_EL2, F, 62, 1)
FIELD(ICH_CONTEXTR_EL2, V, 63, 1)

/*
 * We implement 24 bits of interrupt ID, the mandated 5 bits of priority,
 * and no legacy GICv3.3 vcpu interface (yet)
 */
#define QEMU_ICC_IDR0 \
    ((4 << R_ICC_IDR0_EL1_PRI_BITS_SHIFT) |     \
     (1 << R_ICC_IDR0_EL1_ID_BITS_SHIFT))

/*
 * PPI handling modes are fixed and not software configurable.
 * R_CFSKX defines them for the architected PPIs: they are all Level,
 * except that PPI 24 (CTIIRQ) is IMPDEF and PPI 3 (SW_PPI) is Edge.
 * For unimplemented PPIs the field is RES0.  The PPI register bits
 * are 1 for Level and 0 for Edge.
 */
#define PPI_HMR0_RESET (~(1ULL << GICV5_PPI_SW_PPI))
#define PPI_HMR1_RESET (~0ULL)

static GICv5Common *gicv5_get_gic(CPUARMState *env)
{
    return env->gicv5.gicv5state;
}

/*
 * Return true if GIC virtual interface legacy operation is enabled.
 * We don't currently implement FEAT_GCIE_LEGACY.
 */
static bool gicv5_legacy_enabled(CPUARMState *env)
{
    return false;
}

static bool gicv5_icv_access(CPUARMState *env)
{
    /*
     * Return true if ICC_*_EL1 accesses should redirect to ICV_*_EL1
     * (i.e. we are in a hypervisor guest). Note that unlike GICv3 we
     * don't need to care about HCR_FMO. See I_XVDWC.
     */
    return arm_current_el(env) == 1 && (arm_hcr_el2_eff(env) & HCR_IMO) &&
            !gicv5_legacy_enabled(env);
}

static GICv5Domain gicv5_logical_domain(CPUARMState *env)
{
    /*
     * Return the Logical Interrupt Domain, which is the one associated
     * with the security state selected by the SCR_EL3.{NS,NSE} bits
     */
    switch (arm_security_space_below_el3(env)) {
    case ARMSS_Secure:
        return GICV5_ID_S;
    case ARMSS_NonSecure:
        return GICV5_ID_NS;
    case ARMSS_Realm:
        return GICV5_ID_REALM;
    default:
        g_assert_not_reached();
    }
}

static GICv5Domain gicv5_current_phys_domain(CPUARMState *env)
{
    /*
     * Return the Current Physical Interrupt Domain as
     * defined by R_ZFCXM.
     */
    if (arm_current_el(env) == 3) {
        return GICV5_ID_EL3;
    }
    return gicv5_logical_domain(env);
}

static GICv5Domain gicv5_domain_for_insn(CPUARMState *env,
                                         const ARMCPRegInfo *ri,
                                         bool *virtual)
{
    /*
     * Return the domain and virtual flag to use when GIC system insns
     * result in commands to the IRS.
     *
     * GIC system insns come in several families where the prefix of
     * the name indicates which interrupt domain they operate on:
     *
     * LD* commands (opc1 == 6) operate on the logical interrupt domain.
     * VD* commands (opc1 == 4) operate on the virtual interrupt domain,
     *   which is the domain of the current resident VM, which is the
     *   the logical interrupt domain but with the virtual flag set.
     * CD* commands (opc1 == 0) operate on the current domain, which is
     *   the virtual one if ICC accesses redirect to ICV, and the
     *   current physical interrupt domain otherwise.
     *
     * Returns the domain to use, and updates *virtual to return
     * whether this is the virtual interrupt domain. The caller can
     * then pass domain and virtual directly to the IRS functions.
     */
    bool logical = ri->opc1 == 6;

    *virtual = ri->opc1 == 4 || gicv5_icv_access(env);

    if (logical || *virtual) {
        return gicv5_logical_domain(env);
    }
    return gicv5_current_phys_domain(env);
}

static uint64_t gic_virt_dvi_mask(CPUARMState *env, int reg)
{
    /*
     * Return the mask of bits of virtual PPIs which are being direct
     * injected. 'reg' is which of the two ICH_PPI_DVIR<n>_EL2 regs we
     * are dealing with.
     *
     * The complexity here comes from the requirement when doing
     * nested virtualization to redirect injected EL1 timer PPIs so
     * that they appear with the PPI numbers that the inner hypervisor
     * expects (see R_GYGNW).
     *
     * Note that the ICH_PPI_DVIRn bits correspond to physical PPIs;
     * the ICH_PPI_HVIRn bits correspond to virtual PPIs.
     */
    uint64_t dvi_mask = env->gicv5_cpuif.ich_ppi_dvi[reg];

    if (reg == 0 &&
        (arm_hcr_el2_eff(env) & (HCR_NV | HCR_NV1)) == HCR_NV) {
        if (arm_is_secure_below_el3(env)) {
            /*
             * If we are injecting phys PPI 30, it appears as virtual
             * PPI 20; phys PPI 27 appears as virtual PPI 19.  Note
             * that if we are not injecting the phys PPI 30/27 then
             * the guest is allowed to configure phys PPI 20 to
             * direct-inject to virt PPI 20 if it likes.
             */
            if (extract64(dvi_mask, 30, 1)) {
                dvi_mask |= 1 << 20;
            }
            if (extract64(dvi_mask, 27, 1)) {
                dvi_mask |= 1 << 19;
            }
        } else {
            /* phys PPI 30 -> vPPI 26; phys PPI 27 -> vPPI 28 */
            if (extract64(dvi_mask, 30, 1)) {
                dvi_mask |= 1 << 26;
            }
            if (extract64(dvi_mask, 27, 1)) {
                dvi_mask |= 1 << 28;
            }
        }
        /* We aren't direct injecting to virtual PPIs 30 or 27 */
        dvi_mask &= ~((1 << 30) | (1 << 27));
    }

    /*
     * Now we've converted dvi_mask to virtual PPIs, fold in
     * ICH_PPI_HVIR<n>_EL2: if the vPPI is hidden it can't be
     * direct-injected to.
     */
    dvi_mask &= ~env->gicv5_cpuif.ich_ppi_hvi[reg];
    return dvi_mask;
}

static uint64_t gic_virt_ppi_pending(CPUARMState *env, int reg)
{
    /*
     * Return the pending state of the virtual PPIs; this is the
     * combination of the ICH_PPI_PENDR<n>_EL2 state and the pending
     * state of the physical PPIs which are being direct-injected.
     */
    uint64_t dvi_pend = env->gicv5_cpuif.ppi_pend[reg];
    uint64_t ppi_dvi = env->gicv5_cpuif.ich_ppi_dvi[reg];
    uint64_t dvi_mask = gic_virt_dvi_mask(env, reg);

    if (reg == 0 &&
        (arm_hcr_el2_eff(env) & (HCR_NV | HCR_NV1)) == HCR_NV) {
        if (arm_is_secure_below_el3(env)) {
            /* 30 -> 20 and 27 -> 19 */
            if (extract64(ppi_dvi, 30, 1)) {
                dvi_pend = deposit64(dvi_pend, 20, 1,
                                     extract64(dvi_pend, 30, 1));
            }
            if (extract64(ppi_dvi, 27, 1)) {
                dvi_pend = deposit64(dvi_pend, 19, 1,
                                     extract64(dvi_pend, 27, 1));
            }
        } else {
            /* 30 -> 26 and 27 -> 28 */
            if (extract64(ppi_dvi, 30, 1)) {
                dvi_pend = deposit64(dvi_pend, 26, 1,
                                     extract64(dvi_pend, 30, 1));
            }
            if (extract64(ppi_dvi, 27, 1)) {
                dvi_pend = deposit64(dvi_pend, 28, 1,
                                     extract64(dvi_pend, 27, 1));
            }
        }
        dvi_pend &= ~((1 << 30) | (1 << 27));
    }
    dvi_pend &= dvi_mask;
    return (env->gicv5_cpuif.ich_ppi_pend[reg] & ~dvi_mask) | dvi_pend;
}

static uint64_t gic_running_prio(CPUARMState *env, GICv5Domain domain)
{
    /*
     * Return the current running priority; this is the lowest set bit in
     * the Active Priority Register, or the idle priority if none (D_XMBQZ)
     */
    uint64_t hap = ctz64(env->gicv5_cpuif.icc_apr[domain]);
    return hap < 32 ? hap : PRIO_IDLE;
}

static uint64_t gic_virt_running_prio(CPUARMState *env)
{
    /* Return the current virtual running priority */
    uint64_t hap = ctz64(env->gicv5_cpuif.ich_apr_el2);
    return hap < 32 ? hap : PRIO_IDLE;
}

static GICv5PendingIrq gic_hppi(CPUARMState *env, GICv5Domain domain)
{
    /*
     * Return the current highest priority pending interrupt for the
     * specified domain, if it has sufficient priority to preempt.
     * If there is no interrupt that can preempt we signal this by
     * returning a struct with prio == PRIO_IDLE.
     */

    GICv5Common *gic = gicv5_get_gic(env);
    GICv5PendingIrq best, irs_hppi;

    if (!(env->gicv5_cpuif.icc_cr0[domain] & R_ICC_CR0_EN_MASK)) {
        /* If cpuif is disabled there is no HPPI */
        return GICV5_PENDING_IRQ_NONE;
    }

    irs_hppi = gicv5_get_hppi(gic, domain, false, env->gicv5.cpuidx);

    /*
     * If the best PPI and the best interrupt from the IRS have the
     * same priority, it's IMPDEF which we pick (R_VVBPS). We choose
     * the PPI.
     */
    if (env->gicv5_cpuif.ppi_hppi[domain].prio <= irs_hppi.prio) {
        best = env->gicv5_cpuif.ppi_hppi[domain];
    } else {
        best = irs_hppi;
    }

    /*
     * D_MSQKF: an interrupt has sufficient priority if its priority
     * is higher than the current running priority and equal to or
     * higher than the priority mask.
     */
    if (best.prio == PRIO_IDLE ||
        best.prio > env->gicv5_cpuif.icc_pcr[domain] ||
        best.prio >= gic_running_prio(env, domain)) {
        return GICV5_PENDING_IRQ_NONE;
    }
    return best;
}

static bool gic_get_irs_virt_hppi(CPUARMState *env)
{
    /*
     * Return true if we should ask the IRS for its candidate virtual
     * HPPI. We do this only if we have a resident VPE and are not
     * ignoring IRS candidate HPPIs because of IRICHPPIDIS.
     */
    uint64_t ich_contextr_el2 = env->gicv5_cpuif.ich_contextr_el2;

    return (ich_contextr_el2 & R_ICH_CONTEXTR_EL2_V_MASK) &&
        !(ich_contextr_el2 & R_ICH_CONTEXTR_EL2_IRICHPPIDIS_MASK);
}

static GICv5PendingIrq gic_virt_hppi(CPUARMState *env)
{
    /*
     * Return the current highest priority pending interrupt for the
     * virtual interrupt domain, if it has sufficient priority to
     * preempt.  If there is no interrupt that can preempt we signal
     * this by returning a struct with prio == PRIO_IDLE.
     */
    GICv5PendingIrq best, irs_hppi;

    /*
     * R_ZKPVN: No virtual HPPI if EL2 is not implemented and enabled
     * in the Security state identified by SCR_EL3.{NSE,NS}, or if the
     * enable bits in ICV_CR0_EL1 (stored in VMCR_EL2) or
     * ICH_VCTLR_EL2 are 0.
     */
    if (!arm_is_el2_enabled(env) ||
        !(env->gicv5_cpuif.ich_vctlr_el2 & R_ICH_VCTLR_EL2_EN_MASK) ||
        !(env->gicv5_cpuif.ich_vmcr_el2 & R_ICH_VMCR_EL2_EN_MASK)) {
        return GICV5_PENDING_IRQ_NONE;
    }

    if (gic_get_irs_virt_hppi(env)) {
        GICv5Common *gic = gicv5_get_gic(env);
        GICv5Domain domain = gicv5_logical_domain(env);

        irs_hppi = gicv5_get_hppi(gic, domain, true, env->gicv5.cpuidx);
    } else {
        irs_hppi = GICV5_PENDING_IRQ_NONE;
    }

    /*
     * If the best PPI and the best interrupt from the IRS have the
     * same priority, it's IMPDEF which we pick (R_VVBPS). We choose
     * the PPI.
     */
    if (env->gicv5_cpuif.virt_ppi_hppi.prio <= irs_hppi.prio) {
        best = env->gicv5_cpuif.virt_ppi_hppi;
    } else {
        best = irs_hppi;
    }

    /*
     * D_MSQKF: an interrupt has sufficient priority if its priority
     * is higher than the current running priority and equal to or
     * higher than the priority mask.
     */
    if (best.prio == PRIO_IDLE ||
        best.prio > FIELD_EX64(env->gicv5_cpuif.ich_vmcr_el2, ICH_VMCR_EL2, VPMR) ||
        best.prio >= gic_virt_running_prio(env)) {
        return GICV5_PENDING_IRQ_NONE;
    }
    return best;
}

static void gicv5_update_irq_fiq(CPUARMState *env)
{
    /*
     * Update whether we are signalling IRQ or FIQ based on the
     * current state of the CPU interface (and in particular on the
     * HPPI information from the IRS and for the PPIs for each
     * interrupt domain);
     *
     * The logic here for IRQ and FIQ is defined by rules R_QLGBG and
     * R_ZGHMN; whether to signal with superpriority is defined by
     * rule R_CSBDX.
     *
     * For the moment, we do not consider preemptive interrupts,
     * because these only occur when there is a HPPI of sufficient
     * priority for another interrupt domain, and we only support EL1
     * and the NonSecure interrupt domain currently.
     *
     * NB: when we handle more than just EL1 we will need to arrange
     * to call this function to re-evaluate the IRQ and FIQ state when
     * we change EL.
     */
    GICv5PendingIrq current_hppi;
    bool irq, fiq, superpriority;

    /*
     * We will never signal FIQ because FIQ is for preemptive
     * interrupts or for EL3 HPPIs.
     */
    fiq = false;

    /*
     * We signal IRQ when we are not signalling FIQ and there is a
     * HPPI of sufficient priority for the current domain. It has
     * Superpriority if its priority is 0 (in which case it is
     * CPU_INTERRUPT_NMI rather than CPU_INTERRUPT_HARD).
     */
    current_hppi = gic_hppi(env, gicv5_current_phys_domain(env));
    superpriority = current_hppi.prio == 0;
    irq = current_hppi.prio != PRIO_IDLE && !superpriority;

    /*
     * Unlike a GICv3 or GICv2, there is no external IRQ or FIQ line
     * to the CPU. Instead we directly signal the interrupt via
     * arm_cpu_set_irq().
     */
    trace_gicv5_update_irq_fiq(irq, fiq, superpriority);
    arm_cpu_set_irq(env_archcpu(env), ARM_CPU_IRQ, irq);
    arm_cpu_set_irq(env_archcpu(env), ARM_CPU_FIQ, fiq);
    arm_cpu_set_irq(env_archcpu(env), ARM_CPU_NMI, superpriority);
}

static void gicv5_update_virq_vfiq(CPUARMState *env)
{
    /*
     * Update whether we are signalling VIRQ or VFIQ based on the
     * current state of the CPU interface.
     */
    GICv5PendingIrq current_hppi;
    bool virq, superpriority;

    /*
     * Only the legacy vCPU interface signals VFIQ, and we don't
     * implement that yet. So we leave ARM_CPU_VFIQ and ARM_CPU_VFNMI
     * at their default unasserted levels.
     */

    /*
     * We signal VIRQ if there is a HPPI of sufficient priority for
     * the virtual interrupt domain. It has Superpriority if its
     * priority is 0 (in which case it is CPU_INTERRUPT_VINMI).
     */
    current_hppi = gic_virt_hppi(env);
    superpriority = current_hppi.prio == 0;
    virq = current_hppi.prio != PRIO_IDLE && !superpriority;

    trace_gicv5_update_virq_vfiq(virq, superpriority);
    arm_cpu_set_irq(env_archcpu(env), ARM_CPU_VIRQ, virq);
    arm_cpu_set_irq(env_archcpu(env), ARM_CPU_VINMI, superpriority);
}

static void gic_recalc_ppi_hppi(CPUARMState *env)
{
    /*
     * Recalculate the HPPI PPI: this is the best PPI which is
     * enabled, pending and not active.
     */
    for (int i = 0; i < ARRAY_SIZE(env->gicv5_cpuif.ppi_hppi); i++) {
        env->gicv5_cpuif.ppi_hppi[i] = GICV5_PENDING_IRQ_NONE;
    };

    for (int i = 0; i < ARRAY_SIZE(env->gicv5_cpuif.ppi_active); i++) {
        uint64_t en_pend_nact = env->gicv5_cpuif.ppi_enable[i] &
            env->gicv5_cpuif.ppi_pend[i] &
            ~env->gicv5_cpuif.ppi_active[i];

        while (en_pend_nact) {
            /*
             * When EL3 is supported ICC_PPI_DOMAINR<n>_EL3 tells us
             * the domain of each PPI. While we only support EL1, the
             * domain is always NS.
             */
            GICv5Domain ppi_domain = GICV5_ID_NS;
            uint8_t prio;
            int ppi;
            int bit = ctz64(en_pend_nact);

            en_pend_nact &= ~(1ULL << bit);

            ppi = i * 64 + bit;
            prio = extract64(env->gicv5_cpuif.ppi_priority[ppi / 8],
                             (ppi & 7) * 8, 5);

            if (prio < env->gicv5_cpuif.ppi_hppi[ppi_domain].prio) {
                uint32_t intid = 0;

                intid = FIELD_DP32(intid, INTID, ID, ppi);
                intid = FIELD_DP32(intid, INTID, TYPE, GICV5_PPI);
                env->gicv5_cpuif.ppi_hppi[ppi_domain].intid = intid;
                env->gicv5_cpuif.ppi_hppi[ppi_domain].prio = prio;
            }
        }
    }

    for (int i = 0; i < ARRAY_SIZE(env->gicv5_cpuif.ppi_hppi); i++) {
        trace_gicv5_recalc_ppi_hppi(i,
                                    env->gicv5_cpuif.ppi_hppi[i].intid,
                                    env->gicv5_cpuif.ppi_hppi[i].prio);
    }
    gicv5_update_irq_fiq(env);
}

static void gic_recalc_virt_ppi_hppi(CPUARMState *env)
{
    /*
     * Recalculate the HPPI PPI for the virtual interrupt domain: this is
     * the best PPI which is enabled, pending and not active.
     */
    env->gicv5_cpuif.virt_ppi_hppi = GICV5_PENDING_IRQ_NONE;

    for (int i = 0; i < ARRAY_SIZE(env->gicv5_cpuif.ich_ppi_active); i++) {
        uint64_t en_pend_nact = env->gicv5_cpuif.ich_ppi_enable[i] &
            gic_virt_ppi_pending(env, i) &
            ~env->gicv5_cpuif.ich_ppi_active[i];

        while (en_pend_nact) {
            uint8_t prio;
            int ppi;
            int bit = ctz64(en_pend_nact);

            en_pend_nact &= ~(1ULL << bit);

            ppi = i * 64 + bit;
            prio = extract64(env->gicv5_cpuif.ich_ppi_priority[ppi / 8],
                             (ppi & 7) * 8, 5);

            if (prio < env->gicv5_cpuif.virt_ppi_hppi.prio) {
                uint32_t intid = 0;

                intid = FIELD_DP32(intid, INTID, ID, ppi);
                intid = FIELD_DP32(intid, INTID, TYPE, GICV5_PPI);
                env->gicv5_cpuif.virt_ppi_hppi.intid = intid;
                env->gicv5_cpuif.virt_ppi_hppi.prio = prio;
            }
        }
    }

    trace_gicv5_recalc_virt_ppi_hppi(env->gicv5_cpuif.virt_ppi_hppi.intid,
                                     env->gicv5_cpuif.virt_ppi_hppi.prio);

    gicv5_update_virq_vfiq(env);
}

void gicv5_forward_interrupt(ARMCPU *cpu, GICv5Domain domain, bool virtual)
{
    /*
     * IRS HPPI has changed: recalculate the IRQ/FIQ levels by
     * combining the IRS HPPI with the PPI HPPI.
     * If this is a virtual interrupt, do similarly for VIRQ/VFIQ.
     */
    if (virtual) {
        /*
         * We don't need to check here for a mismatch between domain
         * and the domain of the resident VPE, because that will
         * be checked when gic_virt_hppi() calls back into the IRS.
         */
        gicv5_update_virq_vfiq(&cpu->env);
    } else {
        gicv5_update_irq_fiq(&cpu->env);
    }
}

static void gic_recalc_virt_ppi_hppi_for_dvi(CPUARMState *env, int reg,
                                             uint64_t mask)
{
    /*
     * Called after the physical PPI pending state has changed for the
     * PPIs indicated by the mask and reg arguments.  If any of these
     * PPIs are direct-injected, we need to recalculate the virtual
     * HPPI.
     *
     * It is possible that even if the DVI bit is set we might not
     * actually be direct-injecting the PPI (e.g. if HVI is set, or if
     * timer-PPI redirection means we're ignoring this DVI bit), but
     * if so the recalculation will just do nothing. These cases are
     * "the guest did something valid but odd" in that it set a DVI
     * bit it knew wasn't going to have any effect, so not worth
     * trying to catch early.
     */
    if (env->gicv5_cpuif.ich_ppi_dvi[reg] & mask) {
        gic_recalc_virt_ppi_hppi(env);
    }
}

void gicv5_update_ppi_state(CPUARMState *env, int ppi, bool level)
{
    /*
     * Update the state of the given PPI (which is connected to some
     * CPU-internal source of interrupts, like the timers).  We can
     * assume that the PPI is fixed as level-triggered, which means
     * that its pending state exactly tracks the input (and the guest
     * cannot separately change the pending state, because the pending
     * bits are RO).
     */
    int oldlevel;

    if (!cpu_isar_feature(aa64_gcie, env_archcpu(env))) {
        return;
    }

    /* The architected PPIs are 0..63, so in the first PPI register. */
    assert(ppi >= 0 && ppi < 64);
    oldlevel = extract64(env->gicv5_cpuif.ppi_pend[0], ppi, 1);
    if (oldlevel != level) {
        trace_gicv5_update_ppi_state(ppi, level);

        env->gicv5_cpuif.ppi_pend[0] =
            deposit64(env->gicv5_cpuif.ppi_pend[0], ppi, 1, level);
        gic_recalc_ppi_hppi(env);
        gic_recalc_virt_ppi_hppi_for_dvi(env, 0, 1ULL << ppi);
    }
}

void gicv5_update_on_hcr_nv_change(CPUARMState *env)
{
    /* HCR_EL2.{NV,NV1} changed, which affects DVI timer PPI remapping */
    if (!cpu_isar_feature(aa64_gcie, env_archcpu(env))) {
        return;
    }
    gic_recalc_virt_ppi_hppi(env);
}

void gicv5_update_on_scr_ns_change(CPUARMState *env)
{
    /* SCR_EL3.NS changed, which affects DVI timer PPI remapping */
    if (!cpu_isar_feature(aa64_gcie, env_archcpu(env))) {
        return;
    }
    gic_recalc_virt_ppi_hppi(env);
}

static void gic_cddis_write(CPUARMState *env, const ARMCPRegInfo *ri,
                            uint64_t value)
{
    GICv5Common *gic = gicv5_get_gic(env);
    GICv5IntType type = FIELD_EX64(value, GIC_CDDIS, TYPE);
    uint32_t id = FIELD_EX64(value, GIC_CDDIS, ID);
    bool virtual;
    GICv5Domain domain = gicv5_domain_for_insn(env, ri, &virtual);

    gicv5_set_enabled(gic, id, false, domain, type, virtual, env->gicv5.cpuidx);
}

static void gic_cden_write(CPUARMState *env, const ARMCPRegInfo *ri,
                           uint64_t value)
{
    GICv5Common *gic = gicv5_get_gic(env);
    GICv5IntType type = FIELD_EX64(value, GIC_CDEN, TYPE);
    uint32_t id = FIELD_EX64(value, GIC_CDEN, ID);
    bool virtual;
    GICv5Domain domain = gicv5_domain_for_insn(env, ri, &virtual);

    gicv5_set_enabled(gic, id, true, domain, type, virtual, env->gicv5.cpuidx);
}

static void gic_cdpri_write(CPUARMState *env, const ARMCPRegInfo *ri,
                            uint64_t value)
{
    GICv5Common *gic = gicv5_get_gic(env);
    uint8_t priority = FIELD_EX64(value, GIC_CDPRI, PRIORITY);
    GICv5IntType type = FIELD_EX64(value, GIC_CDPRI, TYPE);
    uint32_t id = FIELD_EX64(value, GIC_CDPRI, ID);
    bool virtual;
    GICv5Domain domain = gicv5_domain_for_insn(env, ri, &virtual);

    gicv5_set_priority(gic, id, priority, domain, type, virtual,
                       env->gicv5.cpuidx);
}

static void gic_cdaff_write(CPUARMState *env, const ARMCPRegInfo *ri,
                            uint64_t value)
{
    GICv5Common *gic = gicv5_get_gic(env);
    uint32_t iaffid = FIELD_EX64(value, GIC_CDAFF, IAFFID);
    GICv5RoutingMode irm = FIELD_EX64(value, GIC_CDAFF, IRM);
    GICv5IntType type = FIELD_EX64(value, GIC_CDAFF, TYPE);
    uint32_t id = FIELD_EX64(value, GIC_CDAFF, ID);
    bool virtual;
    GICv5Domain domain = gicv5_domain_for_insn(env, ri, &virtual);

    gicv5_set_target(gic, id, iaffid, irm, domain, type, virtual,
                     env->gicv5.cpuidx);
}

static void gic_cdpend_write(CPUARMState *env, const ARMCPRegInfo *ri,
                             uint64_t value)
{
    GICv5Common *gic = gicv5_get_gic(env);
    bool pending = FIELD_EX64(value, GIC_CDPEND, PENDING);
    GICv5IntType type = FIELD_EX64(value, GIC_CDPEND, TYPE);
    uint32_t id = FIELD_EX64(value, GIC_CDPEND, ID);
    bool virtual;
    GICv5Domain domain = gicv5_domain_for_insn(env, ri, &virtual);
    uint32_t vm = 0;

    if (virtual) {
        if (ri->opc1 == 4) {
            /*
             * GIC VDPEND has a VM argument field, and PENDING
             * is in a different bit location to normal
             */
            vm = FIELD_EX64(value, GIC_VDPEND, VM);
            pending = FIELD_EX64(value, GIC_VDPEND, PENDING);
        } else {
            /*
             * GIC CDPEND for the virtual interrupt domain operates on
             * the VM for the resident VPE. Our implementation of
             * ICH_CONTEXTR_EL2 means we can trust that if the V bit
             * is set the VM field is the right one.
             */
            if (FIELD_EX64(env->gicv5_cpuif.ich_contextr_el2,
                           ICH_CONTEXTR_EL2, V)) {
                vm = FIELD_EX64(env->gicv5_cpuif.ich_contextr_el2,
                                ICH_CONTEXTR_EL2, VM);
            } else {
                /* no resident VPE: instruction is a NOP */
                return;
            }
        }
    }

    gicv5_set_pending(gic, id, pending, domain, type, virtual, vm,
                      env->gicv5.cpuidx);
}

static void gic_cdrcfg_write(CPUARMState *env, const ARMCPRegInfo *ri,
                             uint64_t value)
{
    GICv5Common *gic = gicv5_get_gic(env);
    GICv5IntType type = FIELD_EX64(value, GIC_CDRCFG, TYPE);
    uint32_t id = FIELD_EX64(value, GIC_CDRCFG, ID);
    bool virtual;
    GICv5Domain domain = gicv5_domain_for_insn(env, ri, &virtual);

    env->gicv5_cpuif.icc_icsr_el1 =
        gicv5_request_config(gic, id, domain, type, virtual, env->gicv5.cpuidx);
}

static void gic_cdhm_write(CPUARMState *env, const ARMCPRegInfo *ri,
                           uint64_t value)
{
    GICv5Common *gic = gicv5_get_gic(env);
    GICv5HandlingMode hm = FIELD_EX64(value, GIC_CDHM, HM);
    GICv5IntType type = FIELD_EX64(value, GIC_CDAFF, TYPE);
    uint32_t id = FIELD_EX64(value, GIC_CDAFF, ID);
    bool virtual;
    GICv5Domain domain = gicv5_domain_for_insn(env, ri, &virtual);

    gicv5_set_handling(gic, id, hm, domain, type, virtual, env->gicv5.cpuidx);
}

static uint64_t gic_ppi_hmr_read(CPUARMState *env, const ARMCPRegInfo *ri)
{
    uint64_t value = raw_read(env, ri);

    if (gicv5_icv_access(env)) {
        /*
         * The spec defines ICV_PPI_HMR<n>_EL1 virtual versions of these
         * registers, but they are read-only and can only ever report the
         * same value as the physical ICC_ versions. However we do need
         * to make sure the bits RAZ/WI if the hypervisor has made the
         * PPI appear disabled to the guest via ICH_PPI_HVIR<n>_EL2.
         */
        value &= ~env->gicv5_cpuif.ich_ppi_hvi[ri->opc2 & 1];
    }
    return value;
}

static uint64_t gic_ppi_active_read(CPUARMState *env, const ARMCPRegInfo *ri)
{
    if (gicv5_icv_access(env)) {
        uint64_t value = env->gicv5_cpuif.ich_ppi_active[ri->opc2 & 1];

        value &= ~env->gicv5_cpuif.ich_ppi_hvi[ri->opc2 & 1];
        return value;
    } else {
        return raw_read(env, ri);
    }
}

static void gic_ppi_cactive_write(CPUARMState *env, const ARMCPRegInfo *ri,
                                  uint64_t value)
{
    if (gicv5_icv_access(env)) {
        value &= ~env->gicv5_cpuif.ich_ppi_hvi[ri->opc2 & 1];
        env->gicv5_cpuif.ich_ppi_active[ri->opc2 & 1] &= ~value;
        gic_recalc_virt_ppi_hppi(env);
    } else {
        uint64_t old = raw_read(env, ri);
        raw_write(env, ri, old & ~value);
        gic_recalc_ppi_hppi(env);
    }
}

static void gic_ppi_sactive_write(CPUARMState *env, const ARMCPRegInfo *ri,
                                  uint64_t value)
{
    if (gicv5_icv_access(env)) {
        value &= ~env->gicv5_cpuif.ich_ppi_hvi[ri->opc2 & 1];
        env->gicv5_cpuif.ich_ppi_active[ri->opc2 & 1] |= value;
        gic_recalc_virt_ppi_hppi(env);
    } else {
        uint64_t old = raw_read(env, ri);
        raw_write(env, ri, old | value);
        gic_recalc_ppi_hppi(env);
    }
}

static uint64_t gic_ppi_pend_read(CPUARMState *env, const ARMCPRegInfo *ri)
{
    if (gicv5_icv_access(env)) {
        uint64_t value = gic_virt_ppi_pending(env, ri->opc2 & 1);

        value &= ~env->gicv5_cpuif.ich_ppi_hvi[ri->opc2 & 1];
        return value;
    } else {
        return raw_read(env, ri);
    }
}

static uint64_t gic_ppi_vpend_to_ppend(CPUARMState *env,
                                       uint64_t value, int reg)
{
    /*
     * Given a mask of bits which are virtual PPI pending bits being
     * changed, output the mask of bits which are to be changed in the
     * physical PPI pending state, by adjusting them for the the timer
     * PPI redirection.  We require that the input value has already
     * had the bits masked out for vPPIs that are not direct-injected.
     */
    if (reg == 0 && (arm_hcr_el2_eff(env) & (HCR_NV | HCR_NV1)) == HCR_NV) {
        if (arm_is_secure_below_el3(env)) {
            /* vPPI 20 is pPPI 30; vPPI 19 is pPPI 27 */
            if (value & (1 << 20)) {
                value |= 1 << 30;
            }
            if (value & (1 << 19)) {
                value |= 1 << 27;
            }
            value &= ~((1 << 19) | (1 << 20));
        } else {
            /* vPPI 26 is pPPI 30; vPPI 28 is pPPI 27 */
            if (value & (1 << 26)) {
                value |= 1 << 30;
            }
            if (value & (1 << 28)) {
                value |= 1 << 27;
            }
            value &= ~((1 << 26) | (1 << 28));
        }
    }
    return value;
}

static void gic_ppi_cpend_write(CPUARMState *env, const ARMCPRegInfo *ri,
                                uint64_t value)
{
    int reg = ri->opc2 & 1;
    /* If ICC_PPI_HMR_EL1[n].HM is 1, PEND bits are RO */
    uint64_t hm = env->gicv5_cpuif.ppi_hm[reg];
    value &= ~hm;

    if (gicv5_icv_access(env)) {
        uint64_t dvi_mask = gic_virt_dvi_mask(env, reg);

        value &= ~env->gicv5_cpuif.ich_ppi_hvi[reg];

        /* Update state for non-injected virtual PPIs */
        env->gicv5_cpuif.ich_ppi_pend[reg] &= ~(value & ~dvi_mask);
        /* Update state for injected PPIs */
        value &= dvi_mask;
        value = gic_ppi_vpend_to_ppend(env, value, reg);
        if (value) {
            env->gicv5_cpuif.ppi_pend[reg] &= ~value;
            gic_recalc_ppi_hppi(env);
        }
        gic_recalc_virt_ppi_hppi(env);
    } else {
        uint64_t old = raw_read(env, ri);
        raw_write(env, ri, old & ~value);
        gic_recalc_ppi_hppi(env);
        gic_recalc_virt_ppi_hppi_for_dvi(env, reg, value);
    }
}

static void gic_ppi_spend_write(CPUARMState *env, const ARMCPRegInfo *ri,
                                uint64_t value)
{
    int reg = ri->opc2 & 1;
    /* If ICC_PPI_HMR_EL1[n].HM is 1, PEND bits are RO */
    uint64_t hm = env->gicv5_cpuif.ppi_hm[reg];
    value &= ~hm;

    if (gicv5_icv_access(env)) {
        uint64_t dvi_mask = gic_virt_dvi_mask(env, reg);

        value &= ~env->gicv5_cpuif.ich_ppi_hvi[reg];

        /* Update state for non-injected virtual PPIs */
        env->gicv5_cpuif.ich_ppi_pend[reg] |= (value & ~dvi_mask);
        /* Update state for injected PPIs */
        value &= dvi_mask;
        value = gic_ppi_vpend_to_ppend(env, value, reg);
        if (value) {
            env->gicv5_cpuif.ppi_pend[reg] |= value;
            gic_recalc_ppi_hppi(env);
        }
        gic_recalc_virt_ppi_hppi(env);
    } else {
        uint64_t old = raw_read(env, ri);
        raw_write(env, ri, old | value);
        gic_recalc_ppi_hppi(env);
        gic_recalc_virt_ppi_hppi_for_dvi(env, reg, value);
    }
}

static uint64_t gic_ppi_enable_read(CPUARMState *env, const ARMCPRegInfo *ri)
{
    if (gicv5_icv_access(env)) {
        uint64_t r = env->gicv5_cpuif.ich_ppi_enable[ri->opc2 & 1];

        r &= ~env->gicv5_cpuif.ich_ppi_hvi[ri->opc2 & 1];
        return r;
    } else {
        return raw_read(env, ri);
    }
}

static void gic_ppi_enable_write(CPUARMState *env, const ARMCPRegInfo *ri,
                                 uint64_t value)
{
    if (gicv5_icv_access(env)) {
        value &= ~env->gicv5_cpuif.ich_ppi_hvi[ri->opc2 & 1];
        env->gicv5_cpuif.ich_ppi_enable[ri->opc2 & 1] = value;
        gic_recalc_virt_ppi_hppi(env);
    } else {
        raw_write(env, ri, value);
        gic_recalc_ppi_hppi(env);
    }
}

static int icc_ppi_prio_reg_index(const ARMCPRegInfo *ri)
{
    /*
     * Return the index of the ICC or ICV PPI_PRIORITYR register,
     * which is CRm[0]:opc2[2:0].
     */
    return deposit32(ri->opc2, 3, 1, ri->crm);
}

static uint64_t gic_ppi_prio_hvi_mask(CPUARMState *env, int idx)
{
    /*
     * Return the mask of which fields in the given priority register
     * the guest cannot see, which is controlled by the ICH_PPI_HVI
     * registers.  We need to expand the appropriate 8 bits from
     * ICH_PPI_HVI out to a mask where each byte is either all-1s or
     * all-0s.  The return value here is 1s for "do not show the
     * guest", the same sense as the ICH_PPI_HVI registers.
     */
    int regno = idx >> 3;
    int startbit = idx & 7;
    /* Extract the relevant 8 HVI bits from the right register */
    uint64_t mask = extract64(env->gicv5_cpuif.ich_ppi_hvi[regno], startbit, 8);

    /*
     * Now we're going to distribute those 8 bits so they end up in
     * bits 0, 8, 16, ... 56 of the mask (i.e. in the LSB of each byte).
     */
    /* Split the 8 bits into two 4-bit chunks at bits 0 and 32 */
    mask = (mask | (mask << 28)) & 0x0000000f0000000fULL;
    /* Split again into four 2-bit chunks at bits 0, 16, 32, 48 */
    mask = (mask | (mask << 14)) & 0x0003000300030003ULL;
    /* Split again into eight 1-bit chunks, at the LSB of each byte */
    mask = (mask | (mask << 7)) & 0x0101010101010101ULL;
    /* Finally, the multiply turns each 0x1 byte into 0xFF */
    mask *= 0xff;
    return mask;
}

static uint64_t gic_ppi_priority_read(CPUARMState *env, const ARMCPRegInfo *ri)
{
    if (gicv5_icv_access(env)) {
        int idx = icc_ppi_prio_reg_index(ri);
        uint64_t r = env->gicv5_cpuif.ich_ppi_priority[idx];
        uint64_t hvi_mask = gic_ppi_prio_hvi_mask(env, idx);

        return r & ~hvi_mask;
    } else {
        return raw_read(env, ri);
    }
}

static void gic_ppi_priority_write(CPUARMState *env, const ARMCPRegInfo *ri,
                                   uint64_t value)
{
    if (gicv5_icv_access(env)) {
        int idx = icc_ppi_prio_reg_index(ri);
        uint64_t hvi_mask = gic_ppi_prio_hvi_mask(env, idx);

        env->gicv5_cpuif.ich_ppi_priority[idx] = value & ~hvi_mask;
        gic_recalc_virt_ppi_hppi(env);
    } else {
        raw_write(env, ri, value);
        gic_recalc_ppi_hppi(env);
    }
}

static void gic_ich_ppi_enable_write(CPUARMState *env, const ARMCPRegInfo *ri,
                                     uint64_t value)
{
    raw_write(env, ri, value);
    gic_recalc_virt_ppi_hppi(env);
}

static void gic_ich_ppi_pend_write(CPUARMState *env, const ARMCPRegInfo *ri,
                                   uint64_t value)
{
    raw_write(env, ri, value);
    gic_recalc_virt_ppi_hppi(env);
}

static void gic_ich_ppi_active_write(CPUARMState *env, const ARMCPRegInfo *ri,
                                     uint64_t value)
{
    raw_write(env, ri, value);
    gic_recalc_virt_ppi_hppi(env);
}

static void gic_ich_ppi_priority_write(CPUARMState *env, const ARMCPRegInfo *ri,
                                       uint64_t value)
{
    raw_write(env, ri, value);
    gic_recalc_virt_ppi_hppi(env);
}

static void gic_ich_ppi_dvi_write(CPUARMState *env, const ARMCPRegInfo *ri,
                                  uint64_t value)
{
    raw_write(env, ri, value);
    gic_recalc_virt_ppi_hppi(env);
}

static void gic_ich_ppi_hvi_write(CPUARMState *env, const ARMCPRegInfo *ri,
                                  uint64_t value)
{
    raw_write(env, ri, value);
    gic_recalc_virt_ppi_hppi(env);
}

static void gic_ich_vctlr_write(CPUARMState *env, const ARMCPRegInfo *ri,
                                uint64_t value)
{
    raw_write(env, ri, value);
    gicv5_update_virq_vfiq(env);
}

static void gic_ich_vmcr_write(CPUARMState *env, const ARMCPRegInfo *ri,
                               uint64_t value)
{
    raw_write(env, ri, value);
    gicv5_update_virq_vfiq(env);
}

static void gic_ich_contextr_write(CPUARMState *env, const ARMCPRegInfo *ri,
                                   uint64_t value)
{
    GICv5Common *gic = gicv5_get_gic(env);
    GICv5Domain domain = gicv5_logical_domain(env);
    bool valid = FIELD_EX64(value, ICH_CONTEXTR_EL2, V);
    uint32_t vpe = FIELD_EX64(value, ICH_CONTEXTR_EL2, VPE);
    bool db = FIELD_EX64(value, ICH_CONTEXTR_EL2, DB);
    uint8_t dbpm = FIELD_EX64(value, ICH_CONTEXTR_EL2, DBPM);
    uint32_t vm = FIELD_EX64(value, ICH_CONTEXTR_EL2, VM);
    uint32_t cpuidx = env->gicv5.cpuidx;
    bool fault;
    uint64_t oldval = env->gicv5_cpuif.ich_contextr_el2;
    bool vm_vpe_changed = (oldval ^ value) & (R_ICH_CONTEXTR_EL2_VM_MASK |
                                              R_ICH_CONTEXTR_EL2_VPE_MASK);
    bool valid_changed = (oldval ^ value) & R_ICH_CONTEXTR_EL2_V_MASK;

    /*
     * DB and DBPM are RAZ: they are write-only fields that have
     * an effect when V is changed from 1 to 0.
     */
    value &= ~(R_ICH_CONTEXTR_EL2_DB_MASK | R_ICH_CONTEXTR_EL2_DBPM_MASK);

    raw_write(env, ri, value);

    trace_gicv5_ich_contextr_write(cpuidx, value);

    /*
     * Changing V definitely causes us to make a new VPE resident, or
     * remove the old one.
     *
     * Changing VPE or VM while V=1 is CONSTRAINED UNPREDICTABLE
     * (R_VFKHN): we choose to make the new VPE resident so that we
     * can trust that the information we have in the register matches
     * what the IRS thinks the resident VPE is.
     *
     * For writes that don't trigger a change of resident VPE, we only
     * need to update our copy of the register, and recalculate
     * interrupts if IIRICHPPIDIS changed.
     *
     * If we do change the resident VPE, the interrupt recalculation
     * will happen when the IRS calls gicv5_forward_interrupt().
     */
    if (!(valid_changed || (valid && vm_vpe_changed))) {
        if ((oldval ^ value) & R_ICH_CONTEXTR_EL2_IRICHPPIDIS_MASK) {
            gicv5_update_virq_vfiq(env);
        }
        return;
    }

    if (valid) {
        /* Doorbell info is only relevant when clearing the VPE */
        dbpm = 0;
        db = false;
    } else {
        /* The IRS knows what the VPE is so we don't need to tell it */
        vm = 0;
        vpe = 0;
    }

    fault = gicv5_set_resident(gic, domain, valid, vpe, db, dbpm, vm, cpuidx);

    if (valid) {
        /*
         * We only update F for a VPE set, not a clear.
         *
         * On a failure, it is CONSTRAINED UNPREDICTABLE whether V
         * reads as 0 or 1 (R_NHCGW); we choose to set it to 0 so we
         * can reliably use it to track whether a VPE is resident.  We
         * use this for instance in GIC VDPEND: we trust the V and VM
         * fields to be accurate.
         */
        value = env->gicv5_cpuif.ich_contextr_el2;
        value = FIELD_DP64(value, ICH_CONTEXTR_EL2, F, fault);
        if (fault) {
            value = FIELD_DP64(value, ICH_CONTEXTR_EL2, V, 0);
        }
        env->gicv5_cpuif.ich_contextr_el2 = value;
    }
}

static void gic_ich_contextr_reset(CPUARMState *env, const ARMCPRegInfo *ri)
{
    /*
     * This register resets to zero, which includes telling the IRS
     * that there is no longer a resident VPE for it.
     *
     * It doesn't matter if the domain we pass here doesn't match the
     * domain of the VM/VPE: as with the GIC stream interface (see
     * rule R_PYWKM) our IRS ignores the mismatch for a SetResident
     * request with valid = false.
     *
     * As this is a reset fn we may get here before the GIC pointer
     * has been set up yet, so unusually we need to check for NULL>
     */
    raw_write(env, ri, 0);
    GICv5Common *gic = gicv5_get_gic(env);

    if (gic) {
        gicv5_set_resident(gic, gicv5_logical_domain(env),
                           false, 0, false, 0, 0, env->gicv5.cpuidx);
    }
}

/*
 * ICC_APR_EL1 is banked and reads/writes as the version for the
 * current logical interrupt domain.
 */
static void gic_icc_apr_el1_write(CPUARMState *env, const ARMCPRegInfo *ri,
                                  uint64_t value)
{
    /*
     * With an architectural 5 bits of priority, this register has 32
     * non-RES0 bits
     */
    value &= 0xffffffff;

    if (gicv5_icv_access(env)) {
        env->gicv5_cpuif.ich_apr_el2 = value;
        gicv5_update_virq_vfiq(env);
    } else {
        GICv5Domain domain = gicv5_logical_domain(env);
        env->gicv5_cpuif.icc_apr[domain] = value;
        gicv5_update_irq_fiq(env);
    }
}

static uint64_t gic_icc_apr_el1_read(CPUARMState *env, const ARMCPRegInfo *ri)
{
    if (gicv5_icv_access(env)) {
        return env->gicv5_cpuif.ich_apr_el2;
    } else {
        GICv5Domain domain = gicv5_logical_domain(env);
        return env->gicv5_cpuif.icc_apr[domain];
    }
}

static void gic_icc_apr_el1_reset(CPUARMState *env, const ARMCPRegInfo *ri)
{
    for (int i = 0; i < ARRAY_SIZE(env->gicv5_cpuif.icc_apr); i++) {
        env->gicv5_cpuif.icc_apr[i] = 0;
    }
}

/* ICC_CR0_EL1 is also banked */
static uint64_t gic_icc_cr0_el1_read(CPUARMState *env, const ARMCPRegInfo *ri)
{
    if (gicv5_icv_access(env)) {
        /* ICV_CR0_EL1 has only an EN bit, stored in ICH_VMCR_EL2.EN */
        return FIELD_EX64(env->gicv5_cpuif.ich_vmcr_el2, ICH_VMCR_EL2, EN);
    } else {
        GICv5Domain domain = gicv5_logical_domain(env);
        return env->gicv5_cpuif.icc_cr0[domain];
    }
}

static void gic_icc_cr0_el1_write(CPUARMState *env, const ARMCPRegInfo *ri,
                                  uint64_t value)
{
    if (gicv5_icv_access(env)) {
        /* Only the EN bit is writeable, and it lives in ICH_VMCR_EL2 */
        uint64_t vmcr = env->gicv5_cpuif.ich_vmcr_el2;

        vmcr = FIELD_DP64(vmcr, ICH_VMCR_EL2, EN,
                          FIELD_EX64(value, ICC_CR0, EN));
        env->gicv5_cpuif.ich_vmcr_el2 = vmcr;
        gicv5_update_virq_vfiq(env);
    } else {
        /*
         * For our implementation the link to the IRI is always connected,
         * so LINK and LINK_IDLE are always 1. Without EL3, PID and IPPT
         * are RAZ/WI, so the only writeable bit is the main enable bit EN.
         */
        GICv5Domain domain = gicv5_logical_domain(env);
        value &= R_ICC_CR0_EN_MASK;
        value |= R_ICC_CR0_LINK_MASK | R_ICC_CR0_LINK_IDLE_MASK;

        env->gicv5_cpuif.icc_cr0[domain] = value;
        gicv5_update_irq_fiq(env);
    }
}

static void gic_icc_cr0_el1_reset(CPUARMState *env, const ARMCPRegInfo *ri)
{
    /* The link is always connected so we reset with LINK and LINK_IDLE set */
    for (int i = 0; i < ARRAY_SIZE(env->gicv5_cpuif.icc_cr0); i++) {
        env->gicv5_cpuif.icc_cr0[i] =
            R_ICC_CR0_LINK_MASK | R_ICC_CR0_LINK_IDLE_MASK;
    }
}

static uint64_t gic_icc_pcr_el1_read(CPUARMState *env, const ARMCPRegInfo *ri)
{
    if (gicv5_icv_access(env)) {
        return FIELD_EX64(env->gicv5_cpuif.ich_vmcr_el2,
                          ICH_VMCR_EL2, VPMR);
    } else {
        GICv5Domain domain = gicv5_logical_domain(env);
        return env->gicv5_cpuif.icc_pcr[domain];
    }
}

static void gic_icc_pcr_el1_write(CPUARMState *env, const ARMCPRegInfo *ri,
                                  uint64_t value)
{
    if (gicv5_icv_access(env)) {
        /* The PRIORITY field lives in ICH_VMCR_EL2.VPMR */
        uint64_t vmcr = env->gicv5_cpuif.ich_vmcr_el2;

        vmcr = FIELD_DP64(vmcr, ICH_VMCR_EL2, VPMR,
                          FIELD_EX64(value, ICC_PCR, PRIORITY));
        env->gicv5_cpuif.ich_vmcr_el2 = vmcr;
        gicv5_update_virq_vfiq(env);
    } else {
        GICv5Domain domain = gicv5_logical_domain(env);

        value &= R_ICC_PCR_PRIORITY_MASK;
        env->gicv5_cpuif.icc_pcr[domain] = value;
        gicv5_update_irq_fiq(env);
    }
}

static void gic_icc_pcr_el1_reset(CPUARMState *env, const ARMCPRegInfo *ri)
{
    for (int i = 0; i < ARRAY_SIZE(env->gicv5_cpuif.icc_pcr); i++) {
        env->gicv5_cpuif.icc_pcr[i] = 0;
    }
}

static uint64_t gic_icc_hppir_el1_read(CPUARMState *env, const ARMCPRegInfo *ri)
{
    GICv5PendingIrq hppi;

    if (gicv5_icv_access(env)) {
        hppi = gic_virt_hppi(env);
    } else {
        GICv5Domain domain = gicv5_logical_domain(env);
        hppi = gic_hppi(env, domain);
    }

    if (hppi.prio == PRIO_IDLE) {
        /* No valid interrupt */
        return 0;
    }
    return hppi.intid | R_ICC_HPPIR_EL1_HPPIV_MASK;
}

static bool gic_hppi_is_nmi(CPUARMState *env, GICv5PendingIrq hppi,
                            GICv5Domain domain)
{
    /*
     * For GICv5 an interrupt is an NMI if it is signaled with
     * Superpriority and SCTLR_ELx.NMI for the current EL is 1.  GICR
     * CDIA/CDNMIA always work on the current interrupt domain, so we
     * do not need to consider preemptive interrupts. This means that
     * the interrupt has Superpriority if and only if it has priority 0.
     */
    return hppi.prio == 0 && arm_sctlr(env, arm_current_el(env)) & SCTLR_NMI;
}

static void gic_clear_vppi_pending(CPUARMState *env, uint32_t ppireg,
                                   uint64_t ppibit)
{
    /*
     * Mark the specified virtual PPI as no longer pending.  ppireg is
     * the PPI register index (0 or 1) and ppibit is a mask with
     * exactly 1 bit set in it.
     */
    uint64_t dvi_mask = gic_virt_dvi_mask(env, ppireg);

    if (!(dvi_mask & ppibit)) {
        /* Easy case: vPPI not direct injected */
        env->gicv5_cpuif.ich_ppi_pend[ppireg] &= ~ppibit;
        return;
    }
    /* vPPI is direct-injected: unpend the physical PPI */
    ppibit = gic_ppi_vpend_to_ppend(env, ppibit, ppireg);
    env->gicv5_cpuif.ppi_pend[ppireg] &= ~ppibit;
    gic_recalc_ppi_hppi(env);
}

static uint64_t gicr_cdia_read(CPUARMState *env, const ARMCPRegInfo *ri)
{
    /* Acknowledge HPPI in the current interrupt domain */
    GICv5Common *gic = gicv5_get_gic(env);
    bool virtual;
    GICv5Domain domain = gicv5_domain_for_insn(env, ri, &virtual);
    GICv5PendingIrq hppi = virtual ? gic_virt_hppi(env) : gic_hppi(env, domain);
    GICv5IntType type = FIELD_EX64(hppi.intid, INTID, TYPE);
    uint32_t id = FIELD_EX64(hppi.intid, INTID, ID);

    bool cdnmia = ri->opc2 == 1;

    if (hppi.prio == PRIO_IDLE) {
        /* No interrupt available to acknowledge */
        trace_gicv5_gicr_cdia_fail(domain, virtual,
                                   "no available interrupt to acknowledge");
        return 0;
    }

    if (gic_hppi_is_nmi(env, hppi, domain) != cdnmia) {
        /* GICR CDIA only acknowledges non-NMI; GICR CDNMIA only NMI */
        trace_gicv5_gicr_cdia_fail(domain, virtual,
                                   cdnmia ? "CDNMIA but HPPI is not NMI" :
                                   "CDIA but HPPI is NMI");
        return 0;
    }

    trace_gicv5_gicr_cdia(domain, virtual, hppi.intid);

    /*
     * The interrupt becomes Active. If the handling mode of the
     * interrupt is Edge then we also clear the pending state.
     */

    /*
     * Set the appropriate bit in the APR to track active priorities.
     * We do this now so that when gic_recalc_ppi_hppi() or
     * gicv5_activate() cause a re-evaluation of HPPIs they use the
     * right (new) running priority.
     */
    if (virtual) {
        env->gicv5_cpuif.ich_apr_el2 |= (1ULL << hppi.prio);
    } else {
        env->gicv5_cpuif.icc_apr[domain] |= (1ULL << hppi.prio);
    }

    switch (type) {
    case GICV5_PPI:
    {
        uint32_t ppireg;
        uint64_t ppibit;
        bool hm_edge;

        assert(id < GICV5_NUM_PPIS);
        ppireg = id / 64;
        ppibit = 1ULL << (id % 64);

        /* handling mode is constant and doesn't differ for virt vs phys */
        hm_edge = !(env->gicv5_cpuif.ppi_hm[ppireg] & ppibit);

        if (virtual) {
            env->gicv5_cpuif.ich_ppi_active[ppireg] |= ppibit;
            if (hm_edge) {
                /* handling mode is Edge: clear pending */
                gic_clear_vppi_pending(env, ppireg, ppibit);
            }
            gic_recalc_virt_ppi_hppi(env);
        } else {
            env->gicv5_cpuif.ppi_active[ppireg] |= ppibit;
            if (hm_edge) {
                /* handling mode is Edge: clear pending */
                env->gicv5_cpuif.ppi_pend[ppireg] &= ~ppibit;
                gic_recalc_virt_ppi_hppi_for_dvi(env, ppireg, ppibit);
            }
            gic_recalc_ppi_hppi(env);
        }
        break;
    }
    case GICV5_LPI:
    case GICV5_SPI:
        /*
         * Send an Activate command to the IRS, which, despite the
         * name of the stream command, does both "set Active" and
         * "maybe set not Pending" as a single atomic action.
         */
        gicv5_activate(gic, id, domain, type, virtual, env->gicv5.cpuidx);
        break;
    default:
        g_assert_not_reached();
    }

    return hppi.intid | R_GICR_CDIA_VALID_MASK;
}

static void gic_cdeoi_write(CPUARMState *env, const ARMCPRegInfo *ri,
                            uint64_t value)
{
    /*
     * Perform Priority Drop in the current interrupt domain.
     * This is just clearing the lowest set bit in the APR.
     */
    bool virtual;
    GICv5Domain domain = gicv5_domain_for_insn(env, ri, &virtual);

    if (virtual) {
        uint64_t *apr = &env->gicv5_cpuif.ich_apr_el2;

        trace_gicv5_vcdeoi();

        /* clear lowest bit, doing nothing if already zero */
        *apr &= *apr - 1;
        gicv5_update_virq_vfiq(env);
    } else {
        uint64_t *apr = &env->gicv5_cpuif.icc_apr[domain];

        trace_gicv5_cdeoi(domain);

        /* clear lowest bit, doing nothing if already zero */
        *apr &= *apr - 1;
        gicv5_update_irq_fiq(env);
    }
}

static void gic_cddi_write(CPUARMState *env, const ARMCPRegInfo *ri,
                           uint64_t value)
{
    /*
     * Clear the Active state of the specified interrupt in the
     * current interrupt domain.
     */
    GICv5Common *gic = gicv5_get_gic(env);
    bool virtual;
    GICv5Domain domain = gicv5_domain_for_insn(env, ri, &virtual);
    GICv5IntType type = FIELD_EX64(value, GIC_CDDI, TYPE);
    uint32_t id = FIELD_EX64(value, GIC_CDDI, ID);

    trace_gicv5_cddi(domain, virtual, value);

    switch (type) {
    case GICV5_PPI:
    {
        uint32_t ppireg, ppibit;

        if (id >= GICV5_NUM_PPIS) {
            break;
        }

        ppireg = id / 64;
        ppibit = 1ULL << (id % 64);

        if (virtual) {
            env->gicv5_cpuif.ich_ppi_active[ppireg] &= ~ppibit;
            gic_recalc_virt_ppi_hppi(env);
        } else {
            env->gicv5_cpuif.ppi_active[ppireg] &= ~ppibit;
            gic_recalc_ppi_hppi(env);
        }
        break;
    }
    case GICV5_LPI:
    case GICV5_SPI:
        /* Tell the IRS to deactivate this interrupt */
        gicv5_deactivate(gic, id, domain, type, virtual, env->gicv5.cpuidx);
        break;
    default:
        break;
    }
}

static CPAccessResult access_gicv5_ich_reg(CPUARMState *env,
                                           const ARMCPRegInfo *ri,
                                           bool isread)
{
    /*
     * accessfn for GICv5 ICH regs. The NV behaviour here is a little
     * different from usual because of the optional legacy GIC feature.
     *
     * At EL1, if GCIE_LEGACY is disabled or not implemented, these
     * behave like normal EL2 registers, which is that they redirect
     * to memory if NV2 is enabled and trap to EL2 if not.  If legacy
     * operation is enabled, these registers must UNDEF to EL1
     * (because from the inner guest's point of view it has a GICv3
     * and this sysreg doesn't exist).
     *
     * The UNDEF at EL1 when NV==0 is handled already because of the
     * .access = PL2_RW setting on the cpreg.
     */
    if (arm_current_el(env) == 1 && gicv5_legacy_enabled(env)) {
        return CP_ACCESS_UNDEFINED;
    }
    /*
     * continue to either redirect-to-memory, trap-to-EL2 or (if
     * current EL is 2 or 3) access the register
     */
    return CP_ACCESS_OK;
}

static const ARMCPRegInfo gicv5_cpuif_reginfo[] = {
    /*
     * Barrier: wait until the effects of a cpuif system register
     * write have definitely made it to the IRS (and will thus show up
     * in cpuif reads from the IRS by this or other CPUs and in the
     * status of IRQ, FIQ etc). For QEMU we do all interaction with
     * the IRS synchronously, so we can make this a nop.
     */
    {   .name = "GSB_SYS", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 0, .crn = 12, .crm = 0, .opc2 = 0,
        .access = PL1_W, .type = ARM_CP_NOP,
    },
    /*
     * Barrier: wait until the effects of acknowledging an interrupt
     * (via GICR CDIA or GICR CDNMIA) are visible, including the
     * effect on the {IRQ,FIQ,vIRQ,vFIQ} pending state. This is a
     * weaker version of GSB SYS. Again, for QEMU this is a nop.
     */
    {   .name = "GSB_ACK", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 0, .crn = 12, .crm = 0, .opc2 = 1,
        .access = PL1_W, .type = ARM_CP_NOP,
    },
    {   .name = "GIC_CDDIS", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 0, .crn = 12, .crm = 1, .opc2 = 0,
        .access = PL1_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_GICCDDIS,
        .writefn = gic_cddis_write,
    },
    {   .name = "GIC_CDEN", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 0, .crn = 12, .crm = 1, .opc2 = 1,
        .access = PL1_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_GICCDEN,
        .writefn = gic_cden_write,
    },
    {   .name = "GIC_CDPRI", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 0, .crn = 12, .crm = 1, .opc2 = 2,
        .access = PL1_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_GICCDPRI,
        .writefn = gic_cdpri_write,
    },
    {   .name = "GIC_CDAFF", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 0, .crn = 12, .crm = 1, .opc2 = 3,
        .access = PL1_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_GICCDAFF,
        .writefn = gic_cdaff_write,
    },
    {   .name = "GIC_CDPEND", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 0, .crn = 12, .crm = 1, .opc2 = 4,
        .access = PL1_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_GICCDPEND,
        .writefn = gic_cdpend_write,
    },
    {   .name = "GIC_CDRCFG", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 0, .crn = 12, .crm = 1, .opc2 = 5,
        .access = PL1_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_GICCDRCFG,
        .writefn = gic_cdrcfg_write,
    },
    {   .name = "GIC_CDEOI", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 0, .crn = 12, .crm = 1, .opc2 = 7,
        .access = PL1_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_GICCDEOI,
        .writefn = gic_cdeoi_write,
    },
    {   .name = "GIC_CDDI", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 0, .crn = 12, .crm = 2, .opc2 = 0,
        .access = PL1_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_GICCDDI,
        .writefn = gic_cddi_write,
    },
    {   .name = "GIC_CDHM", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 0, .crn = 12, .crm = 2, .opc2 = 1,
        .access = PL1_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_GICCDHM,
        .writefn = gic_cdhm_write,
    },
    {   .name = "GICR_CDIA", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 0, .crn = 12, .crm = 3, .opc2 = 0,
        .access = PL1_R, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_GICRCDIA,
        .readfn = gicr_cdia_read,
    },
    {   .name = "GICR_CDNMIA", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 0, .crn = 12, .crm = 3, .opc2 = 1,
        .access = PL1_R, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_GICRCDNMIA,
        .readfn = gicr_cdia_read,
    },
    {   .name = "GIC_VDDIS", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 4, .crn = 12, .crm = 1, .opc2 = 0,
        .access = PL2_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .accessfn = access_gicv5_ich_reg,
        .writefn = gic_cddis_write,
    },
    {   .name = "GIC_VDEN", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 4, .crn = 12, .crm = 1, .opc2 = 1,
        .access = PL2_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .accessfn = access_gicv5_ich_reg,
        .writefn = gic_cden_write,
    },
    {   .name = "GIC_VDPRI", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 4, .crn = 12, .crm = 1, .opc2 = 2,
        .access = PL2_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .accessfn = access_gicv5_ich_reg,
        .writefn = gic_cdpri_write,
    },
    {   .name = "GIC_VDAFF", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 4, .crn = 12, .crm = 1, .opc2 = 3,
        .access = PL2_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .accessfn = access_gicv5_ich_reg,
        .writefn = gic_cdaff_write,
    },
    {   .name = "GIC_VDPEND", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 4, .crn = 12, .crm = 1, .opc2 = 4,
        .access = PL2_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .accessfn = access_gicv5_ich_reg,
        .writefn = gic_cdpend_write,
    },
    {   .name = "GIC_VDRCFG", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 4, .crn = 12, .crm = 1, .opc2 = 5,
        .access = PL2_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .accessfn = access_gicv5_ich_reg,
        .writefn = gic_cdrcfg_write,
    },
    {   .name = "GIC_VDDI", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 4, .crn = 12, .crm = 2, .opc2 = 0,
        .access = PL2_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .accessfn = access_gicv5_ich_reg,
        .writefn = gic_cddi_write,
    },
    {   .name = "GIC_VDHM", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 4, .crn = 12, .crm = 2, .opc2 = 1,
        .access = PL2_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .accessfn = access_gicv5_ich_reg,
        .writefn = gic_cdhm_write,
    },
    {   .name = "GIC_LDDIS", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 6, .crn = 12, .crm = 1, .opc2 = 0,
        .access = PL3_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .writefn = gic_cddis_write,
    },
    {   .name = "GIC_LDEN", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 6, .crn = 12, .crm = 1, .opc2 = 1,
        .access = PL3_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .writefn = gic_cden_write,
    },
    {   .name = "GIC_LDPRI", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 6, .crn = 12, .crm = 1, .opc2 = 2,
        .access = PL3_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .writefn = gic_cdpri_write,
    },
    {   .name = "GIC_LDAFF", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 6, .crn = 12, .crm = 1, .opc2 = 3,
        .access = PL3_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .writefn = gic_cdaff_write,
    },
    {   .name = "GIC_LDPEND", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 6, .crn = 12, .crm = 1, .opc2 = 4,
        .access = PL3_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .writefn = gic_cdpend_write,
    },
    {   .name = "GIC_LDRCFG", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 6, .crn = 12, .crm = 1, .opc2 = 5,
        .access = PL3_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .writefn = gic_cdrcfg_write,
    },
    {   .name = "GIC_LDDI", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 6, .crn = 12, .crm = 2, .opc2 = 0,
        .access = PL3_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .writefn = gic_cddi_write,
    },
    {   .name = "GIC_LDHM", .state = ARM_CP_STATE_AA64,
        .opc0 = 1, .opc1 = 6, .crn = 12, .crm = 2, .opc2 = 1,
        .access = PL3_W, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .writefn = gic_cdhm_write,
    },
    {   .name = "ICC_IDR0_EL1", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 0, .crn = 12, .crm = 10, .opc2 = 2,
        .access = PL1_R, .type = ARM_CP_CONST | ARM_CP_NO_RAW,
        .fgt = FGT_ICC_IDRN_EL1,
        .resetvalue = QEMU_ICC_IDR0,
    },
    {   .name = "ICC_ICSR_EL1", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 0, .crn = 12, .crm = 10, .opc2 = 4,
        .access = PL1_RW, .type = ARM_CP_NO_RAW,
        .fgt = FGT_ICC_ICSR_EL1,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.icc_icsr_el1),
        .resetvalue = 0,
    },
    {   .name = "ICC_IAFFIDR_EL1", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 0, .crn = 12, .crm = 10, .opc2 = 5,
        .access = PL1_R, .type = ARM_CP_NO_RAW,
        .fgt = FGT_ICC_IAFFIDR_EL1,
        /* ICC_IAFFIDR_EL1 holds the IAFFID only, in its low bits */
        .fieldoffset = offsetof(CPUARMState, gicv5.iaffid),
        /*
         * The field is a constant value set in gicv5_set_gicv5state(),
         * so don't allow it to be overwritten by reset.
         */
        .resetfn = arm_cp_reset_ignore,
    },
    {   .name = "ICC_PPI_CACTIVER0_EL1", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 0, .crn = 12, .crm = 13, .opc2 = 0,
        .access = PL1_RW, .type = ARM_CP_ALIAS | ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_ICC_PPI_ACTIVERN_EL1,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ppi_active[0]),
        .readfn = gic_ppi_active_read,
        .writefn = gic_ppi_cactive_write,
    },
    {   .name = "ICC_PPI_CACTIVER1_EL1", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 0, .crn = 12, .crm = 13, .opc2 = 1,
        .access = PL1_RW, .type = ARM_CP_ALIAS | ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_ICC_PPI_ACTIVERN_EL1,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ppi_active[1]),
        .readfn = gic_ppi_active_read,
        .writefn = gic_ppi_cactive_write,
    },
    {   .name = "ICC_PPI_SACTIVER0_EL1", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 0, .crn = 12, .crm = 13, .opc2 = 2,
        .access = PL1_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_ICC_PPI_ACTIVERN_EL1,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ppi_active[0]),
        .readfn = gic_ppi_active_read,
        .writefn = gic_ppi_sactive_write,
    },
    {   .name = "ICC_PPI_SACTIVER1_EL1", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 0, .crn = 12, .crm = 13, .opc2 = 3,
        .access = PL1_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_ICC_PPI_ACTIVERN_EL1,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ppi_active[1]),
        .readfn = gic_ppi_active_read,
        .writefn = gic_ppi_sactive_write,
    },
    {   .name = "ICC_PPI_HMR0_EL1", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 0, .crn = 12, .crm = 10, .opc2 = 0,
        .access = PL1_R, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_ICC_PPI_HMRN_EL1,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ppi_hm[0]),
        .readfn = gic_ppi_hmr_read,
        .resetvalue = PPI_HMR0_RESET,
    },
    {   .name = "ICC_PPI_HMR1_EL1", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 0, .crn = 12, .crm = 10, .opc2 = 1,
        .access = PL1_R, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_ICC_PPI_HMRN_EL1,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ppi_hm[1]),
        .readfn = gic_ppi_hmr_read,
        .resetvalue = PPI_HMR1_RESET,
    },
    {   .name = "ICC_HPPIR_EL1", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 0, .crn = 12, .crm = 10, .opc2 = 3,
        .access = PL1_R, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_ICC_HPPIR_EL1,
        .readfn = gic_icc_hppir_el1_read,
    },
    {   .name = "ICC_PPI_ENABLER0_EL1", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 0, .crn = 12, .crm = 10, .opc2 = 6,
        .access = PL1_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_ICC_PPI_ENABLERN_EL1,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ppi_enable[0]),
        .readfn = gic_ppi_enable_read,
        .writefn = gic_ppi_enable_write,
    },
    {   .name = "ICC_PPI_ENABLER1_EL1", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 0, .crn = 12, .crm = 10, .opc2 = 7,
        .access = PL1_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_ICC_PPI_ENABLERN_EL1,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ppi_enable[1]),
        .writefn = gic_ppi_enable_write,
    },
    {   .name = "ICC_PPI_CPENDR0_EL1", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 0, .crn = 12, .crm = 13, .opc2 = 4,
        .access = PL1_RW, .type = ARM_CP_ALIAS | ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_ICC_PPI_PENDRN_EL1,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ppi_pend[0]),
        .readfn = gic_ppi_pend_read,
        .writefn = gic_ppi_cpend_write,
    },
    {   .name = "ICC_PPI_CPENDR1_EL1", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 0, .crn = 12, .crm = 13, .opc2 = 5,
        .access = PL1_RW, .type = ARM_CP_ALIAS | ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_ICC_PPI_PENDRN_EL1,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ppi_pend[1]),
        .readfn = gic_ppi_pend_read,
        .writefn = gic_ppi_cpend_write,
    },
    {   .name = "ICC_PPI_SPENDR0_EL1", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 0, .crn = 12, .crm = 13, .opc2 = 6,
        .access = PL1_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_ICC_PPI_PENDRN_EL1,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ppi_pend[0]),
        .readfn = gic_ppi_pend_read,
        .writefn = gic_ppi_spend_write,
    },
    {   .name = "ICC_PPI_SPENDR1_EL1", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 0, .crn = 12, .crm = 13, .opc2 = 7,
        .access = PL1_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_ICC_PPI_PENDRN_EL1,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ppi_pend[1]),
        .readfn = gic_ppi_pend_read,
        .writefn = gic_ppi_spend_write,
    },
    {   .name = "ICC_APR_EL1", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 1, .crn = 12, .crm = 0, .opc2 = 0,
        .access = PL1_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_ICC_APR_EL1,
        .readfn = gic_icc_apr_el1_read,
        .writefn = gic_icc_apr_el1_write,
        .resetfn = gic_icc_apr_el1_reset,
    },
    {   .name = "ICC_CR0_EL1", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 1, .crn = 12, .crm = 0, .opc2 = 1,
        .access = PL1_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_ICC_CR0_EL1,
        .readfn = gic_icc_cr0_el1_read,
        .writefn = gic_icc_cr0_el1_write,
        .resetfn = gic_icc_cr0_el1_reset,
    },
    {   .name = "ICC_PCR_EL1", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 1, .crn = 12, .crm = 0, .opc2 = 2,
        .access = PL1_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .fgt = FGT_ICC_PCR_EL1,
        .readfn = gic_icc_pcr_el1_read,
        .writefn = gic_icc_pcr_el1_write,
        .resetfn = gic_icc_pcr_el1_reset,
    },
    {   .name = "ICH_PPI_HVIR0_EL2", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 4, .crn = 12, .crm = 7, .opc2 = 0,
        .access = PL2_RW, .type =  ARM_CP_IO | ARM_CP_NO_RAW,
        .nv2_redirect_offset = 0xc00,
        .accessfn = access_gicv5_ich_reg,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ich_ppi_hvi[0]),
        .writefn = gic_ich_ppi_hvi_write,
    },
    {   .name = "ICH_PPI_HVIR1_EL2", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 4, .crn = 12, .crm = 7, .opc2 = 1,
        .access = PL2_RW, .type =  ARM_CP_IO | ARM_CP_NO_RAW,
        .nv2_redirect_offset = 0xc00,
        .accessfn = access_gicv5_ich_reg,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ich_ppi_hvi[1]),
        .writefn = gic_ich_ppi_hvi_write,
    },
    {   .name = "ICH_APR_EL2", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 4, .crn = 12, .crm = 8, .opc2 = 4,
        .access = PL2_RW, .type = ARM_CP_NO_RAW,
        .nv2_redirect_offset = 0xb00,
        .accessfn = access_gicv5_ich_reg,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ich_apr_el2),
    },
    {   .name = "ICH_HFGRTR_EL2", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 4, .crn = 12, .crm = 9, .opc2 = 4,
        .access = PL2_RW, .type = ARM_CP_NO_RAW,
        .nv2_redirect_offset = 0xb10,
        .accessfn = access_gicv5_ich_reg,
        .fieldoffset = offsetof(CPUARMState, cp15.fgt_read[FGTREG_ICH_HFGRTR]),
        .resetvalue = ICH_HFGRTR_EL2_RES1_MASK,
    },
    {   .name = "ICC_SRE_EL2", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 4, .crn = 12, .crm = 9, .opc2 = 5,
        .access = PL2_RW, .type = ARM_CP_NO_RAW | ARM_CP_CONST,
        .resetvalue = 0xf,
    },
    {   .name = "ICH_HFGWTR_EL2", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 4, .crn = 12, .crm = 9, .opc2 = 6,
        .access = PL2_RW, .type = ARM_CP_NO_RAW,
        .nv2_redirect_offset = 0xb10,
        .accessfn = access_gicv5_ich_reg,
        .fieldoffset = offsetof(CPUARMState, cp15.fgt_write[FGTREG_ICH_HFGWTR]),
    },
    {   .name = "ICH_HFGITR_EL2", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 4, .crn = 12, .crm = 9, .opc2 = 7,
        .access = PL2_RW, .type = ARM_CP_NO_RAW,
        .nv2_redirect_offset = 0xb10,
        .accessfn = access_gicv5_ich_reg,
        .fieldoffset = offsetof(CPUARMState, cp15.fgt_exec[FGTREG_ICH_HFGITR]),
    },
    /*
     * Note that DVIR bits RAZ/WI when the PPI isn't assigned to the
     * current domain, so we will need to mask them when we implement
     * EL3 support and ICC_PPI_DOMAINR<n>_EL3
     */
    {   .name = "ICH_PPI_DVIR0_EL2", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 4, .crn = 12, .crm = 10, .opc2 = 0,
        .access = PL2_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .nv2_redirect_offset = 0xb40,
        .accessfn = access_gicv5_ich_reg,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ich_ppi_dvi[0]),
        .writefn = gic_ich_ppi_dvi_write,
    },
    {   .name = "ICH_PPI_DVIR1_EL2", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 4, .crn = 12, .crm = 10, .opc2 = 1,
        .access = PL2_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .nv2_redirect_offset = 0xb48,
        .accessfn = access_gicv5_ich_reg,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ich_ppi_dvi[1]),
        .writefn = gic_ich_ppi_dvi_write,
    },
    {   .name = "ICH_PPI_ENABLER0_EL2", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 4, .crn = 12, .crm = 10, .opc2 = 2,
        .access = PL2_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .nv2_redirect_offset = 0xb50,
        .accessfn = access_gicv5_ich_reg,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ich_ppi_enable[0]),
        .writefn = gic_ich_ppi_enable_write,
    },
    {   .name = "ICH_PPI_ENABLER1_EL2", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 4, .crn = 12, .crm = 10, .opc2 = 3,
        .access = PL2_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .nv2_redirect_offset = 0xb58,
        .accessfn = access_gicv5_ich_reg,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ich_ppi_enable[1]),
        .writefn = gic_ich_ppi_enable_write,
    },
    {   .name = "ICH_PPI_PENDR0_EL2", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 4, .crn = 12, .crm = 10, .opc2 = 4,
        .access = PL2_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .accessfn = access_gicv5_ich_reg,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ich_ppi_pend[0]),
        .writefn = gic_ich_ppi_pend_write,
    },
    {   .name = "ICH_PPI_PENDR1_EL2", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 4, .crn = 12, .crm = 10, .opc2 = 5,
        .access = PL2_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .accessfn = access_gicv5_ich_reg,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ich_ppi_pend[1]),
        .writefn = gic_ich_ppi_pend_write,
    },
    {   .name = "ICH_PPI_ACTIVER0_EL2", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 4, .crn = 12, .crm = 10, .opc2 = 6,
        .access = PL2_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .nv2_redirect_offset = 0xb30,
        .accessfn = access_gicv5_ich_reg,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ich_ppi_active[0]),
        .writefn = gic_ich_ppi_active_write,
    },
    {   .name = "ICH_PPI_ACTIVER1_EL2", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 4, .crn = 12, .crm = 10, .opc2 = 7,
        .access = PL2_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .nv2_redirect_offset = 0xb38,
        .accessfn = access_gicv5_ich_reg,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ich_ppi_active[1]),
        .writefn = gic_ich_ppi_active_write,
    },
    {   .name = "ICH_VCTLR_EL2", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 4, .crn = 12, .crm = 11, .opc2 = 4,
        .access = PL2_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .nv2_redirect_offset = 0xb28,
        .accessfn = access_gicv5_ich_reg,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ich_vctlr_el2),
        .writefn = gic_ich_vctlr_write,
    },
    {   .name = "ICH_CONTEXTR_EL2", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 4, .crn = 12, .crm = 11, .opc2 = 6,
        .access = PL2_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .nv2_redirect_offset = 0xb08,
        .accessfn = access_gicv5_ich_reg,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ich_contextr_el2),
        .writefn = gic_ich_contextr_write,
        .resetfn = gic_ich_contextr_reset,
    },
    {   .name = "ICH_VMCR_EL2", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 4, .crn = 12, .crm = 11, .opc2 = 7,
        .access = PL2_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
        .nv2_redirect_offset = 0x4c8,
        .accessfn = access_gicv5_ich_reg,
        .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ich_vmcr_el2),
        .writefn = gic_ich_vmcr_write,
    },
};

static const ARMCPRegInfo gicv5_cpuif_el2_reginfo[] = {
    {   .name = "ICC_SRE_EL1", .state = ARM_CP_STATE_AA64,
        .opc0 = 3, .opc1 = 0, .crn = 12, .crm = 12, .opc2 = 5,
        .access = PL1_RW, .type = ARM_CP_NO_RAW | ARM_CP_CONST,
        .resetvalue = 0x7,
    },
};

void define_gicv5_cpuif_regs(ARMCPU *cpu)
{
    if (cpu_isar_feature(aa64_gcie, cpu)) {
        define_arm_cp_regs(cpu, gicv5_cpuif_reginfo);

        /*
         * There are 16 ICC_PPI_PRIORITYR<n>_EL1 regs, so define them
         * programmatically rather than listing them all statically.
         */
        for (int i = 0; i < 16; i++) {
            g_autofree char *name = g_strdup_printf("ICC_PPI_PRIORITYR%d_EL1", i);
            ARMCPRegInfo ppi_prio = {
                .name = name, .state = ARM_CP_STATE_AA64,
                .opc0 = 3, .opc1 = 0, .crn = 12,
                .crm = 14 + (i >> 3), .opc2 = i & 7,
                .access = PL1_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
                .fgt = FGT_ICC_PPI_PRIORITYRN_EL1,
                .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ppi_priority[i]),
                .writefn = gic_ppi_priority_write, .raw_writefn = raw_write,
                .readfn = gic_ppi_priority_read,
            };
            define_one_arm_cp_reg(cpu, &ppi_prio);
        }
        /* Similarly for ICH_PPI_PRIORITYR<n>_EL2 */
        for (int i = 0; i < 16; i++) {
            g_autofree char *name = g_strdup_printf("ICH_PPI_PRIORITYR%d_EL2", i);
            ARMCPRegInfo ppi_prio = {
                .name = name, .state = ARM_CP_STATE_AA64,
                .opc0 = 3, .opc1 = 4, .crn = 12,
                .crm = 14 + (i >> 3), .opc2 = i & 7,
                .access = PL2_RW, .type = ARM_CP_IO | ARM_CP_NO_RAW,
                .nv2_redirect_offset = 0xb80 + (8 * i),
                .accessfn = access_gicv5_ich_reg,
                .fieldoffset = offsetof(CPUARMState, gicv5_cpuif.ich_ppi_priority[i]),
                .writefn = gic_ich_ppi_priority_write,
            };
            define_one_arm_cp_reg(cpu, &ppi_prio);
        }

        if (arm_feature(&cpu->env, ARM_FEATURE_EL2)) {
            define_arm_cp_regs(cpu, gicv5_cpuif_el2_reginfo);
        }
    }
}
