/*
 * Check that toggling henvcfgh.STCE updates mip.VSTIP without another
 * write to vstimecmp (GitLab #5146).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#define ENVCFGH_STCE (1 << 31)
#define MIP_VSTIP    (1 << 6)

	.option	norvc
	.text
	.global	_start
_start:
	lla	t0, fail
	csrw	mtvec, t0

	/* Set an expired compare value while the VS timer is disabled. */
	li	t0, ENVCFGH_STCE
	csrs	menvcfgh, t0
	csrc	henvcfgh, t0
	csrw	vstimecmph, zero
	csrw	vstimecmp, zero
	csrr	t1, mip
	andi	t1, t1, MIP_VSTIP
	bnez	t1, fail

	csrs	henvcfgh, t0
	csrr	t1, mip
	andi	t1, t1, MIP_VSTIP
	beqz	t1, fail

	csrc	henvcfgh, t0
	csrr	t1, mip
	andi	t1, t1, MIP_VSTIP
	bnez	t1, fail

	li	t1, 0x5555	/* FINISHER_PASS */
	j	finish
fail:
	li	t1, 0x13333	/* FINISHER_FAIL, code 1 */
finish:
	li	t0, 0x100000
	sw	t1, 0(t0)
	j	.
