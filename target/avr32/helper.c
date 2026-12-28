/*
 * QEMU AVR32 CPU helpers
 *
 * Copyright (c) 2022-2023 Florian Göhler, Johannes Willbold
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qemu/host-utils.h"
#include "cpu.h"
#include "exec/cputlb.h"
#include "exec/page-protection.h"
#include "exec/target_page.h"
#include "accel/tcg/cpu-ldst.h"
#include "accel/tcg/cpu-loop.h"
#include "exec/helper-proto.h"

/* Slow RC oscillator the UC3 runs from until the board says otherwise */
#define AVR32_DEFAULT_CPU_HZ 115000

/* COUNT follows the virtual clock at the current CPU clock frequency. */
static uint32_t avr32_count_sync(CPUAVR32AState *env)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint64_t hz = env->cpu_clock_hz ? env->cpu_clock_hz(env->cpu_clock_opaque)
                                    : AVR32_DEFAULT_CPU_HZ;
    uint64_t ticks;

    if (!env->count_hz) {
        env->count_hz = hz;
        env->count_base_ns = now;
    }
    ticks = muldiv64(now - env->count_base_ns, env->count_hz,
                     NANOSECONDS_PER_SECOND);
    env->count_base += ticks;
    env->count_base_ns += muldiv64(ticks, NANOSECONDS_PER_SECOND,
                                   env->count_hz);
    env->count_hz = hz;
    return env->count_base;
}

uint32_t HELPER(mfsr_count)(CPUAVR32AState *env)
{
    return avr32_count_sync(env);
}

void HELPER(mtsr_count)(CPUAVR32AState *env, uint32_t val)
{
    avr32_count_sync(env);
    env->count_base = val;
}

/* Division by zero does not trap on the UC3; the result is undefined. */
void HELPER(divs)(CPUAVR32AState *env, uint32_t rd, uint32_t x, uint32_t y)
{
    int32_t sx = x, sy = y, q, r;

    if (sy == 0) {
        q = 0;
        r = sx;
    } else if (sx == INT32_MIN && sy == -1) {
        q = INT32_MIN;
        r = 0;
    } else {
        q = sx / sy;
        r = sx % sy;
    }
    env->r[rd] = q;
    env->r[rd + 1] = r;
}

void HELPER(divu)(CPUAVR32AState *env, uint32_t rd, uint32_t x, uint32_t y)
{
    env->r[rd] = y ? x / y : 0;
    env->r[rd + 1] = y ? x % y : x;
}

static G_NORETURN void raise_exception(CPUAVR32AState *env, int index,
                                       uintptr_t retaddr)
{
    CPUState *cs = env_cpu(env);

    cs->exception_index = index;
    cpu_loop_exit_restore(cs, retaddr);
}

void HELPER(raise_illegal_instruction)(CPUAVR32AState *env)
{
    qemu_log_mask(LOG_GUEST_ERROR, "avr32: illegal instruction at 0x%08x\n",
                  env->r[AVR32A_PC_REG]);
    raise_exception(env, AVR32_EXCP_ILLEGAL, 0);
}

void HELPER(debug)(CPUAVR32AState *env)
{
    CPUState *cs = env_cpu(env);

    cs->exception_index = EXCP_DEBUG;
    cpu_loop_exit(cs);
}

void HELPER(break)(CPUAVR32AState *env)
{
    CPUState *cs = env_cpu(env);

    cs->exception_index = EXCP_DEBUG;
    cpu_loop_exit(cs);
}

bool avr32_cpu_translate_for_debug(CPUState *cs, vaddr addr,
                                   TranslateForDebugResult *result)
{
    *result = (TranslateForDebugResult) {
        .physaddr = addr,
        .lg_page_size = TARGET_PAGE_BITS,
        .attrs.debug = 1,
    };
    return true;
}

bool avr32_cpu_tlb_fill(CPUState *cs, vaddr address, int size,
                        MMUAccessType access_type, int mmu_idx,
                        bool probe, uintptr_t retaddr)
{
    /* No MMU/MPU emulation: flat 1:1 mapping */
    address &= TARGET_PAGE_MASK;
    tlb_set_page(cs, address, address, PAGE_READ | PAGE_WRITE | PAGE_EXEC,
                 mmu_idx, TARGET_PAGE_SIZE);
    return true;
}

