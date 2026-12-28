/*
 * QEMU AVR32 CPU
 *
 * Copyright (c) 2022-2023 Florian Göhler, Johannes Willbold
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#ifndef QEMU_AVR32A_CPU_H
#define QEMU_AVR32A_CPU_H

#include "cpu-qom.h"
#include "exec/cpu-common.h"
#include "exec/cpu-interrupt.h"
#include "system/memory.h"
#include "fpu/softfloat-types.h"

#ifdef CONFIG_USER_ONLY
#error "AVR32 does not support user mode"
#endif

#define CPU_RESOLVING_TYPE TYPE_AVR32A_CPU

#define AVR32A_REG_PAGE_SIZE 16 /* r0 - r12, SP, LR, PC */
#define AVR32A_PC_REG 15
#define AVR32A_LR_REG 14
#define AVR32A_SP_REG 13
#define AVR32A_SYS_REG 256

#define AVR32_EXCP_IRQ 1
#define AVR32_EXCP_ILLEGAL 2

#define AVR32_MMU_IDX 0

/* Status register bits, kept one per element in env->sflags[] */
#define sflagC 0
#define sflagZ 1
#define sflagN 2
#define sflagV 3
#define sflagQ 4
#define sflagL 5
#define sflagT 14
#define sflagR 15
#define sflagGM 16
#define sflagEM 21

extern const char avr32_cpu_r_names[AVR32A_REG_PAGE_SIZE][8];
extern const char avr32_cpu_sr_flag_names[32][8];

#define AVR32_NO_PENDING_IRQ 0xffffffff
#define AVR32_IRQ_INTLEVEL(w) (((w) >> 30) & 3)
#define AVR32_IRQ_AUTOVECTOR(w) ((w) & 0x3fff)

typedef struct CPUArchState {
    uint32_t sflags[32];        /* status register, one bit per element */
    uint32_t r[AVR32A_REG_PAGE_SIZE];
    uint32_t sysr[AVR32A_SYS_REG];

    float_status fp_status;

    int intlevel;
    uint32_t autovector;

    /*
     * Interrupt controller hook: returns the priority/autovector word of
     * the highest pending interrupt (INTLEVEL in [31:30], autovector in
     * [13:0]), or AVR32_NO_PENDING_IRQ.
     */
    uint32_t (*intc_pending)(void *opaque);
    void *intc_opaque;

    /* COUNT system register: runs at the CPU clock supplied by the board */
    uint64_t (*cpu_clock_hz)(void *opaque);
    void *cpu_clock_opaque;
    int64_t count_base_ns;
    uint32_t count_base;
    uint64_t count_hz;
} CPUAVR32AState;

struct ArchCPU {
    CPUState parent_obj;

    CPUAVR32AState env;
};

struct AVR32ACPUClass {
    CPUClass parent_class;

    DeviceRealize parent_realize;
    ResettablePhases parent_phases;
};

extern const VMStateDescription vms_avr32_cpu;

static inline int cpu_interrupts_enabled(const CPUAVR32AState *env)
{
    /* Only the global interrupt mask is checked for now */
    return env->sflags[sflagGM] == 0;
}

static inline uint32_t avr32_get_sr(const CPUAVR32AState *env)
{
    uint32_t sr = 0;

    for (int i = 0; i < 32; i++) {
        sr |= (env->sflags[i] & 1) << i;
    }
    return sr;
}

static inline void avr32_set_sr(CPUAVR32AState *env, uint32_t sr)
{
    for (int i = 0; i < 32; i++) {
        env->sflags[i] = (sr >> i) & 1;
    }
}

int avr32_print_insn(bfd_vma addr, disassemble_info *info);

void avr32_tcg_init(void);
void avr32_cpu_translate_code(CPUState *cs, TranslationBlock *tb,
                              int *max_insns, vaddr pc, void *host_pc);
bool avr32_cpu_tlb_fill(CPUState *cs, vaddr address, int size,
                        MMUAccessType access_type, int mmu_idx,
                        bool probe, uintptr_t retaddr);
void avr32_cpu_do_interrupt(CPUState *cpu);
bool avr32_cpu_exec_interrupt(CPUState *cs, int int_req);
bool avr32_cpu_translate_for_debug(CPUState *cs, vaddr addr,
                                   TranslateForDebugResult *result);
int avr32_cpu_gdb_read_register(CPUState *cpu, GByteArray *buf, int reg);
int avr32_cpu_gdb_write_register(CPUState *cpu, uint8_t *buf, int reg);

#endif /* QEMU_AVR32A_CPU_H */
