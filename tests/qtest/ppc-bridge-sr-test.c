/*
 * QTest testcase for the 64-bit bridge's segment registers
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Power ISA 2.02 Book III 9.1 lets a 64-bit CPU running in 32-bit mode
 * use mtsr and mfsr on the first 16 SLB entries.  Each program is loaded
 * at 0 of a machine with no firmware and started there; 'sc 1' takes it
 * to 0xc00 in hypervisor state, where it switches to 32-bit mode, runs
 * the test and stores 0x1234 at DONE when it has stored its results.
 *
 * Hypervisor state is needed for SDR1, which is a hypervisor resource
 * on a CPU with MSR[HV].
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"

#define PROG_SIZE   0x80000
#define RESULT      0x1000
#define DONE        0x1100
#define DONE_MAGIC  0x1234

/* Figure 42: (RS)33:35 are Ks, Kp and N, (RS)36 is L */
#define SR_KS       (1u << 30)
#define SR_KP       (1u << 29)
#define SR_N        (1u << 28)
#define SR_L        (1u << 27)
#define SR_VSID     0x7ffffff

/* Figure 33: slbmfev returns the VSID in RT0:51, then Ks Kp N L C */
#define SLB_VSID_SHIFT  12
#define SLB_KS          (1ull << 11)
#define SLB_KP          (1ull << 10)
#define SLB_N           (1ull << 9)
#define SLB_L           (1ull << 8)

static const uint32_t prog_start[] = {
    0x44000022,     /* sc 1 */
    0x48000000,     /* b . */
};

static const uint32_t prog_done[] = {
    0x38801234,     /* li r4,0x1234 */
    0x90801100,     /* stw r4,0x1100(0) */
    0x48000000,     /* b . */
};

/* Segment 2 gets Ks, Kp, N, L and VSID 0x6654321; slbmfev reads it */
#define MTSR_VALUE  (SR_KS | SR_KP | SR_N | SR_L | 0x6654321)

static const uint32_t prog_mtsr[] = {
    0x3d607e65,     /* lis r11,0x7e65 */
    0x616b4321,     /* ori r11,r11,0x4321 */
    0x38000000,     /* li r0,0 */
    0x7c000164,     /* mtmsrd r0 */
    0x4c00012c,     /* isync */
    0x7d6201a4,     /* mtsr 2,r11 */
    0x39a00002,     /* li r13,2 */
    0x7d806ea6,     /* slbmfev r12,r13 */
    0xf9801000,     /* std r12,0x1000(0) */
};

/* Segment 3 gets Ks, Kp, N and VSID 0xabcdef; mfsr reads it back */
#define MFSR_VALUE  (SR_KS | SR_KP | SR_N | 0xabcdef)

static const uint32_t prog_mfsr[] = {
    0x3dc070ab,     /* lis r14,0x70ab */
    0x61cecdef,     /* ori r14,r14,0xcdef */
    0x38000000,     /* li r0,0 */
    0x7c000164,     /* mtmsrd r0 */
    0x4c00012c,     /* isync */
    0x7dc301a4,     /* mtsr 3,r14 */
    0x7de304a6,     /* mfsr r15,3 */
    0x91e01000,     /* stw r15,0x1000(0) */
};

/*
 * Segment 1 is read through VSID_A, moved to VSID_B with mtsr and read
 * again.  The hash table has one 4 KB page for each VSID.
 */
#define HTAB        0x40000     /* SDR1 HTABORG, HTABSIZE 0: 256 KB */
#define PAGE_A      0x20000
#define PAGE_B      0x21000
#define VSID_A      0x123
#define VSID_B      0x456

static const uint32_t prog_flush[] = {
    0x38000000,     /* li r0,0 */
    0x7c000164,     /* mtmsrd r0 */
    0x4c00012c,     /* isync */
    0x3c600004,     /* lis r3,4 */
    0x7c7903a6,     /* mtsdr1 r3 */
    0x38800123,     /* li r4,0x123 */
    0x7c8101a4,     /* mtsr 1,r4 */
    0x38a00010,     /* li r5,0x10 */
    0x7ca00164,     /* mtmsrd r5 */
    0x4c00012c,     /* isync */
    0x3cc01000,     /* lis r6,0x1000 */
    0x80e60000,     /* lwz r7,0(r6) */
    0x39000456,     /* li r8,0x456 */
    0x4c00012c,     /* isync */
    0x7d0101a4,     /* mtsr 1,r8 */
    0x4c00012c,     /* isync */
    0x81260000,     /* lwz r9,0(r6) */
    0x7c000164,     /* mtmsrd r0 */
    0x4c00012c,     /* isync */
    0x90e01000,     /* stw r7,0x1000(0) */
    0x91201004,     /* stw r9,0x1004(0) */
};

