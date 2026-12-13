/* Memory map of the QEMU mps2-an386 machine (Cortex-M4): code RAM at 0x0, data RAM at
 * 0x20000000. Sizes are the machine's, not those of a real microcontroller. */
MEMORY
{
  FLASH (rx)  : ORIGIN = 0x00000000, LENGTH = 1M
  RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 256K
}
ENTRY(Reset_Handler)
_stack_size = 8K;
SECTIONS
{
  .text : {
    KEEP(*(.isr_vector))
    *(.text*)
    *(.rodata*)
    . = ALIGN(4);
  } > FLASH
  _sidata = LOADADDR(.data);
  .data : {
    _sdata = .;
    *(.data*)
    . = ALIGN(4);
    _edata = .;
  } > RAM AT > FLASH
  .bss (NOLOAD) : {
    _sbss = .;
    *(.bss*)
    *(COMMON)
    . = ALIGN(4);
    _ebss = .;
  } > RAM
  .stack (NOLOAD) : {
    . = ALIGN(8);
    . += _stack_size;
    _estack = .;
  } > RAM
  /DISCARD/ : { *(.ARM.exidx*) *(.ARM.attributes*) }
}
