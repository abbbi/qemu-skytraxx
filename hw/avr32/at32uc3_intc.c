/*
 * QEMU AVR32 INTC
 *
 * Copyright (c) 2023, Florian Göhler, Johannes Willbold
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see
 * <http://www.gnu.org/licenses/lgpl-2.1.html>
 */

#include "qemu/osdep.h"
#include "qemu/module.h"
#include "qemu/log.h"
#include "hw/avr32/at32uc3_intc.h"
#include "migration/vmstate.h"
#include "hw/core/sysbus.h"



static void at32uc3_intc_reset(DeviceState *dev)
{
    AT32UC3INTCState* s = AT32UC3_INTC(dev);
    for(int i = 0; i < 64; ++i) {
        s->priority_regs[i] = 0;
    }

    s->grp_req_lines = 0;
    s->val_req_lines = 0;
}

static uint64_t at32uc_intc_read(void *opaque, hwaddr addr, unsigned int size)
{
    AT32UC3INTCState* s = AT32UC3_INTC(opaque);

    if(addr < 0x100) {
        return s->priority_regs[addr >> 2];
    } else if (addr < 0x200) {
        return s->request_regs[(addr - 0x100) >> 2];
    } else if (addr <= 0x20c) {
        int level = 3 - ((addr - 0x200) >> 2);
        /* Live value: first pending group at this level, else the last seen */
        for (int i = 0; i < AT32UC3_INTC_NUM_GROUPS; ++i) {
            if ((s->grp_req_lines & (1ull << i)) &&
                ((s->priority_regs[i] & AT32UC3_INTC_IPR_INTLEVEL) >> 30) == level) {
                s->cause[level] = i;
                break;
            }
        }
        return s->cause[level];
    } else {
        qemu_log_mask(LOG_GUEST_ERROR, "[at32uc_intc_read] unknown addr=0x%" HWADDR_PRIx "\n", addr);
        return 0xdeadbeef;
    }
}

static void at32uc_intc_write(void *opaque, hwaddr addr, uint64_t val64, unsigned int size) {
    AT32UC3INTCState* s = AT32UC3_INTC(opaque);

    if(addr >= 0x100) {
        qemu_log_mask(LOG_GUEST_ERROR, "[at32uc_intc_write] IRR/ICR are read-only\n");
    } else {
        s->priority_regs[addr >> 2] = val64;
    }
}

#define PENDING_INTO 0
#define PENDING_INT1 1
#define PENDING_INT2 2
#define PENDING_INT3 3
#define IRQ_EXEC_MASKED_GM 0xf1
#define IRQ_EXEC_MASKED_IM 0xff

static int perform_intr_priorization(AT32UC3INTCState* s)
{
    uint8_t intlevel = 0;
    AVR32ACPU *cpu = s->cpu;

    if(cpu->env.sflags[16]) {
        // All interrupts are masked with the Global Interrupt Mask right no
        return IRQ_EXEC_MASKED_GM;
    }

    // Request Masking
    s->val_req_lines = 0;
    for(int i = 0; i < 64; ++i) {
        if(s->grp_req_lines & (1l << i)) {
            intlevel = (s->priority_regs[i] & AT32UC3_INTC_IPR_INTLEVEL) >> 30;

            if(!cpu->env.sflags[17 + intlevel]) {
                s->val_req_lines |= (1l << i);
            }
        }
    }

    // Prioritization
    // Check which grp with an active ValReqLine has the highest INTLEVEL

    uint8_t intlevel_seen = 0;
    int highest_intlevel = -1;

    for(int i = 0; i < 64; ++i) {
        if(s->val_req_lines & (1l << i)) {
            intlevel = (s->priority_regs[i] & AT32UC3_INTC_IPR_INTLEVEL) >> 30;

            if((intlevel_seen & (1 << intlevel)) == 0) {
                s->cause[intlevel] = i;
                intlevel_seen |= 1 << intlevel;
            }

            if(intlevel > highest_intlevel) {
                highest_intlevel = intlevel;
            }
        }
    }

    if(highest_intlevel == -1) {
        highest_intlevel = IRQ_EXEC_MASKED_IM;
    }

    return highest_intlevel;
}

static void intc_set_line(AT32UC3INTCState *s, int grp, int line, int level)
{
    CPUState *cs = CPU(s->cpu);

    if (level > 0) {
        s->request_regs[grp] |= 1u << line;
        s->grp_req_lines |= 1ull << grp;
    } else {
        s->request_regs[grp] &= ~(1u << line);
        if (!s->request_regs[grp]) {
            s->grp_req_lines &= ~(1ull << grp);
        }
    }

    if (s->grp_req_lines) {
        cpu_interrupt(cs, CPU_INTERRUPT_HARD);
    } else {
        cpu_reset_interrupt(cs, CPU_INTERRUPT_HARD);
    }
}


/* Direct numbering: input n = group * 32 + line */
static void avr32_set_irq_direct(void *opaque, int n, int level)
{
    intc_set_line(AT32UC3_INTC(opaque), n / 32, n % 32, level);
}

/* Returns the priority reg that refers to the highest intlevel */
uint32_t avr32_intc_get_pending_intr(void *opaque)
{
    AT32UC3INTCState *intc = opaque;
    uint8_t highest_intlevel = perform_intr_priorization(intc);
    if(highest_intlevel <= PENDING_INT3) {
        return intc->priority_regs[intc->cause[highest_intlevel]];
    } else {
        return AVR32_NO_PENDING_IRQ;
    }
}

static const MemoryRegionOps intc_ops = {
        .read = at32uc_intc_read,
        .write = at32uc_intc_write,
        .endianness = DEVICE_BIG_ENDIAN,
        .valid = {
                .min_access_size = 4,
                .max_access_size = 4
        }
};

static void at32uc3_intc_realize(DeviceState *dev, Error **errp)
{
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);
    AT32UC3INTCState *s = AT32UC3_INTC(dev);
    sysbus_init_irq(sbd, &s->irq);

    memory_region_init_io(&s->mmio, OBJECT(s), &intc_ops, s, TYPE_AT32UC3_INTC, 0x400);
    sysbus_init_mmio(sbd, &s->mmio);

    qdev_init_gpio_in_named(dev, avr32_set_irq_direct, AT32UC3_INTC_GRPLINE,
                            AT32UC3_INTC_NUM_GROUPS * 32);
}

static void at32uc3_intc_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = at32uc3_intc_realize;
    device_class_set_legacy_reset(dc, at32uc3_intc_reset);
}

static const TypeInfo at32uc3_intc_info = {
        .name           = TYPE_AT32UC3_INTC,
        .parent         = TYPE_SYS_BUS_DEVICE,
        .instance_size  = sizeof(AT32UC3INTCState),
        .class_init     = at32uc3_intc_class_init,
};

static void at32uc3_intc_register_types(void)
{
    type_register_static(&at32uc3_intc_info);
}

type_init(at32uc3_intc_register_types)