bool avr32_cpu_exec_interrupt(CPUState *cs, int int_req)
{
    CPUAVR32AState *env = cpu_env(cs);

    if ((int_req & CPU_INTERRUPT_HARD) && env->intc_pending) {
        uint32_t pending = env->intc_pending(env->intc_opaque);

        if (pending != AVR32_NO_PENDING_IRQ) {
            env->intlevel = AVR32_IRQ_INTLEVEL(pending);
            env->autovector = AVR32_IRQ_AUTOVECTOR(pending);
            cs->exception_index = AVR32_EXCP_IRQ;
            avr32_cpu_do_interrupt(cs);
            return true;
        }
    }
    return false;
}

static void push(CPUAVR32AState *env, uint32_t val)
{
    env->r[AVR32A_SP_REG] -= 4;
    cpu_stl_be_data(env, env->r[AVR32A_SP_REG], val);
}

void avr32_cpu_do_interrupt(CPUState *cs)
{
    CPUAVR32AState *env = cpu_env(cs);

    switch (cs->exception_index) {
    case AVR32_EXCP_IRQ:
        /*
         * For INT0-INT3 the SR, PC, LR and R12-R8 are stacked
         * automatically (UC3 without shadow registers).
         */
        push(env, env->r[8]);
        push(env, env->r[9]);
        push(env, env->r[10]);
        push(env, env->r[11]);
        push(env, env->r[12]);
        push(env, env->r[AVR32A_LR_REG]);
        push(env, env->r[AVR32A_PC_REG]);
        push(env, avr32_get_sr(env));

        /* Mask this and all lower interrupt levels */
        for (int i = 0; i <= env->intlevel; ++i) {
            env->sflags[17 + i] = 1;
        }

        /* Execution mode bits M2:M0 = INT level mode */
        env->sflags[22] = 0;
        env->sflags[23] = 1;
        env->sflags[24] = 0;

        env->r[AVR32A_PC_REG] = env->sysr[1] + env->autovector;
        cs->exception_index = -1;
        break;

    case AVR32_EXCP_ILLEGAL:
        /*
         * Illegal opcode: stack SR and the PC of the faulting
         * instruction, enter exception mode (M2:M0 = 110) with EM and GM
         * set and jump to EVBA + 0x20.
         */
        push(env, env->r[AVR32A_PC_REG]);
        push(env, avr32_get_sr(env));
        env->sflags[sflagGM] = 1;
        env->sflags[sflagEM] = 1;
        env->sflags[22] = 0;
        env->sflags[23] = 1;
        env->sflags[24] = 1;
        env->r[AVR32A_PC_REG] = env->sysr[1] + 0x20;
        cs->exception_index = -1;
        break;

    default:
        cpu_abort(cs, "avr32: unknown exception %d\n", cs->exception_index);
    }
}

/* TODO: the saturation might not work as intended. Add more tests. */
void HELPER(macsathhw)(CPUAVR32AState *env, uint32_t rd, uint32_t op1,
                      uint32_t op2)
{
    uint32_t prod = 0;

    if (op1 == -1 && op2 == -1) {
        prod = 0x7fffffff;
        env->sflags[sflagQ] = 1;
    } else {
        prod = (op1 * op2) << 1;
        if ((op1 >> 31) && (op2 >> 31) && !(prod >> 31)) {
            prod = 0x80000000;
            env->sflags[sflagQ] = 1;
        } else if (!(op1 >> 31) && !(op2 >> 31) && (prod >> 31)) {
            prod = 0x7fffffff;
            env->sflags[sflagQ] = 1;
        }
    }

    uint32_t res = prod + env->r[rd];
    if ((prod >> 31) && (env->r[rd] >> 31) && !(res >> 31)) {
        res = 0x80000000;
        env->sflags[sflagQ] = 1;
    } else if (!(prod >> 31) && !(env->r[rd] >> 31) && (res >> 31)) {
        res = 0x7fffffff;
        env->sflags[sflagQ] = 1;
    }
    env->r[rd] = res;
}
