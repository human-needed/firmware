// SPDX-License-Identifier: FSL-1.1-ALv2
#pragma once
// TinyUSB includes one nrfx header, which wants these. The nrfx drivers themselves are not used.
#define NRFX_ASSERT(expression)
#define NRFX_STATIC_ASSERT(expression)          _Static_assert(expression, "nrfx")
#define NRFX_IRQ_PRIORITY_SET(irq, priority)    NVIC_SetPriority(irq, priority)
#define NRFX_IRQ_ENABLE(irq)                    NVIC_EnableIRQ(irq)
#define NRFX_IRQ_IS_ENABLED(irq)                NVIC_GetEnableIRQ(irq)
#define NRFX_IRQ_DISABLE(irq)                   NVIC_DisableIRQ(irq)
