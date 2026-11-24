# Read from documentation, never observed on this board

Everything on this page came from a datasheet or from a vendor's published
source tree. **None of it has been seen on hardware here.** When a fact is
confirmed by measurement it moves to `MEASURED.md` and is *deleted* from this
page, because a fact with two homes eventually has two values.

Sources are named per section so a wrong entry can be traced to what was
misread.

## The two processors

| | |
|---|---|
| Application processor | NXP i.MX 8M Mini — 4 x Cortex-A53, plus a Cortex-M4 of its own |
| Coprocessor | STMicroelectronics STM32H747AII6 — Cortex-M7 at 480 MHz, Cortex-M4 at 240 MHz |

**The STM32 is the AI package, 112 pins — not the XI's 168.**

Counted from the two pin-control files rather than taken from a summary:

| Package | GPIO ports present |
|---|---|
| AI — this board | A, B, C, D, E, F, G, H |
| XI — the Portenta H7 | A, B, C, D, E, F, G, H, I, J, K |

**Ports I, J and K are all absent here.** An earlier note on this page said
"J and K", which was carried over from somebody else's analysis and was wrong
about port I. Corrected 2026-11-23 by listing the pin node names in each file
and comparing the sets.

The practical consequence is that a pin assignment copied from documentation
for the larger package names pins that do not exist, and the failure appears
at bring-up rather than at compile time. In the Portenta H7's own Zephyr board
files this costs `uart4` receive on PI9, `spi2` on PI0 and PI1, and the USB
ULPI direction pin on PI11 — all unusable on this board.

Check every pin against `stm32h747a(g-i)ix-pinctrl.dtsi`.

Source: Arduino Portenta X8 datasheet ABX00049, sections 5.1 and 5.2; Zephyr
pin-control device-tree include files.

## The inter-chip link

The i.MX is the serial peripheral interface (SPI) master and the STM32 is the
slave. Every transfer is master-initiated; the STM32 raises an interrupt line
to ask for one.

| | |
|---|---|
| i.MX peripheral | `ecspi3` |
| `spi-max-frequency` in the device tree | 20 MHz |
| Rate the Linux driver requests | 25 MHz |
| STM32 peripheral | SPI3, slave, mode 0, direct memory access (DMA) both directions |
| STM32 pins | PA15 negative slave select (NSS), PC10 serial clock (SCK), PC12 master out slave in (MOSI), PC11 master in slave out (MISO) |
| i.MX pads | `UART1_RXD` clock, `UART1_TXD` MOSI, `UART2_RXD` MISO, chip select software-driven on `UART2_TXD_GPIO5_IO25` |

Raw ceiling at 20 MHz is about 2.5 MB/s before per-exchange overhead. **That
number is arithmetic, not a measurement**, and the figure that matters is how
many master-initiated round trips per second actually occur — see the open
question in `MEASURED.md`.

All four STM32 pins exist on the AI package and are named in Zephyr's
pin-control file for it, so the link needs no pin-control work of our own:
`spi3_nss_pa15`, `spi3_sck_pc10`, `spi3_miso_pc11`, `spi3_mosi_pc12`. Checked
2026-11-23 against `stm32h747a(g-i)ix-pinctrl.dtsi`.

Source: `arduino/portentax8-stm32h7-fw` `doc/PROTOCOL.md` and `src/spi.c`;
`arduino/meta-partner-arduino`
`recipes-bsp/device-tree/lmp-device-tree/portenta-x8/ov_som_x8h7.dts`.

## Control and debug lines between the chips

| i.MX line | Function |
|---|---|
| `GPIO1_IO8` | STM32 SWDIO |
| `GPIO1_IO15` | STM32 SWCLK |
| `GPIO1_IO10` | STM32 NRST |
| `GPIO1_IO11` | STM32 BOOT0, pulled down, not driven by the stock OpenOCD configuration |
| `GPIO1_IO9` | STM32 interrupt to the host, active low |
| `GPIO1_IO14` | flow control, role not explained in the vendor source |

**Linux reflashes the STM32 by bit-banging serial wire debug (SWD) over these
general-purpose input/output (GPIO) lines**, using OpenOCD running on the i.MX
with the `imx_gpio` adapter driver. No external probe and no cable are
involved. SWD does not depend on the Cortex-M7 executing, which is what makes a
bad M7 image recoverable rather than a bench visit.

