/*
 * QTest testcase for CXL
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "hw/cxl/cxl.h"
#include "hw/cxl/cxl_device.h"
#include "hw/pci/pci_ids.h"
#include "hw/pci/pci_regs.h"
#include "libqos/pci-pc.h"
#include "libqtest-single.h"

#define QEMU_PXB_CMD \
    "-machine q35,cxl=on " \
    "-device pxb-cxl,id=cxl.0,bus=pcie.0,bus_nr=52 " \
    "-M cxl-fmw.0.targets.0=cxl.0,cxl-fmw.0.size=4G "

#define QEMU_2PXB_CMD \
    "-machine q35,cxl=on " \
    "-device pxb-cxl,id=cxl.0,bus=pcie.0,bus_nr=52 " \
    "-device pxb-cxl,id=cxl.1,bus=pcie.0,bus_nr=53 " \
    "-M cxl-fmw.0.targets.0=cxl.0,cxl-fmw.0.targets.1=cxl.1,cxl-fmw.0.size=4G "

#define QEMU_VIRT_2PXB_CMD \
    "-machine virt,cxl=on -cpu max " \
    "-device pxb-cxl,id=cxl.0,bus=pcie.0,bus_nr=52 " \
    "-device pxb-cxl,id=cxl.1,bus=pcie.0,bus_nr=53 " \
    "-M cxl-fmw.0.targets.0=cxl.0,cxl-fmw.0.targets.1=cxl.1,cxl-fmw.0.size=4G "

#define QEMU_RP \
    "-device cxl-rp,id=rp0,bus=cxl.0,chassis=0,slot=0 "

/* Dual ports on first pxb */
#define QEMU_2RP \
    "-device cxl-rp,id=rp0,bus=cxl.0,chassis=0,slot=0 " \
    "-device cxl-rp,id=rp1,bus=cxl.0,chassis=0,slot=1 "

/* Dual ports on each of the pxb instances */
#define QEMU_4RP \
    "-device cxl-rp,id=rp0,bus=cxl.0,chassis=0,slot=0 " \
    "-device cxl-rp,id=rp1,bus=cxl.0,chassis=0,slot=1 " \
    "-device cxl-rp,id=rp2,bus=cxl.1,chassis=0,slot=2 " \
    "-device cxl-rp,id=rp3,bus=cxl.1,chassis=0,slot=3 "

#define QEMU_T3D_DEPRECATED \
    "-object memory-backend-file,id=cxl-mem0,mem-path=%s,size=256M " \
    "-object memory-backend-file,id=lsa0,mem-path=%s,size=256M " \
    "-device cxl-type3,bus=rp0,memdev=cxl-mem0,lsa=lsa0,id=cxl-pmem0 "

#define QEMU_T3D_PMEM \
    "-object memory-backend-file,id=cxl-mem0,mem-path=%s,size=256M " \
    "-object memory-backend-file,id=lsa0,mem-path=%s,size=256M " \
    "-device cxl-type3,bus=rp0,persistent-memdev=cxl-mem0,lsa=lsa0,id=pmem0 "

#define QEMU_T3D_VMEM \
    "-object memory-backend-ram,id=cxl-mem0,size=256M " \
    "-device cxl-type3,bus=rp0,volatile-memdev=cxl-mem0,id=mem0 "

#define QEMU_T3D_VMEM_LSA \
    "-object memory-backend-ram,id=cxl-mem0,size=256M " \
    "-object memory-backend-file,id=lsa0,mem-path=%s,size=256M " \
    "-device cxl-type3,bus=rp0,volatile-memdev=cxl-mem0,lsa=lsa0,id=mem0 "

#define QEMU_2T3D \
    "-object memory-backend-file,id=cxl-mem0,mem-path=%s,size=256M " \
    "-object memory-backend-file,id=lsa0,mem-path=%s,size=256M " \
    "-device cxl-type3,bus=rp0,persistent-memdev=cxl-mem0,lsa=lsa0,id=pmem0 " \
    "-object memory-backend-file,id=cxl-mem1,mem-path=%s,size=256M " \
    "-object memory-backend-file,id=lsa1,mem-path=%s,size=256M " \
    "-device cxl-type3,bus=rp1,persistent-memdev=cxl-mem1,lsa=lsa1,id=pmem1 "

