/*
 * guest.ld — link guest.o so that _start lands at offset 0 of the
 * output. We use objcopy -O binary on the resulting ELF, which strips
 * everything except the .text bytes. The host then loads those bytes
 * at guest physical 0.
 */
ENTRY(_start)

PHDRS {
    text PT_LOAD;
}

SECTIONS
{
    . = 0;
    .text : { *(.text*) *(.rodata*) } :text
    /DISCARD/ : { *(.note*) *(.comment*) *(.eh_frame*) }
}
