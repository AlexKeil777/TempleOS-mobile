/* link.ld - one flat image: kernel, musl and Aiwnios, then (appended by
 * build.py) the file tree and the command line.  start.S copies the blob to
 * 0x88000000 and runs it there; .bss starts at 0x8E000000 so the appended
 * parts (up to 96 MB in all) never collide with it. */
ENTRY(_head)
SECTIONS
{
  . = 0x88000000;
  .text : {
    KEEP(*(.text.head))
    *(.text .text.*)
  }
  .rodata : ALIGN(16) { *(.rodata .rodata.*) }
  .data : ALIGN(16) {
    *(.data .data.*)
    PROVIDE_HIDDEN(__init_array_start = .);
    KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
    KEEP(*(.init_array))
    PROVIDE_HIDDEN(__init_array_end = .);
    PROVIDE_HIDDEN(__fini_array_start = .);
    KEEP(*(.fini_array))
    PROVIDE_HIDDEN(__fini_array_end = .);
  }
  .tdata : ALIGN(64) { __tdata_start = .; *(.tdata .tdata.*) __tdata_end = .; }
  .tbss : ALIGN(64) { __tbss_start = .; *(.tbss .tbss.*) __tbss_end = .; }
  . = ALIGN(4096);
  _file_end = .;
  . = 0x8E000000;
  .bss (NOLOAD) : {
    __bss_start = .;
    *(.bss .bss.* COMMON)
    . = ALIGN(16);
    __bss_end = .;
  }
  _end = .;
  /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.ARM.exidx*) *(.interp) }
}
