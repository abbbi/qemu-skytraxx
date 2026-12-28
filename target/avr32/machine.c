/*
 * QEMU AVR32 CPU migration state
 *
 * Copyright (c) 2022-2023 Florian Göhler, Johannes Willbold
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "qemu/osdep.h"
#include "cpu.h"
#include "migration/vmstate.h"

const VMStateDescription vms_avr32_cpu = {
    .name = "cpu",
    .version_id = 2,
    .minimum_version_id = 2,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(env.r, AVR32ACPU, AVR32A_REG_PAGE_SIZE),
        VMSTATE_UINT32_ARRAY(env.sflags, AVR32ACPU, 32),
        VMSTATE_UINT32_ARRAY(env.sysr, AVR32ACPU, AVR32A_SYS_REG),
        VMSTATE_INT32(env.intlevel, AVR32ACPU),
        VMSTATE_UINT32(env.autovector, AVR32ACPU),
        VMSTATE_UINT32(env.count_base, AVR32ACPU),
        VMSTATE_INT64(env.count_base_ns, AVR32ACPU),
        VMSTATE_UINT64(env.count_hz, AVR32ACPU),
        VMSTATE_END_OF_LIST()
    }
};
