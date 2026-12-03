/*
 * Rockchip RK3588 General Register Files
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_MISC_RK3588_GRF_H
#define HW_MISC_RK3588_GRF_H

#include "qom/object.h"

#define TYPE_RK3588_GRF "rk3588-grf"
OBJECT_DECLARE_SIMPLE_TYPE(RK3588GRFState, RK3588_GRF)

enum {
    RK3588_GRF_PMU0,
    RK3588_GRF_PMU1,
    RK3588_GRF_SYS,
    RK3588_GRF_COUNT,
};

#endif /* HW_MISC_RK3588_GRF_H */
