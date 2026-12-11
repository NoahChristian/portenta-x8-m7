/* SPDX-License-Identifier: MIT
 * Code TCM as the M4 sees it; its reset fetch at address 0 aliases this. */
MEMORY
{
	TCML (rx) : ORIGIN = 0x1FFE0000, LENGTH = 128K
}
ENTRY(reset_handler)
SECTIONS
{
	.text : {
		KEEP(*(.vectors))
		*(.text*)
		*(.rodata*)
	} > TCML
	/DISCARD/ : { *(.ARM.*) *(.comment) }
}
