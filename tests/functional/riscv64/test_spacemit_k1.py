#!/usr/bin/env python3
#
# Functional test for the SpacemiT K1 MusePi Pro machine
#
# SPDX-License-Identifier: GPL-2.0-or-later

from qemu_test import Asset, QemuSystemTest
from qemu_test import exec_command_and_wait_for_pattern
from qemu_test import wait_for_console_pattern


class SpacemitK1Test(QemuSystemTest):
    """Boot a TuxBoot kernel with the default firmware and generated DTB."""

    ASSET_KERNEL = Asset(
        'https://storage.tuxboot.com/kernels/20241122/6.11.9/riscv64/Image',
        '174f8bb87f08961e54fa3fcd954a8e31f4645f6d6af4dd43983d5e9841490fb0')

    # Use the same RISC-V userspace as test_k230, bypassing its board init.
    ASSET_INITRD = Asset(
        ('https://raw.githubusercontent.com/zevorn/k230-boot-assets/'
         'c3c32fb46e8307c5063f13e8f367c98bf9273cd1/'
         'yocto/direct-boot/rootfs.cpio.gz'),
        '4e1869a99a232ee60324f71f3a9e84a79b03ccabb5b73f8a727c5ff5be5c0914')

    def test_linux_boot(self):
        self.set_machine('musepi-pro')
        self.vm.add_args('-kernel', self.ASSET_KERNEL.fetch(),
                         '-initrd', self.ASSET_INITRD.fetch(),
                         '-append', 'console=ttyS0,115200 rdinit=/bin/sh',
                         '-no-reboot')
        self.vm.set_console()
        self.vm.launch()

        panic = 'Kernel panic - not syncing'
        for pattern in ('OpenSBI v',
                        'Machine model: SpacemiT MusePi Pro',
                        'SBI implementation ID=0x1',
                        'smp: Brought up 1 node, 8 CPUs',
                        '~ #'):
            wait_for_console_pattern(self, pattern, panic)

        exec_command_and_wait_for_pattern(self, 'uname -a',
                                         'Linux (none) 6.11.9', panic)


if __name__ == '__main__':
    QemuSystemTest.main()
