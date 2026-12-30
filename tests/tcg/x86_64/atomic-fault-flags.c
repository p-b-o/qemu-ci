/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Test that a misaligned atomic instruction keeps the flags when it faults.
 * The second thread makes QEMU use cpu_exec_step_atomic().
 */
#include <assert.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

#define FLAGS 0xd700    /* SF, ZF, AF, PF and CF in AH */

static char *page;

static void handler(int sig)
{
    mprotect(page, 4096, PROT_READ | PROT_WRITE);
}

static void *idle(void *arg)
{
    pause();
    return NULL;
}

int main(void)
{
    struct sigaction sa = { .sa_handler = handler };
    pthread_t thread;
    int flags = FLAGS;
    long value = 1;

    page = mmap(NULL, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(page != MAP_FAILED);
    assert(sigaction(SIGSEGV, &sa, NULL) == 0);
    assert(pthread_create(&thread, NULL, idle, NULL) == 0);

    asm volatile("sahf\n\txchg %1, (%2)\n\tlahf"
                 : "+a"(flags), "+r"(value) : "r"(page + 3) : "memory", "cc");

    assert(flags == FLAGS);
    return 0;
}
