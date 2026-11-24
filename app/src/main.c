/*
 * Portenta X8 bring-up - the smallest thing that proves the board definition.
 *
 * SPDX-License-Identifier: MIT
 *
 * WHAT THIS IS FOR. Nothing here is the application. This exists so that the
 * board definition can be built, linked and inspected before any real code
 * depends on it, and so that the one thing that silently stops a Cortex-M4
 * image from running on this board can be checked without a debugger.
 *
 * THE CHECK THAT MATTERS. The Cortex-M7 decides whether to start this core by
 * reading the first word of flash bank 2 and testing its top byte:
 *
 *   (first_word & 0xFF000000) == 0x10000000
 *
 * The first word of an Arm vector table is the initial stack pointer, so an
 * image whose stack is not in 0x10xxxxxx is never started - with no error and
 * no output. The build-time assertion below turns that silent runtime nothing
 * into a loud compile-time failure, which is the whole point: the failure it
 * guards against cannot be observed on the board.
 *
 * See docs/HARDWARE_FROM_MANUAL.md for why two addresses name one memory.
 */

#include <zephyr/kernel.h>
#include <zephyr/devicetree.h>
#include <zephyr/sys/util.h>

#if defined(CONFIG_SOC_STM32H747XX_M4)

/*
 * The region this image's stack is placed in, taken from the device tree
 * rather than written down again here - so that changing the board file
 * changes this check too, instead of leaving it asserting something that is
 * no longer true.
 */
#define SRAM_BASE DT_REG_ADDR(DT_CHOSEN(zephyr_sram))

BUILD_ASSERT((SRAM_BASE & 0xFF000000UL) == 0x10000000UL,
	     "This Cortex-M4 image would be SILENTLY IGNORED by the Cortex-M7. "
	     "Its stack must live in the D2 memory seen over AXI at "
	     "0x10000000, not the same memory seen over AHB at 0x30000000. "
	     "Point zephyr,sram at the 0x10000000 node in the board device "
	     "tree. See docs/HARDWARE_FROM_MANUAL.md.");

#endif /* CONFIG_SOC_STM32H747XX_M4 */

int main(void)
{
	/*
	 * No printing. This board's console pins have never been confirmed to
	 * reach a connector, so anything written here goes to a pin that goes
	 * nowhere - and whoever adds a print to find out why something is not
	 * working sees nothing, concludes the code never ran, and goes looking
	 * in the flash write and the launch check instead.
	 *
	 * Staying alive is the whole behavior. Whether this core is running
	 * at all is answered over the link to the application processor, which
	 * is the next thing to be built.
	 */
	while (1) {
		k_sleep(K_FOREVER);
	}

	return 0;
}
