.. SPDX-License-Identifier: GPL-2.0-or-later

SpacemiT MusePi Pro board (``musepi-pro``)
==========================================

The ``musepi-pro`` machine models the Linux-visible subset of the SpacemiT K1
SoC used on the MusePi Pro board.  It provides eight generic RV64 harts in two
clusters of four.  It does not model the X60-specific ISA extensions or the
board's complete peripheral set.

Supported devices
-----------------

The current model provides:

* Eight generic RV64 harts in a fixed 1-socket, 2-cluster, 4-core topology;
* 8 GiB of RAM by default, or 16 GiB with ``-m 16G``; the first 2 GiB starts
  at ``0x0`` and the remaining RAM starts at ``0x100000000``;
* 256 KiB of on-chip SRAM at ``0xc0800000`` for the reset vector;
* A SiFive-compatible PLIC at ``0xe0000000`` with 159 interrupt sources;
* An ACLINT software interrupt and machine timer block at ``0xe4000000`` with
  a 24 MHz timebase; and
* The 32-bit-access 8250-compatible UART0 at ``0xd4017000`` on interrupt 42.

Omit ``-smp`` to use the fixed topology, or specify it explicitly with
``-smp 8,sockets=1,clusters=2,cores=4,threads=1``.  With ``-smp 8``
alone, QEMU infers a single cluster and the machine rejects the layout.

Booting Linux
-------------

QEMU generates a device tree for the emulated hardware and uses its
bundled generic OpenSBI firmware by default.  For example, boot a
RISC-V Linux kernel and an initramfs containing a shell with:

.. code-block:: bash

   $ qemu-system-riscv64 \
       -machine musepi-pro \
       -kernel Image \
       -initrd rootfs.cpio.gz \
       -append "console=ttyS0,115200 rdinit=/bin/sh" \
       -nographic

See ``tests/functional/riscv64/test_spacemit_k1.py`` for a TuxBoot
kernel and a Yocto initramfs that work with this command.

Firmware and device tree
------------------------

All harts enter firmware at reset.  Generic OpenSBI uses IPIs to start
secondary harts.  This does not exercise the K1 hart state management
driver, which uses hardware power management registers.

The generated tree identifies the board as ``spacemit,musepi-pro``.
It omits the ``spacemit,k1`` fallback because that selects OpenSBI
platform code that accesses X60-specific CSRs.  To try another generic
OpenSBI build, pass ``-bios fw_dynamic.bin`` together with ``-kernel``.

An external ``-dtb`` overrides the generated tree.  It must match the
emulated CPUs, RAM size and devices.  The physical board's Linux DTB
enables unmodelled devices including the clock controller, which can
cause a guest access fault.  Use the generated tree as a starting point:

.. code-block:: bash

   $ qemu-system-riscv64 -machine musepi-pro,dumpdtb=musepi-pro.dtb