#define QEMU_4T3D \
    "-object memory-backend-file,id=cxl-mem0,mem-path=%s,size=256M " \
    "-object memory-backend-file,id=lsa0,mem-path=%s,size=256M " \
    "-device cxl-type3,bus=rp0,persistent-memdev=cxl-mem0,lsa=lsa0,id=pmem0 " \
    "-object memory-backend-file,id=cxl-mem1,mem-path=%s,size=256M " \
    "-object memory-backend-file,id=lsa1,mem-path=%s,size=256M " \
    "-device cxl-type3,bus=rp1,persistent-memdev=cxl-mem1,lsa=lsa1,id=pmem1 " \
    "-object memory-backend-file,id=cxl-mem2,mem-path=%s,size=256M " \
    "-object memory-backend-file,id=lsa2,mem-path=%s,size=256M " \
    "-device cxl-type3,bus=rp2,persistent-memdev=cxl-mem2,lsa=lsa2,id=pmem2 " \
    "-object memory-backend-file,id=cxl-mem3,mem-path=%s,size=256M " \
    "-object memory-backend-file,id=lsa3,mem-path=%s,size=256M " \
    "-device cxl-type3,bus=rp3,persistent-memdev=cxl-mem3,lsa=lsa3,id=pmem3 "

/* Single pxb + volatile type3 + one window; base for the CFMW tests. */
#define QEMU_CFMW \
    "-machine q35,cxl=on " \
    "-device pxb-cxl,id=cxl.0,bus=pcie.0,bus_nr=52 " \
    QEMU_RP QEMU_T3D_VMEM \
    "-M cxl-fmw.0.targets.0=cxl.0,cxl-fmw.0.size=4G"

static uint64_t cxl_mailbox_start(void)
{
    /* QEMU_CFMW puts the root port at 34:00.0. */
    const unsigned int root_bus = 52;
    const unsigned int mem_bus = 53;
    QTestState *qts = qtest_start(QEMU_CFMW " -nodefaults");
    QPCIBus *pcibus = qpci_new_pc(qts, NULL);
    g_autofree QPCIDevice *root_port = NULL;
    g_autofree QPCIDevice *endpoint = NULL;
    QPCIBar bar;
    uint64_t bar_size;
    uint32_t base, limit, cap, offset;
    uint16_t command;

    root_port = qpci_device_find(pcibus, QPCI_DEVFN(root_bus << 5, 0));
    g_assert_nonnull(root_port);
    g_assert_cmphex(qpci_config_readw(root_port, PCI_CLASS_DEVICE),
                    ==, PCI_CLASS_BRIDGE_PCI);
    qpci_config_writel(root_port, PCI_PRIMARY_BUS,
                       root_bus | (mem_bus << 8) | (mem_bus << 16));

    endpoint = qpci_device_find(pcibus, QPCI_DEVFN(mem_bus << 5, 0));
    g_assert_nonnull(endpoint);
    g_assert_cmphex(qpci_config_readw(endpoint, PCI_CLASS_DEVICE),
                    ==, PCI_CLASS_MEMORY_CXL);
    qpci_config_writel(endpoint, PCI_BASE_ADDRESS_3, 0);
    bar = qpci_iomap(endpoint, CXL_DEVICE_REG_BAR_IDX, &bar_size);
    g_assert_false(bar.is_io);

    base = (bar.addr >> 16) & PCI_MEMORY_RANGE_MASK;
    limit = ((bar.addr + bar_size - 1) >> 16) & PCI_MEMORY_RANGE_MASK;
    qpci_config_writel(root_port, PCI_MEMORY_BASE, base | (limit << 16));
    command = qpci_config_readw(root_port, PCI_COMMAND);
    qpci_config_writew(root_port, PCI_COMMAND, command | PCI_COMMAND_MEMORY);
    command = qpci_config_readw(endpoint, PCI_COMMAND);
    qpci_config_writew(endpoint, PCI_COMMAND, command | PCI_COMMAND_MEMORY);

    cap = readl(bar.addr + A_CXL_DEV_MAILBOX_CAP_HDR0);
    g_assert_cmphex(FIELD_EX32(cap, CXL_DEV_MAILBOX_CAP_HDR0, CAP_ID), ==, 2);
    offset = readl(bar.addr + A_CXL_DEV_MAILBOX_CAP_HDR1);
    g_assert_cmphex(offset, >, 0);
    qpci_free_pc(pcibus);

    return bar.addr + offset;
}

static void cxl_basic_hb(void)
{
    qtest_start("-machine q35,cxl=on");
    qtest_end();
}