One caution carried from the vendor configuration: its timing coefficients
carry a comment saying they were calibrated for a different i.MX part at a
different clock. They evidently work, but they are not tuned for this chip.

Source: `arduino/portentax8-stm32h7-fw` `openocd/openocd_script-imx_gpio.cfg`,
`scripts/program.sh`, `scripts/program-h7.sh`, and the device-tree excerpt in
`doc/PROTOCOL.md`.

## Wire format

Each exchange is two SPI transfers. First a 4-byte header, then one full-duplex
payload exchange whose length is the larger of the two sides' queued lengths.

```
header    size   u16   total superframe length, maximum 2048 bytes
          check  u16   the length XOR 0x5555

superframe = zero or more subframes, concatenated
subframe   peripheral u8
           opcode     u8
           size       u16
           data       size bytes
```

There is no payload cyclic redundancy check (CRC), no acknowledgment and no
retry. The only integrity field is the 2-byte header check.

**The Linux driver truncates at 1024 bytes**, so although the documented
superframe limit is 2048, the practical per-subframe ceiling is 1024.

Source: `arduino/portentax8-stm32h7-fw` `doc/PROTOCOL.md`;
`arduino/meta-partner-arduino` `recipes-kernel/kernel-modules/x8h7/x8h7_drv.c`
(`X8H7_PKT_SIZE`).

## Peripheral identifiers

The Linux hook table has 16 entries; the STM32 dispatcher allows 20. A subframe
whose identifier has no registered Linux hook is dropped silently.

| Identifier | Owner |
|---|---|
| `0x01` | analog-to-digital converter (ADC), exposed as industrial input/output (IIO) |
| `0x02` | pulse-width modulation (PWM) |
| `0x03`, `0x04` | controller area network (CAN) controllers 1 and 2 |
| `0x05` | universal asynchronous receiver/transmitter (UART), a tty device |
| `0x06` | real-time clock (RTC) |
| `0x07` | general-purpose input/output |
| `0x09` | STM32 firmware version and unique identifier, `/dev/x8h7_h7` |
| `0x0A` | generic byte pipe, `/dev/x8h7_ui` |

Free below 16: `0x08` and `0x0B` through `0x0F`.

**`0x0A` is the one this project rides.** Its Linux module is a plain character
device: a write becomes one subframe with opcode `0x01`, a read blocks until
data arrives. Up to 1024 bytes per write; a packet that would overflow the
buffer is dropped. In stock firmware the STM32's M7 forwards this channel to
its M4 over remote processor messaging (RPMsg).

Source: `recipes-kernel/kernel-modules/x8h7/` — `x8h7.h`, `x8h7_drv.c`,
`x8h7_ui.c`, `x8h7_h7.c`, `x8h7_adc.c`, `x8h7_uart.c`.

## Flashing paths

| Target | Mechanism |
|---|---|
| STM32 Cortex-M7 | OpenOCD over bit-banged SWD from Linux, image at `0x08000000` |
| STM32 Cortex-M4 | flash bank 2 at `0x08100000`, 1 MB; the M7 checks the first word and starts the core |

The Cortex-M4 address is confirmed independently by the vendor's own build
configuration for this board, which is useful because it is a different source
from the device header:

```
portenta_x8.build.extra_ldflags = -DCM4_BINARY_START=0x08100000 \
                                  -DCM4_BINARY_END=0x08200000
portenta_x8.build.mcu           = cortex-m4
portenta_x8.build.fpu           = -mfpu=fpv4-sp-d16
portenta_x8.upload.tool         = adb
```

So the Cortex-M4 owns a 1 MB window at `0x08100000`, has a single-precision
floating-point unit, and the vendor's upload path runs over the Android Debug
Bridge. This matches the `flash1` node Zephyr already declares for this part,
so no partition work of our own is needed.

## Carrier switches, and what they must be for this board

From the carrier's datasheet, revision dated 19/11/2026. Three switches, and
two of them have a required position for **this** board specifically rather
than for the carrier's other supported modules.

