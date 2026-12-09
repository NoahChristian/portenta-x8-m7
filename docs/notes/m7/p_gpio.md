# Notes on `m7/src/p_gpio.c`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## Pin numbering and the refused interrupt

**Which pin is which number.** The board's order, from its pinout: seven plain
pins, then the eight analog inputs, the two CAN pairs, the four serial pins
and the PWM pins. So most of these pins are **also** a peripheral's pin, and the
host may take one as a plain pin at any time; this side obeys, which takes it
from the peripheral until that peripheral is set up again. That is the stock
behavior and the hardware's, not a choice made here.

**One pin is refused an interrupt.** The part has one external interrupt line per
pin **number**, shared by every port, and line 15 is the inter-chip link's
slave-select edge on PA15. Expander pin 28 is PD15; enabling its interrupt
would move line 15 to port D and the link would stop seeing its own exchanges
begin. The pin still works as an input and an output.
