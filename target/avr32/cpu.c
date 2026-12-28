/*
 * QEMU AVR32 CPU
 *
 * Copyright (c) 2022-2023 Florian Göhler, Johannes Willbold
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/qemu-print.h"
#include "exec/translation-block.h"
#include "hw/core/cpu.h"
#include "cpu.h"
#include "disas/dis-asm.h"
#include "tcg/debug-assert.h"
#include "accel/tcg/cpu-ops.h"
#include "fpu/softfloat-helpers.h"

const char avr32_cpu_r_names[AVR32A_REG_PAGE_SIZE][8] = {
    "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7",
    "r8", "r9", "r10", "r11", "r12", "sp", "lr", "pc",
};

const char avr32_cpu_sr_flag_names[32][8] = {
    "sregC", "sregZ", "sregN", "sregV", "sregQ", "sregL",
    "sreg6", "sreg7", "sreg8", "sreg9", "sreg10", "sreg11", "sreg12",
    "sreg13", "sregT", "sregR",
    "sregGM", "sregI0M", "sregI1M", "sregI2M", "sregI3M", "sregEM",
    "sregM0", "sregM1", "sregM2", "sreg25", "sregD", "sregDM", "sregJ",
    "sregH", "sreg30", "sregSS"
};

static void avr32_cpu_set_pc(CPUState *cs, vaddr value)
{
    cpu_env(cs)->r[AVR32A_PC_REG] = value;
}

static vaddr avr32_cpu_get_pc(CPUState *cs)
{
    return cpu_env(cs)->r[AVR32A_PC_REG];
}

static bool avr32_cpu_has_work(const CPUState *cs)
{
    return cpu_test_interrupt(cs, CPU_INTERRUPT_HARD) &&
           cpu_interrupts_enabled(cpu_env(cs));
}

static int avr32_cpu_mmu_index(const CPUState *cs, bool ifetch)
{
    return AVR32_MMU_IDX;
}

static TCGTBCPUState avr32_get_tb_cpu_state(CPUState *cs)
{
    return (TCGTBCPUState){ .pc = cpu_env(cs)->r[AVR32A_PC_REG] };
}

static void avr32_cpu_synchronize_from_tb(CPUState *cs,
                                          const TranslationBlock *tb)
{
    tcg_debug_assert(!tcg_cflags_has(cs, CF_PCREL));
    cpu_env(cs)->r[AVR32A_PC_REG] = tb->pc;
}

static void avr32_restore_state_to_opc(CPUState *cs,
                                       const TranslationBlock *tb,
                                       const uint64_t *data)
{
    cpu_env(cs)->r[AVR32A_PC_REG] = data[0];
}

static void avr32_cpu_reset_hold(Object *obj, ResetType type)
{
    CPUState *cs = CPU(obj);
    AVR32ACPUClass *acc = AVR32A_CPU_GET_CLASS(obj);
    CPUAVR32AState *env = cpu_env(cs);

    if (acc->parent_phases.hold) {
        acc->parent_phases.hold(obj, type);
    }

    env->intlevel = 0;
    env->autovector = 0;
    memset(env->r, 0, sizeof(env->r));
    memset(env->sysr, 0, sizeof(env->sysr));

    /* GM, EM and M0 (supervisor mode) are set after reset */
    avr32_set_sr(env, (1 << 16) | (1 << 21) | (1 << 22));
    env->sysr[0] = avr32_get_sr(env);

    env->r[AVR32A_PC_REG] = 0x80000000;

    set_default_nan_mode(false, &env->fp_status);
    set_float_2nan_prop_rule(float_2nan_prop_s_ab, &env->fp_status);
    set_float_default_nan_pattern(0b01000000, &env->fp_status);

    env->count_base = 0;
    env->count_hz = 0;
}

static void avr32_cpu_disas_set_info(const CPUState *cpu,
                                     disassemble_info *info)
{
    info->endian = BFD_ENDIAN_BIG;
    info->mach = bfd_arch_avr32;
    info->print_insn = avr32_print_insn;
}