static void cxl_basic_pxb(void)
{
    qtest_start("-machine q35,cxl=on -device pxb-cxl,bus=pcie.0");
    qtest_end();
}

static void cxl_pxb_with_window(void)
{
    qtest_start(QEMU_PXB_CMD);
    qtest_end();
}

static void cxl_2pxb_with_window(void)
{
    qtest_start(QEMU_2PXB_CMD);
    qtest_end();
}

static void cxl_root_port(void)
{
    qtest_start(QEMU_PXB_CMD QEMU_RP);
    qtest_end();
}

static void cxl_2root_port(void)
{
    qtest_start(QEMU_PXB_CMD QEMU_2RP);
    qtest_end();
}

/*
 * CFMWS "Window Restrictions" (CXL r4.0 9.18.1.3) are configurable per
 * window; check that valid restriction sets are accepted.
 */
static void cxl_cfmw_default(void)
{
    /* No coherency flag advertises both HDM-D and HDM-H. */
    qtest_start(QEMU_CFMW);
    qtest_end();
}

static void cxl_cfmw_host_only_off(void)
{
    /* Disabling host-only leaves device-coherent (HDM-D). */
    qtest_start(QEMU_CFMW ",cxl-fmw.0.host-only=off");
    qtest_end();
}

static void cxl_cfmw_device_coherent_off(void)
{
    /* Disabling device-coherent leaves host-only (HDM-H). */
    qtest_start(QEMU_CFMW ",cxl-fmw.0.device-coherent=off");
    qtest_end();
}

static void cxl_cfmw_back_invalidate(void)
{
    /* Back-Invalidate implies device-coherent (HDM-DB). */
    qtest_start(QEMU_CFMW ",cxl-fmw.0.back-invalidate=on");
    qtest_end();
}

static void cxl_cfmw_fixed_config(void)
{
    qtest_start(QEMU_CFMW ",cxl-fmw.0.fixed-config=on");
    qtest_end();
}

static void cxl_cfmw_device_and_host(void)
{
    /*
     * device-coherent and host-only may both be advertised (the spec
     * permits multiple bits set); this must be accepted -- a regression
     * guard against reinstating a device/host-only mutual exclusion.
     */
    qtest_start(QEMU_CFMW
                ",cxl-fmw.0.device-coherent=on,cxl-fmw.0.host-only=on");
    qtest_end();
}

static void cxl_cfmw_volatile_only(void)
{
    qtest_start(QEMU_CFMW ",cxl-fmw.0.persistent=off");
    qtest_end();
}

static void cxl_cfmw_persistent_only(void)
{
    qtest_start(QEMU_CFMW ",cxl-fmw.0.volatile=off");
    qtest_end();
}

/* Two windows in one VM: a Back-Invalidate window and a host-only window. */
static void cxl_cfmw_two_windows(void)
{
    qtest_start("-machine q35,cxl=on "
                "-device pxb-cxl,id=cxl.0,bus=pcie.0,bus_nr=52 "
                "-device pxb-cxl,id=cxl.1,bus=pcie.0,bus_nr=53 "
                QEMU_RP QEMU_T3D_VMEM
                "-M cxl-fmw.0.targets.0=cxl.0,cxl-fmw.0.size=4G,"
                "cxl-fmw.0.back-invalidate=on,"
                "cxl-fmw.1.targets.0=cxl.1,cxl-fmw.1.size=4G");
    qtest_end();
}

#ifdef CONFIG_POSIX
static void cxl_t3d_deprecated(void)
{
    g_autoptr(GString) cmdline = g_string_new(NULL);
    g_autofree const char *tmpfs = NULL;

    tmpfs = g_dir_make_tmp("cxl-test-XXXXXX", NULL);

    g_string_printf(cmdline, QEMU_PXB_CMD QEMU_RP QEMU_T3D_DEPRECATED,
                    tmpfs, tmpfs);

    qtest_start(cmdline->str);
    qtest_end();
    rmdir(tmpfs);
}

static void cxl_t3d_persistent(void)
{
    g_autoptr(GString) cmdline = g_string_new(NULL);
    g_autofree const char *tmpfs = NULL;

    tmpfs = g_dir_make_tmp("cxl-test-XXXXXX", NULL);

    g_string_printf(cmdline, QEMU_PXB_CMD QEMU_RP QEMU_T3D_PMEM,
                    tmpfs, tmpfs);

    qtest_start(cmdline->str);
    qtest_end();
    rmdir(tmpfs);
}