/*
 * Power ISA 2.02 Book III 4.5.3: for a 4 KB page the primary hash is
 * the low 39 bits of the VSID XORed with the 16-bit page index, and
 * HTABSIZE 0 takes its low 11 bits as the PTEG index.  Figure 23: the
 * AVPN is the VSID followed by EA bits 36:40 (zero here).
 */
static void put_pte(uint8_t *mem, uint64_t vsid, uint64_t ra)
{
    uint32_t pteg = HTAB + (vsid & 0x7ff) * 128;

    stq_be_p(mem + pteg, (vsid << 12) | 1);          /* AVPN, V */
    stq_be_p(mem + pteg + 8, ra | 0x180 | 2);        /* R, C, PP=RW */
}

static void put_insns(uint8_t *mem, uint32_t addr, const uint32_t *insns,
                      size_t n)
{
    for (size_t i = 0; i < n; i++) {
        stl_be_p(mem + addr + i * 4, insns[i]);
    }
}

static QTestState *run_prog(uint8_t *mem, const uint32_t *insns, size_t n)
{
    g_autofree char *path = NULL;
    QTestState *qts;
    ssize_t written;
    int fd;

    put_insns(mem, 0, prog_start, ARRAY_SIZE(prog_start));
    put_insns(mem, 0xc00, insns, n);
    put_insns(mem, 0xc00 + n * 4, prog_done, ARRAY_SIZE(prog_done));

    fd = g_file_open_tmp("qtest-ppc-bridge-XXXXXX", &path, NULL);
    g_assert(fd != -1);
    written = write(fd, mem, PROG_SIZE);
    close(fd);
    g_assert_cmpint(written, ==, PROG_SIZE);

    qts = qtest_initf("-M none -m 128M -cpu 970 -accel tcg "
                      "-device loader,file=%s,addr=0,cpu-num=0", path);
    unlink(path);

    /* Wait at most 600 seconds, as prom-env-test does */
    for (int i = 0; i < 60000 && qtest_readl(qts, DONE) != DONE_MAGIC; i++) {
        g_usleep(10000);
    }
    g_assert_cmphex(qtest_readl(qts, DONE), ==, DONE_MAGIC);
    return qts;
}

static void test_mtsr(void)
{
    g_autofree uint8_t *mem = g_malloc0(PROG_SIZE);
    QTestState *qts = run_prog(mem, prog_mtsr, ARRAY_SIZE(prog_mtsr));

    g_assert_cmphex(qtest_readq(qts, RESULT), ==,
                    ((uint64_t)(MTSR_VALUE & SR_VSID) << SLB_VSID_SHIFT) |
                    SLB_KS | SLB_KP | SLB_N | SLB_L);
    qtest_quit(qts);
}

static void test_mfsr(void)
{
    g_autofree uint8_t *mem = g_malloc0(PROG_SIZE);
    QTestState *qts = run_prog(mem, prog_mfsr, ARRAY_SIZE(prog_mfsr));

    g_assert_cmphex(qtest_readl(qts, RESULT), ==, MFSR_VALUE);
    qtest_quit(qts);
}

static void test_flush(void)
{
    g_autofree uint8_t *mem = g_malloc0(PROG_SIZE);
    QTestState *qts;

    put_pte(mem, VSID_A, PAGE_A);
    put_pte(mem, VSID_B, PAGE_B);
    stl_be_p(mem + PAGE_A, 0x1111);
    stl_be_p(mem + PAGE_B, 0x2222);

    qts = run_prog(mem, prog_flush, ARRAY_SIZE(prog_flush));
    g_assert_cmphex(qtest_readl(qts, RESULT), ==, 0x1111);
    g_assert_cmphex(qtest_readl(qts, RESULT + 4), ==, 0x2222);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    if (qtest_has_accel("tcg") && qtest_has_cpu_model("970")) {
        qtest_add_func("/ppc/bridge/mtsr", test_mtsr);
        qtest_add_func("/ppc/bridge/mfsr", test_mfsr);
        qtest_add_func("/ppc/bridge/flush", test_flush);
    }

    return g_test_run();
}