static void avr32_cpu_realizefn(DeviceState *dev, Error **errp)
{
    CPUState *cs = CPU(dev);
    AVR32ACPUClass *acc = AVR32A_CPU_GET_CLASS(dev);
    Error *local_err = NULL;

    cpu_common_realize(cs, &local_err);
    if (local_err != NULL) {
        error_propagate(errp, local_err);
        return;
    }
    qemu_init_vcpu(cs);
    cpu_reset(cs);

    acc->parent_realize(dev, errp);
}

static ObjectClass *avr32_cpu_class_by_name(const char *cpu_model)
{
    return object_class_by_name(cpu_model);
}

static void avr32_cpu_dump_state(CPUState *cs, FILE *f, int flags)
{
    CPUAVR32AState *env = cpu_env(cs);
    int i;

    qemu_fprintf(f, "PC:    %08x\n", env->r[AVR32A_PC_REG]);
    qemu_fprintf(f, "SP:    %08x\n", env->r[AVR32A_SP_REG]);
    qemu_fprintf(f, "LR:    %08x\n", env->r[AVR32A_LR_REG]);
    for (i = 0; i < AVR32A_REG_PAGE_SIZE - 3; ++i) {
        qemu_fprintf(f, "r%d:    %08x\n", i, env->r[i]);
    }
    qemu_fprintf(f, "SR:    %08x\n", avr32_get_sr(env));
    qemu_fprintf(f, "\n");
}

#include "hw/core/sysemu-cpu-ops.h"

static const struct SysemuCPUOps avr32_sysemu_ops = {
    .has_work = avr32_cpu_has_work,
    .translate_for_debug = avr32_cpu_translate_for_debug,
};

static const TCGCPUOps avr32_tcg_ops = {
    .guest_default_memory_order = 0,
    .mttcg_supported = false,
    .initialize = avr32_tcg_init,
    .translate_code = avr32_cpu_translate_code,
    .get_tb_cpu_state = avr32_get_tb_cpu_state,
    .synchronize_from_tb = avr32_cpu_synchronize_from_tb,
    .restore_state_to_opc = avr32_restore_state_to_opc,
    .mmu_index = avr32_cpu_mmu_index,
    .cpu_exec_interrupt = avr32_cpu_exec_interrupt,
    .cpu_exec_reset = cpu_reset,
    .tlb_fill = avr32_cpu_tlb_fill,
    .do_interrupt = avr32_cpu_do_interrupt,
    .pointer_wrap = cpu_pointer_wrap_uint32,
};

static void avr32_cpu_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    CPUClass *cc = CPU_CLASS(oc);
    AVR32ACPUClass *acc = AVR32A_CPU_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    device_class_set_parent_realize(dc, avr32_cpu_realizefn,
                                    &acc->parent_realize);
    resettable_class_set_parent_phases(rc, NULL, avr32_cpu_reset_hold, NULL,
                                       &acc->parent_phases);

    cc->class_by_name = avr32_cpu_class_by_name;
    cc->dump_state = avr32_cpu_dump_state;
    cc->set_pc = avr32_cpu_set_pc;
    cc->get_pc = avr32_cpu_get_pc;
    dc->vmsd = &vms_avr32_cpu;
    cc->sysemu_ops = &avr32_sysemu_ops;
    cc->disas_set_info = avr32_cpu_disas_set_info;
    cc->gdb_read_register = avr32_cpu_gdb_read_register;
    cc->gdb_write_register = avr32_cpu_gdb_write_register;
    cc->gdb_core_xml_file = "avr32a-cpu.xml";
    cc->tcg_ops = &avr32_tcg_ops;
}

static const TypeInfo avr32_cpu_type_info[] = {
    {
        .name = TYPE_AVR32A_CPU,
        .parent = TYPE_CPU,
        .instance_size = sizeof(AVR32ACPU),
        .instance_align = __alignof(AVR32ACPU),
        .class_size = sizeof(AVR32ACPUClass),
        .class_init = avr32_cpu_class_init,
        .abstract = true,
    },
    {
        /* AVR32 UC3 core (AVR32A microarchitecture), e.g. AT32UC3A0512 */
        .name = AVR32A_CPU_TYPE_NAME("uc3"),
        .parent = TYPE_AVR32A_CPU,
    },
};

DEFINE_TYPES(avr32_cpu_type_info)