static void cxl_t3d_volatile(void)
{
    g_autoptr(GString) cmdline = g_string_new(NULL);

    g_string_printf(cmdline, QEMU_PXB_CMD QEMU_RP QEMU_T3D_VMEM);

    qtest_start(cmdline->str);
    qtest_end();
}

static void cxl_t3d_volatile_lsa(void)
{
    g_autoptr(GString) cmdline = g_string_new(NULL);
    g_autofree const char *tmpfs = NULL;

    tmpfs = g_dir_make_tmp("cxl-test-XXXXXX", NULL);

    g_string_printf(cmdline, QEMU_PXB_CMD QEMU_RP QEMU_T3D_VMEM_LSA,
                    tmpfs);

    qtest_start(cmdline->str);
    qtest_end();
    rmdir(tmpfs);
}

static void cxl_1pxb_2rp_2t3d(void)
{
    g_autoptr(GString) cmdline = g_string_new(NULL);
    g_autofree const char *tmpfs = NULL;

    tmpfs = g_dir_make_tmp("cxl-test-XXXXXX", NULL);

    g_string_printf(cmdline, QEMU_PXB_CMD QEMU_2RP QEMU_2T3D,
                    tmpfs, tmpfs, tmpfs, tmpfs);

    qtest_start(cmdline->str);
    qtest_end();
    rmdir(tmpfs);
}

static void cxl_2pxb_4rp_4t3d(void)
{
    g_autoptr(GString) cmdline = g_string_new(NULL);
    g_autofree const char *tmpfs = NULL;

    tmpfs = g_dir_make_tmp("cxl-test-XXXXXX", NULL);

    g_string_printf(cmdline, QEMU_2PXB_CMD QEMU_4RP QEMU_4T3D,
                    tmpfs, tmpfs, tmpfs, tmpfs, tmpfs, tmpfs,
                    tmpfs, tmpfs);

    qtest_start(cmdline->str);
    qtest_end();
    rmdir(tmpfs);
}

static void cxl_virt_2pxb_4rp_4t3d(void)
{
    g_autoptr(GString) cmdline = g_string_new(NULL);
    g_autofree const char *tmpfs = NULL;

    tmpfs = g_dir_make_tmp("cxl-test-XXXXXX", NULL);

    g_string_printf(cmdline, QEMU_VIRT_2PXB_CMD QEMU_4RP QEMU_4T3D,
                    tmpfs, tmpfs, tmpfs, tmpfs, tmpfs, tmpfs,
                    tmpfs, tmpfs);

    qtest_start(cmdline->str);
    qtest_end();
    rmdir(tmpfs);
}
#endif /* CONFIG_POSIX */

static void cxl_mailbox_capabilities_ro(void)
{
    uint64_t cap = cxl_mailbox_start() + A_CXL_DEV_MAILBOX_CAP;
    uint32_t before = readl(cap);

    writel(cap, before ^ R_CXL_DEV_MAILBOX_CAP_INT_CAP_MASK);
    g_assert_cmphex(readl(cap), ==, before);
    qtest_end();
}

static void cxl_mailbox_bg_status_ro(void)
{
    uint64_t bg = cxl_mailbox_start() + A_CXL_DEV_BG_CMD_STS;
    uint32_t low = readl(bg);
    uint32_t high = readl(bg + sizeof(low));

    /* A QWORD read would refresh the backing register from the CCI. */
    writeq(bg, UINT64_C(1) << R_CXL_DEV_BG_CMD_STS_PERCENTAGE_COMP_SHIFT);
    g_assert_cmphex(readl(bg), ==, low);
    g_assert_cmphex(readl(bg + sizeof(low)), ==, high);
    qtest_end();
}

static void cxl_mailbox_byte_ro(const void *data)
{
    uint64_t reg = cxl_mailbox_start() + GPOINTER_TO_UINT(data);
    uint8_t before = readb(reg);

    writeb(reg, before ^ 1);
    g_assert_cmphex(readb(reg), ==, before);
    qtest_end();
}

static void cxl_mailbox_word_ro(const void *data)
{
    uint64_t reg = cxl_mailbox_start() + GPOINTER_TO_UINT(data);
    uint16_t before = readw(reg);

    writew(reg, before ^ 1);
    g_assert_cmphex(readw(reg), ==, before);
    qtest_end();
}

int main(int argc, char **argv)
{
    const char *arch = qtest_get_arch();

    g_test_init(&argc, &argv, NULL);
    if (strcmp(arch, "i386") == 0 || strcmp(arch, "x86_64") == 0) {
        qtest_add_func("/pci/cxl/mailbox/capabilities_ro",
                       cxl_mailbox_capabilities_ro);
        qtest_add_func("/pci/cxl/mailbox/bg_status_ro",
                       cxl_mailbox_bg_status_ro);
        qtest_add_data_func("/pci/cxl/mailbox/byte_ro/capabilities",
                            GUINT_TO_POINTER(A_CXL_DEV_MAILBOX_CAP + 1),
                            cxl_mailbox_byte_ro);
        qtest_add_data_func("/pci/cxl/mailbox/byte_ro/status",
                            GUINT_TO_POINTER(A_CXL_DEV_MAILBOX_STS + 4),
                            cxl_mailbox_byte_ro);
        qtest_add_data_func("/pci/cxl/mailbox/byte_ro/bg_status",
                            GUINT_TO_POINTER(A_CXL_DEV_BG_CMD_STS + 2),
                            cxl_mailbox_byte_ro);
        qtest_add_data_func("/pci/cxl/mailbox/word_ro/capabilities",
                            GUINT_TO_POINTER(A_CXL_DEV_MAILBOX_CAP + 2),
                            cxl_mailbox_word_ro);
        qtest_add_data_func("/pci/cxl/mailbox/word_ro/status",
                            GUINT_TO_POINTER(A_CXL_DEV_MAILBOX_STS + 4),
                            cxl_mailbox_word_ro);
        qtest_add_data_func("/pci/cxl/mailbox/word_ro/bg_status",
                            GUINT_TO_POINTER(A_CXL_DEV_BG_CMD_STS + 2),
                            cxl_mailbox_word_ro);
        qtest_add_func("/pci/cxl/basic_hostbridge", cxl_basic_hb);
        qtest_add_func("/pci/cxl/basic_pxb", cxl_basic_pxb);
        qtest_add_func("/pci/cxl/pxb_with_window", cxl_pxb_with_window);
        qtest_add_func("/pci/cxl/pxb_x2_with_window", cxl_2pxb_with_window);
        qtest_add_func("/pci/cxl/rp", cxl_root_port);
        qtest_add_func("/pci/cxl/rp_x2", cxl_2root_port);
        qtest_add_func("/pci/cxl/cfmw/default", cxl_cfmw_default);
        qtest_add_func("/pci/cxl/cfmw/host_only_off", cxl_cfmw_host_only_off);
        qtest_add_func("/pci/cxl/cfmw/device_coherent_off",
                       cxl_cfmw_device_coherent_off);
        qtest_add_func("/pci/cxl/cfmw/back_invalidate",
                       cxl_cfmw_back_invalidate);
        qtest_add_func("/pci/cxl/cfmw/fixed_config", cxl_cfmw_fixed_config);
        qtest_add_func("/pci/cxl/cfmw/device_and_host",
                       cxl_cfmw_device_and_host);
        qtest_add_func("/pci/cxl/cfmw/volatile_only", cxl_cfmw_volatile_only);
        qtest_add_func("/pci/cxl/cfmw/persistent_only",
                       cxl_cfmw_persistent_only);
        qtest_add_func("/pci/cxl/cfmw/two_windows", cxl_cfmw_two_windows);
#ifdef CONFIG_POSIX
        qtest_add_func("/pci/cxl/type3_device", cxl_t3d_deprecated);
        qtest_add_func("/pci/cxl/type3_device_pmem", cxl_t3d_persistent);
        qtest_add_func("/pci/cxl/type3_device_vmem", cxl_t3d_volatile);
        qtest_add_func("/pci/cxl/type3_device_vmem_lsa", cxl_t3d_volatile_lsa);
        qtest_add_func("/pci/cxl/rp_x2_type3_x2", cxl_1pxb_2rp_2t3d);
        qtest_add_func("/pci/cxl/pxb_x2_root_port_x4_type3_x4",
                       cxl_2pxb_4rp_4t3d);
#endif
    } else if (strcmp(arch, "aarch64") == 0) {
#ifdef CONFIG_POSIX
        qtest_add_func("/pci/cxl/virt/pxb_x2_root_port_x4_type3_x4",
                       cxl_virt_2pxb_4rp_4t3d);
#endif
    }

    return g_test_run();
}
