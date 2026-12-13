/* Minimal Cortex-M startup: vector table, .data copy, .bss clear, call main(). */
#include <stdint.h>

#include "platform.h"

extern uint32_t _estack, _sidata, _sdata, _edata, _sbss, _ebss;
int main(void);
void Reset_Handler(void);
void Fault_Handler(void);

typedef void (*handler_t)(void);

typedef struct {
    uint32_t  initial_sp;
    handler_t handlers[15]; /* Reset, NMI, HardFault, ... SysTick */
} vector_table_t;

__attribute__((section(".isr_vector"), used)) const vector_table_t vector_table = {
    .initial_sp = (uint32_t)&_estack,
    .handlers = {Reset_Handler, Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler,
                 Fault_Handler, Fault_Handler, 0, 0, 0, 0, Fault_Handler, 0, 0, Fault_Handler},
};

void Reset_Handler(void)
{
    const uint32_t *src = &_sidata;
    for (uint32_t *dst = &_sdata; dst < &_edata; ++dst) {
        *dst = *src++;
    }
    for (uint32_t *dst = &_sbss; dst < &_ebss; ++dst) {
        *dst = 0U;
    }
    plat_exit(main());
    for (;;) {
    }
}

/* Any fault means the self-test failed: say so and leave with a non-zero code. */
void Fault_Handler(void)
{
    plat_puts("FAULT\n");
    plat_exit(2);
    for (;;) {
    }
}