| Switch | Name | Required here |
|---|---|---|
| `SW1` | boot select | **all positions OFF** — normal operation. All positions ON selects boot mode |
| `SW2` | controller area network (CAN) enable | either; it gates the onboard CAN transceiver to the screw terminal. OFF when CAN is unused |
| `SW3` | Ethernet center tap | **all positions OFF** — this is what *enables* Ethernet on this board |

Quoted exactly, because the polarity is easy to get backwards:

> ETH CENTER TAP (SW3): All positions OFF to enable Ethernet for the Portenta
> X8 board; for the Portenta C33 and H7 boards, Ethernet is always enabled
> regardless of the switch positions
>
> BOOT SEL: All positions ON to enable BOOT mode, all positions OFF to enable
> NORMAL operation mode

Two things worth drawing out:

**`SW3` is the only switch that decides whether this board has Ethernet at
all.** The other two modules the carrier supports have Ethernet unconditionally,
so a carrier set up for one of those, or left in a default, can leave this
board with no network — and nothing about that failure points at a switch.

**`SW1` is all-or-nothing.** The datasheet describes only "all ON" and "all
OFF". A mixed setting is not documented, so it is not a described state.

### No switch controls the universal serial bus role

Checked deliberately, because a carrier forcing the port to host would explain
a board that boots and never appears to a host. **The datasheet documents no
such switch, jumper or selector.** What it does say:

- `J13` is a USB-A 2.0 **female** connector — a host port on the carrier, "for
  data logging operations".
- The module's **own** USB-C connector is the one that carries video, and is
  also a way to power the carrier: "Carrier powered through the USB-C port of
  the connected Portenta family board to the carrier."

So the two are separate connectors rather than one controller being switched
between roles, and there is no documented setting that would stop the module's
own connector acting as a device.

**Not stated anywhere in the datasheet:** how many positions each switch has
(the text only ever says "all positions"), the factory default of any switch,
and anything at all about the Android Debug Bridge on this carrier.

## The debug connector

`J3`, a male JTAG connector, wired through to the high-density connector:

| `J3` pin | Signal | High-density pin |
|---|---|---|
| 2 | `JTAG_SWD` | J1-75 |
| 4 | `JTAG_SCK` | J1-77 |
| 6 | `JTAG_SWO` | J1-79 |
| 8 | `JTAG_TDI` | J1-78 |
| 9 | `JTAG_TRST` | J1-80 |
| 10 | `JTAG_RST` | J1-73 |

Note what this reaches: the high-density pins carry the **STM32's** debug port,
not the application processor's. So `J3` is useful for the microcontroller work
in this project and is **not** a route into Linux.

### The board's USB identity

The board enumerates as **`2341:0061`**, and that is its only identity in the
vendor's board definition. Worth writing down because the Arduino development
environment's port list is not filtered by the selected board, so a port
belonging to something else can be selected for this board without complaint —
and an upload then goes to the wrong chip.

Nearby identities on this bench that are **not** this board: `2341:1002` is an
UNO R4 WiFi presenting its debug-probe interface, and `2FE3:0004` is a Zephyr
composite device, which several boards here enumerate as.

Source: `mbed_portenta` `boards.txt` and `renesas_uno` `boards.txt`.

The vendor's update script compares a version string read from a sysfs entry
against a string found at a fixed offset inside the candidate image, and
reflashes only on a difference.

The vendor's documentation names a different directory for a manual image copy
than the path its flashing script reads, which looks like a trap. **It is not,
on this image:** the script's path is a symbolic link into the documented one,
so both reach the same file and the documented procedure works. Confirmed on
hardware — see `MEASURED.md`, 2026-11-24.

Source: `arduino/portentax8-stm32h7-fw` `README.md`, `scripts/program.sh`,
`scripts/program-h7.sh`, `src/m4_util.c`.

## The i.MX Cortex-M4: absent from the vendor layer, not proven unavailable

There is **no** remote-processor node, no mailbox node and no reserved-memory
carve-out in Arduino's board device-tree sources, and the board's kernel
configuration fragment is seven lines containing nothing about remote
processors or RPMsg.

