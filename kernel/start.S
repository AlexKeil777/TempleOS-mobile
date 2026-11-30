// start.S - entry point, relocation, MMU and exception vectors.
//
// The Samsung bootloader jumps to the first byte of the kernel blob, wherever
// it put it (0x80080000 as far as anyone knows; uniLoader assumes "unknown"),
// at EL1 or EL2 with the MMU off.  QEMU's -kernel does the same at 0x40080000.
// We copy the whole blob to the address it was linked at and run from there.

#define F_SP   248
#define F_ELR  256
#define F_ESR  272
#define F_FPSR 288
#define F_Q    304
#define F_SIZE 816

#define MAIR_VAL  0x4404ff   // attr0 normal write-back, attr1 device nGnRE, attr2 normal non-cacheable
// T0SZ=25 (39-bit VA), walks inner/outer write-back, inner shareable, 4K granule,
// no TTBR1 walks, 40-bit physical addresses
#define TCR_VAL   (25 | (1 << 8) | (1 << 10) | (3 << 12) | (1 << 23) | (2 << 32))

        .section .text.head, "ax"
        .globl  _head
_head:
        b       entry                   // arm64 "Image" header, so QEMU -kernel and
        .long   0                       // the Samsung bootloader treat us as a kernel
        .quad   0x80000                 // text_offset
        .quad   0                       // image_size: build.py writes the blob's length
        .quad   0xa                     // little endian, 4K pages, anywhere in RAM
        .quad   0, 0, 0
        .ascii  "ARM\x64"
        .long   0
        .globl  img_header              // 0x40: filled in by build.py
img_header:
        .ascii  "TOSPHONE"
        .long   0, 0                    // platform, flags
        .quad   0, 0, 0, 0              // tar offset/size, build time, cmdline offset
        .quad   0                       // image_len: bytes to relocate (whole blob)
        .quad   0

entry:
        msr     daifset, #0xf
        mov     x19, x0                 // DTB from the bootloader (unused, kept for debugging)
        mrs     x9, CurrentEL
        ubfx    x9, x9, #2, #2
        mov     x20, x9                 // the level we were started at, for the boot text
        cmp     x9, #2
        b.lo    in_el1
        b.hi    .                       // EL3: not a configuration we know
        // EL2 -> EL1h, with nothing trapped to EL2
        mov     x9, #(1 << 31)          // HCR_EL2.RW: EL1 is AArch64
        msr     hcr_el2, x9
        mov     x9, #0x33ff
        msr     cptr_el2, x9
        msr     hstr_el2, xzr
        mov     x9, #3
        msr     cnthctl_el2, x9         // EL1 may use the physical counter and timer
        msr     cntvoff_el2, xzr
        mrs     x9, midr_el1
        msr     vpidr_el2, x9
        mrs     x9, mpidr_el1
        msr     vmpidr_el2, x9
        msr     S3_4_C2_C1_0, xzr       // VTTBR_EL2
        mov     x9, #0x3c5              // EL1h, DAIF masked
        msr     spsr_el2, x9
        adr     x9, in_el1
        msr     elr_el2, x9
        eret

