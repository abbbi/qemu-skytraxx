/*
 * QEMU AVR32 CPU QOM header (target agnostic)
 *
 * Copyright (c) 2022-2023 Florian Göhler, Johannes Willbold
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#ifndef AVR32_CPU_QOM_H
#define AVR32_CPU_QOM_H

#include "hw/core/cpu.h"

#define TYPE_AVR32A_CPU "avr32a-cpu"

OBJECT_DECLARE_CPU_TYPE(AVR32ACPU, AVR32ACPUClass, AVR32A_CPU)

#define AVR32A_CPU_TYPE_SUFFIX "-" TYPE_AVR32A_CPU
#define AVR32A_CPU_TYPE_NAME(name) (name AVR32A_CPU_TYPE_SUFFIX)

#endif /* AVR32_CPU_QOM_H */
