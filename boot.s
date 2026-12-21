.set MB2_MAGIC,    0xE85250D6
.set MB2_ARCH,     0
.set MB2_LENGTH,   (mb2_header_end - mb2_header_start)
.set MB2_CHECKSUM, -(MB2_MAGIC + MB2_ARCH + MB2_LENGTH)

.section .multiboot
.align 8
mb2_header_start:
    .long MB2_MAGIC
    .long MB2_ARCH
    .long MB2_LENGTH
    .long MB2_CHECKSUM

    /* Framebuffer tag (Type 5) */
    .align 8
    .short 5
    .short 0
    .long 20
    .long 1024
    .long 768
    .long 32

    /* End tag (Type 0) */
    .align 8
    .short 0
    .short 0
    .long 8
mb2_header_end:

.section .bss
.align 16
stack_bottom:
.skip 65536
stack_top:

.section .text
.global _start
.type _start, @function
_start:
    cli
    mov $stack_top, %esp

    /* Note: When using Framebuffer Tag (Type 5), GRUB puts the screen in
       graphical framebuffer mode, so writing to 0xB8000 won't be visible,
       but it is safe to keep for text-mode fallback debugging. */
    movl $0x2F4F2F42, 0xB8000

    pushl %ebx          /* Multiboot2 info structure pointer */
    pushl %eax          /* Multiboot2 bootloader magic (0x36D76289) */
    call kernel_main

1:  hlt
    jmp 1b