in_el1:
        msr     spsel, #1               // on SP_EL1, as the vectors expect of the kernel
        mrs     x9, sctlr_el1           // MMU and caches off, whatever the loader left
        bic     x9, x9, #1
        bic     x9, x9, #(1 << 2)
        bic     x9, x9, #(1 << 12)
        msr     sctlr_el1, x9
        isb
        adr     x0, _head               // where we are
        ldr     x1, =_head              // where we belong
        adr     x9, img_header
        ldr     x2, [x9, #0x30]         // image_len, a multiple of 16
        cbnz    x2, 1f
        ldr     x2, =_file_end          // not filled in: just the linked part
        sub     x2, x2, x1
1:      cmp     x0, x1
        b.eq    relocated
        b.hi    copy_fwd
        add     x3, x0, x2              // destination above source: copy backwards
        add     x4, x1, x2
1:      ldp     x5, x6, [x3, #-16]!
        stp     x5, x6, [x4, #-16]!
        cmp     x3, x0
        b.hi    1b
        b       copied
copy_fwd:
        mov     x3, x0
        mov     x4, x1
        add     x5, x0, x2
1:      ldp     x6, x7, [x3], #16
        stp     x6, x7, [x4], #16
        cmp     x3, x5
        b.lo    1b
copied:
        ic      iallu
        dsb     sy
        isb
        ldr     x9, =relocated
        br      x9

relocated:
        ldr     x9, =__kstack_top
        mov     sp, x9
        mov     x9, #(3 << 20)          // CPACR_EL1.FPEN: FP/SIMD without traps
        msr     cpacr_el1, x9
        isb
        ldr     x9, =vectors
        msr     vbar_el1, x9
        ldr     x9, =__bss_start
        ldr     x10, =__bss_end
1:      cmp     x9, x10
        b.hs    2f
        stp     xzr, xzr, [x9], #16
        b       1b
2:      ldr     x9, =img_header
        ldr     w0, [x9, #8]            // platform
        bl      mmu_init                // page tables, written with the MMU off
        // We wrote the image, .bss and the tables with caches off; drop any
        // stale lines the bootloader left for these addresses.
        mrs     x3, ctr_el0
        ubfx    x3, x3, #16, #4
        mov     x4, #4
        lsl     x4, x4, x3              // D-cache line size
        ldr     x0, =_head
        ldr     x1, =__bss_end
        sub     x5, x4, #1
        bic     x0, x0, x5
1:      dc      ivac, x0
        add     x0, x0, x4
        cmp     x0, x1
        b.lo    1b
        dsb     sy
        ldr     x9, =MAIR_VAL
        msr     mair_el1, x9
        ldr     x9, =TCR_VAL
        msr     tcr_el1, x9
        ldr     x9, =l1_table
        msr     ttbr0_el1, x9
        isb
        tlbi    vmalle1
        dsb     nsh
        isb
        // The same value on the phone as in QEMU, whatever the bootloader
        // left: MMU and both caches on (M, C, I) and the bits that must be 1.
        // No WXN, as the JIT writes code it then runs.  No alignment checks,
        // on data or on the stack pointer: QEMU makes neither, so nothing
        // here was ever tried with them.
        ldr     x9, =0x30d01805
        msr     sctlr_el1, x9
        isb
        ic      iallu
        dsb     nsh
        isb
        mov     x0, x19
        mov     x1, x20
        mov     x29, #0
        mov     x30, #0
        bl      kmain
        b       .

// void enter_frame(struct frame *f): start running f (the process) from kmain.
// The frame is copied to the top of the kernel stack, where every exception
// builds its own, and kmain's C frames below it are abandoned.
        .globl  enter_frame
enter_frame:
        ldr     x1, =__kstack_top
        sub     x1, x1, #F_SIZE
        mov     x5, x1
        mov     x2, #F_SIZE
1:      ldp     x3, x4, [x0], #16
        stp     x3, x4, [x1], #16
        subs    x2, x2, #16
        b.ne    1b
        mov     sp, x5
        b       exc_return

// ---------------------------------------------------------------- vectors
        .macro  VENT kind, from
        .balign 0x80
        sub     sp, sp, #F_SIZE
        stp     x0, x1, [sp, #0]
        mov     x0, #\kind
        mov     x1, #\from
        b       exc_save
        .endm

        .balign 0x800
        .globl  vectors
vectors:
        VENT    0, 1                    // current EL, SP_EL0: the process
        VENT    1, 1
        VENT    2, 1
        VENT    3, 1
        VENT    0, 0                    // current EL, SP_EL1: the kernel itself
        VENT    1, 0
        VENT    2, 0
        VENT    3, 0
        VENT    0, 2                    // lower EL: never used
        VENT    1, 2
        VENT    2, 2
        VENT    3, 2
        VENT    0, 3
        VENT    1, 3
        VENT    2, 3
        VENT    3, 3

exc_save:
        stp     x2, x3, [sp, #16]
        stp     x4, x5, [sp, #32]
        stp     x6, x7, [sp, #48]
        stp     x8, x9, [sp, #64]
        stp     x10, x11, [sp, #80]
        stp     x12, x13, [sp, #96]
        stp     x14, x15, [sp, #112]
        stp     x16, x17, [sp, #128]
        stp     x18, x19, [sp, #144]
        stp     x20, x21, [sp, #160]
        stp     x22, x23, [sp, #176]
        stp     x24, x25, [sp, #192]
        stp     x26, x27, [sp, #208]
        stp     x28, x29, [sp, #224]
        mrs     x2, sp_el0
        stp     x30, x2, [sp, #240]
        mrs     x2, elr_el1
        mrs     x3, spsr_el1
        stp     x2, x3, [sp, #F_ELR]
        mrs     x2, esr_el1
        mrs     x3, far_el1
        stp     x2, x3, [sp, #F_ESR]
        mrs     x2, fpsr
        mrs     x3, fpcr
        stp     x2, x3, [sp, #F_FPSR]
        add     x2, sp, #F_Q
        stp     q0, q1, [x2, #0]
        stp     q2, q3, [x2, #32]
        stp     q4, q5, [x2, #64]
        stp     q6, q7, [x2, #96]
        stp     q8, q9, [x2, #128]
        stp     q10, q11, [x2, #160]
        stp     q12, q13, [x2, #192]
        stp     q14, q15, [x2, #224]
        stp     q16, q17, [x2, #256]
        stp     q18, q19, [x2, #288]
        stp     q20, q21, [x2, #320]
        stp     q22, q23, [x2, #352]
        stp     q24, q25, [x2, #384]
        stp     q26, q27, [x2, #416]
        stp     q28, q29, [x2, #448]
        stp     q30, q31, [x2, #480]
        mov     x2, x0                  // kind
        mov     x3, x1                  // from
        mov     x0, sp
        mov     x1, x2
        mov     x2, x3
        mov     x29, #0
        bl      exception               // void exception(struct frame *, int kind, int from)
exc_return:
        add     x2, sp, #F_Q
        ldp     q0, q1, [x2, #0]
        ldp     q2, q3, [x2, #32]
        ldp     q4, q5, [x2, #64]
        ldp     q6, q7, [x2, #96]
        ldp     q8, q9, [x2, #128]
        ldp     q10, q11, [x2, #160]
        ldp     q12, q13, [x2, #192]
        ldp     q14, q15, [x2, #224]
        ldp     q16, q17, [x2, #256]
        ldp     q18, q19, [x2, #288]
        ldp     q20, q21, [x2, #320]
        ldp     q22, q23, [x2, #352]
        ldp     q24, q25, [x2, #384]
        ldp     q26, q27, [x2, #416]
        ldp     q28, q29, [x2, #448]
        ldp     q30, q31, [x2, #480]
        ldp     x2, x3, [sp, #F_FPSR]
        msr     fpsr, x2
        msr     fpcr, x3
        ldp     x2, x3, [sp, #F_ELR]
        msr     elr_el1, x2
        msr     spsr_el1, x3
        ldp     x30, x2, [sp, #240]
        msr     sp_el0, x2
        ldp     x0, x1, [sp, #0]
        ldp     x2, x3, [sp, #16]
        ldp     x4, x5, [sp, #32]
        ldp     x6, x7, [sp, #48]
        ldp     x8, x9, [sp, #64]
        ldp     x10, x11, [sp, #80]
        ldp     x12, x13, [sp, #96]
        ldp     x14, x15, [sp, #112]
        ldp     x16, x17, [sp, #128]
        ldp     x18, x19, [sp, #144]
        ldp     x20, x21, [sp, #160]
        ldp     x22, x23, [sp, #176]
        ldp     x24, x25, [sp, #192]
        ldp     x26, x27, [sp, #208]
        ldp     x28, x29, [sp, #224]
        add     sp, sp, #F_SIZE
        eret

        .ltorg

        .section .bss.stack, "aw", %nobits
        .balign 16
        .space  0x20000
        .globl  __kstack_top
__kstack_top:
