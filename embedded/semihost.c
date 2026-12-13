/* ARM semihosting: the program asks the debugger/emulator (QEMU) to print and to exit. */
#include <stdint.h>

#include "platform.h"

#define SYS_WRITE0 0x04
#define SYS_EXIT_EXTENDED 0x20
#define ADP_STOPPED_APPLICATION_EXIT 0x20026U

static void semihost_call(int op, const void *arg)
{
    register int         r0 __asm__("r0") = op;
    register const void *r1 __asm__("r1") = arg;
    __asm__ volatile("bkpt 0xAB" : "+r"(r0) : "r"(r1) : "memory");
}

void plat_puts(const char *s)
{
    semihost_call(SYS_WRITE0, s);
}

void plat_exit(int code)
{
    const uint32_t block[2] = {ADP_STOPPED_APPLICATION_EXIT, (uint32_t)code};
    semihost_call(SYS_EXIT_EXTENDED, block);
}
