/* The Cortex-M3 runs from address 0 of the AVD's "code" memory. */
ENTRY(start)
SECTIONS {
	. = 0x00000000;
	.vectors : { *(.vectors) }
	.text ALIGN(0x100) : { *(.text*) }
	/DISCARD/ : { *(.ARM.attributes) *(.comment) }
}