That establishes "absent from Arduino's layer". It does **not** establish
"unavailable on the shipped image", because the NXP base device-tree include
and the upstream default configuration were not read. The distinction matters
and the question is settled on the running board, not here.

Source: `arduino/meta-partner-arduino`
`recipes-bsp/device-tree/lmp-device-tree/portenta-x8/arduino_portenta-x8.dts`,
`recipes-bsp/device-tree/lmp-device-tree/portenta-mx8mm/arduino_portenta-mx8mm.dtsi`,
`recipes-kernel/linux/linux-lmp-fslc-imx/portenta-x8/portenta-x8.cfg`.

## Zephyr board support: does not exist for this board

Checked 2026-11-23. **There is no Zephyr board definition for the Portenta
X8**, from any source.

- Upstream Zephyr has `arduino_portenta_h7/stm32h747xx/m4` and `.../m7`. Those
  are the Portenta H7 — the 168-pin XI package on a different carrier.
- Arduino's own Zephyr core covers the Giga R1, the Nano family, the Nicla
  family, Opta, the Portenta C33 and the Portenta H7. **The X8 is not in it.**
  Its board list was read out of the package index, not inferred.
- Arduino's supported path for the X8's Cortex-M4 is Mbed, through the
  `arduino:mbed_portenta:portenta_x8` board.

This is a gap to fill rather than a wall, because **it is the same
STM32H747 silicon** — only the package differs. A board definition derived
from the Portenta H7's, with the 112-pin AI package pin control and this
board's flash layout, is the work.

**The vendor's Cortex-M4 flashing service consumes an ELF file**, which is
exactly what a Zephyr build produces. The delivery path already accepts the
artifact type.

### The Cortex-M4 launch check, and why a stock Zephyr image fails it

The Cortex-M7 decides whether to start the Cortex-M4 with one test, and there
is no comment in the vendor source explaining it:

```c
int m4_app_valid = (((*(__IO uint32_t *) FLASH_BANK2_BASE) & 0xFF000000) == 0x10000000);
```

That is the only validity check on the Cortex-M4 image. No length, no checksum,
no other magic value.

The first word of an Arm vector table is the initial stack pointer, so the test
says: *this image's stack must live somewhere in `0x10xxxxxx`*. From the
manufacturer's own device header:

```c
#define D2_AXISRAM_BASE   (0x10000000UL) /* up to 288KB, accessible over AXI */
#define FLASH_BANK2_BASE  (0x08100000UL)
```

So `0x10000000` is the **AXI alias of the D2 domain static random access
memory (SRAM)**.

**The trap:** Zephyr's STM32H747 Cortex-M4 device tree places `sram1` at
`0x30000000`, which is the **AHB alias of that same physical memory**. Same
RAM, different address. A stock Zephyr Cortex-M4 image therefore begins with
`0x30xxxxxx`, fails the top-byte test, and **the Cortex-M7 silently never
starts it** — no error, no log, nothing to debug against.

**The cure is one device-tree node** in this board's definition: declare the
memory at its AXI alias and choose it, rather than inheriting the AHB one.

```dts
/ {
	soc {
		sram_d2_axi: memory@10000000 {
			compatible = "mmio-sram";
			reg = <0x10000000 DT_SIZE_K(288)>;
		};
	};

	chosen {
		zephyr,sram = &sram_d2_axi;
	};
};
```

This is not a workaround for a vendor bug. The check is a cheap test for *was
this image linked the way our toolchain links one*, and matching it costs
nothing because the memory is identical either way.

**Not yet verified on hardware.** The addresses and the check are read from
the manufacturer's header and the vendor's source. That a Zephyr image built
this way actually boots is a claim for `MEASURED.md`.

Source: Zephyr board documentation and device-tree sources; the Arduino package
index, read locally; `arduino/portentax8-stm32h7-fw` `src/m4_util.c`;
STMicroelectronics `stm32h747xx.h`.

## Licensing of the firmware being forked

Arduino's STM32H747 bridge firmware is GPL-3.0-or-later, stated on its
repository page and in the header of every source file read. Its dependencies —
the STMicroelectronics hardware abstraction layer, CMSIS, and OpenAMP — are
permissive and compatible with it.

Source: `arduino/portentax8-stm32h7-fw` repository page and source headers.
