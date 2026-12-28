/*
 * QEMU AVR32 gdbstub
 *
 * Copyright (c) 2022-2023 Florian Göhler, Johannes Willbold
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "qemu/osdep.h"
#include "gdbstub/helpers.h"
#include "cpu.h"

/* r0-r12, sp, lr, pc, then the status register (see avr32a-cpu.xml) */
#define AVR32_GDB_SR 16

int avr32_cpu_gdb_read_register(CPUState *cs, GByteArray *mem_buf, int n)
{
    CPUAVR32AState *env = cpu_env(cs);

    if (n < AVR32A_REG_PAGE_SIZE) {
        return gdb_get_reg32(mem_buf, env->r[n]);
    }
    if (n == AVR32_GDB_SR) {
        return gdb_get_reg32(mem_buf, avr32_get_sr(env));
    }
    return 0;
}

int avr32_cpu_gdb_write_register(CPUState *cs, uint8_t *mem_buf, int n)
{
    CPUAVR32AState *env = cpu_env(cs);
    uint32_t val = ldl_be_p(mem_buf);

    if (n < AVR32A_REG_PAGE_SIZE) {
        env->r[n] = val;
        return 4;
    }
    if (n == AVR32_GDB_SR) {
        avr32_set_sr(env, val);
        return 4;
    }
    return 0;
}
